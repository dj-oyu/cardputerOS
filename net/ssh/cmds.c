/* Shell commands: ssh, sshd, ssh-keygen. */
#include "ssh_int.h"
#include <cz/kernel.h>
#include <cz/services.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- ssh ------------------------------------------------------------------------------- */
typedef struct {
    cz_tty_t   *local;
    cz_tty_t   *remote;
    cz_ssh_client_t *cl;
    const char *user, *host;
    volatile bool done;
    bool        helper_running;
    cz_waitq_t  wq;
    bool        escaped;       /* user typed ~. */
} ssh_cmd_t;

static int ask_password(void *ctx, char *buf, size_t len)
{
    ssh_cmd_t *s = ctx;
    char prompt[160];
    snprintf(prompt, sizeof(prompt), "%s@%s's password: ", s->user, s->host);
    int n = cz_tty_readline_ex(s->local, prompt, buf, len, CZ_RL_NOECHO | CZ_RL_NOHISTORY | CZ_RL_NOCOMPLETE);
    return n < 0 ? -1 : n;
}

static bool confirm_hostkey(void *ctx, const char *fp)
{
    ssh_cmd_t *s = ctx;
    cz_tty_printf(s->local, "The authenticity of host '%s' can't be established.\n"
                            "ED25519 key fingerprint is %s.\n", s->host, fp);
    char ans[8];
    for (;;) {
        int n = cz_tty_readline_ex(s->local, "Are you sure you want to continue connecting (yes/no)? ",
                                   ans, sizeof(ans), CZ_RL_NOHISTORY | CZ_RL_NOCOMPLETE);
        if (n < 0)
            return false;
        if (!strcmp(ans, "yes") || !strcmp(ans, "y"))
            return true;
        if (!strcmp(ans, "no") || !strcmp(ans, "n"))
            return false;
    }
}

/* local keyboard -> remote; "~." at the start of a line disconnects */
static void input_main(void *arg)
{
    ssh_cmd_t *s = arg;
    bool line_start = true, tilde = false;
    char buf[64], out[130];
    while (!s->done) {
        int n = s->local->read(s->local, buf, sizeof(buf), 250);
        if (n < 0)
            break;
        int o = 0;
        for (int i = 0; i < n; i++) {
            char c = buf[i];
            if (tilde) {
                tilde = false;
                if (c == '.') {
                    s->escaped = true;
                    s->done = true;
                    break;
                }
                if (c != '~')
                    out[o++] = '~';
            } else if (line_start && c == '~') {
                tilde = true;
                continue;
            }
            out[o++] = c;
            line_start = c == '\r' || c == '\n';
        }
        if (o && s->remote->write(s->remote, out, (size_t)o) < 0)
            break;
    }
    s->done = true;
    s->helper_running = false;
    cz_waitq_wake_all(&s->wq);
}

static int ssh_usage(cz_tty_t *t)
{
    cz_tty_puts(t, "usage: ssh [-p port] [-i keyfile] [-l user] [user@]host [command...]\n");
    return 255;
}

static int cmd_ssh(cz_tty_t *t, int argc, char **argv)
{
    ssh_cmd_t s = { .local = t };
    cz_waitq_init(&s.wq);
    cz_ssh_client_opts_t o = { 0 };
    const char *user = NULL;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (i + 1 >= argc)
            return ssh_usage(t);
        if (!strcmp(argv[i], "-p"))
            o.port = (u16)atoi(argv[++i]);
        else if (!strcmp(argv[i], "-i"))
            o.key_path = argv[++i];
        else if (!strcmp(argv[i], "-l"))
            user = argv[++i];
        else
            return ssh_usage(t);
    }
    if (i >= argc)
        return ssh_usage(t);
    char target[160];
    snprintf(target, sizeof(target), "%s", argv[i++]);
    char *at = strrchr(target, '@');
    if (at) {
        *at = 0;
        if (!user)
            user = target;
        o.host = at + 1;
    } else
        o.host = target;
    if (!user)
        user = cz_setting_get("ssh.client.last_user", "root");
    char cmd[512] = "";
    for (; i < argc; i++) {
        strlcat(cmd, argv[i], sizeof(cmd));
        if (i + 1 < argc)
            strlcat(cmd, " ", sizeof(cmd));
    }
    o.user = user;
    o.command = cmd[0] ? cmd : NULL;
    o.ask_password = ask_password;
    o.confirm_hostkey = confirm_hostkey;
    o.ctx = &s;
    cz_tty_size(t, &o.cols, &o.rows);
    const char *term = cz_shell_getvar(t, "TERM");
    o.term = term && *term ? term : "xterm-256color";
    s.user = user;
    s.host = o.host;

    int r = cz_ssh_connect(&o, &s.cl);
    if (r < 0) {
        cz_tty_printf(t, "ssh: %s\n", cz_ssh_last_error());
        return 255;
    }
    s.remote = cz_ssh_client_tty(s.cl);
    s.helper_running = true;
    if (!cz_thread_create("ssh-input", input_main, &s, 8 * 1024, CZ_PRIO_NORMAL)) {
        s.helper_running = false;
        s.done = true;
    }
    /* remote -> local; a remote close wakes us immediately */
    char buf[512];
    while (!s.done) {
        int n = s.remote->read(s.remote, buf, sizeof(buf), 1000);
        if (n < 0)
            break;
        if (n == 0)
            continue;
        if (o.command)
            cz_tty_write(t, buf, (size_t)n);     /* no remote pty: LF -> CR LF */
        else
            t->write(t, buf, (size_t)n);
    }
    s.done = true;
    while (s.helper_running)
        cz_waitq_wait(&s.wq, 500);
    int st = s.escaped ? 255 : cz_ssh_client_wait(s.cl, 2000);
    const char *err = cz_ssh_last_error();
    cz_ssh_client_close(s.cl);
    if (!o.command || s.escaped)
        cz_tty_printf(t, "\r\nConnection to %s closed%s%s.\n", o.host, err[0] ? ": " : "", err);
    return st < 0 ? (s.escaped ? 255 : 0) : st;
}
CZ_SHELL_CMD(ssh, "ssh [-p port] [-i key] [user@]host [cmd] - secure shell client (~. quits)", cmd_ssh);

/* ---- sshd ------------------------------------------------------------------------------ */
static int cmd_sshd(cz_tty_t *t, int argc, char **argv)
{
    const char *op = argc > 1 ? argv[1] : "status";
    if (!strcmp(op, "start")) {
        u16 port = argc > 2 ? (u16)atoi(argv[2]) : (u16)cz_setting_get_int("ssh.port", 22);
        int r = cz_sshd_start(port);
        if (r < 0)
            return cz_shell_error(t, "sshd", "start", r);
        cz_tty_printf(t, "sshd started (port %u; listening once the network is up)\n", port);
        return 0;
    }
    if (!strcmp(op, "stop")) {
        cz_sshd_stop();
        cz_tty_puts(t, "sshd stopped\n");
        return 0;
    }
    if (!strcmp(op, "status")) {
        bool run = cz_sshd_running();
        u16 port = cz_sshd_port();
        cz_tty_printf(t, "sshd: %s", run ? (port ? "listening" : "waiting for network") : "stopped");
        if (port)
            cz_tty_printf(t, " on port %u", port);
        cz_tty_printf(t, ", %d connection(s)\n", cz_sshd_sessions());
        const char *fp = cz_sshd_fingerprint();
        if (*fp)
            cz_tty_printf(t, "host key: ED25519 %s\n", fp);
        const char *pw = cz_setting_get("ssh.password", "cardputer");
        const char *user = cz_setting_get("ssh.user", "");
        cz_tty_printf(t, "login: user %s, password %s, keys from %s/authorized_keys\n",
                      *user ? user : "(any)", *pw ? "on" : "off", ssh_os_dir());
        return 0;
    }
    cz_tty_puts(t, "usage: sshd start [port] | stop | status\n");
    return 2;
}
CZ_SHELL_CMD(sshd, "sshd start [port]|stop|status - SSH server", cmd_sshd);

/* ---- ssh-keygen ------------------------------------------------------------------------ */
static int cmd_ssh_keygen(cz_tty_t *t, int argc, char **argv)
{
    const char *path = NULL;
    bool force = false, show = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-f") && i + 1 < argc)
            path = argv[++i];
        else if (!strcmp(argv[i], "-y"))
            show = true;
        else if (!strcmp(argv[i], "-F"))
            force = true;
        else {
            cz_tty_puts(t, "usage: ssh-keygen [-f keyfile] [-y] [-F]\n"
                           "  creates an ed25519 key (default /sd/system/ssh/id_ed25519) and prints\n"
                           "  its public key line; -y only prints it; -F overwrites a key\n");
            return 2;
        }
    }
    char line[160];
    int r;
    if (show) {
        r = cz_ssh_pubkey(path, line, sizeof(line));
        if (r < 0)
            return cz_shell_error(t, "ssh-keygen", path ? path : "id_ed25519", r);
        cz_tty_printf(t, "%s\n", line);
        return 0;
    }
    r = cz_ssh_keygen(path, force, line, sizeof(line));
    if (r == -CZ_EEXIST) {
        cz_tty_puts(t, "key exists (use -F to replace it); public key:\n");
        r = cz_ssh_pubkey(path, line, sizeof(line));
    } else if (r == 0) {
        char def[96];
        cz_tty_printf(t, "created %s (+ .pub). Add this line to ~/.ssh/authorized_keys on servers:\n",
                      path ? path : ssh_path(def, sizeof(def), "id_ed25519"));
    }
    if (r < 0)
        return cz_shell_error(t, "ssh-keygen", path ? path : "id_ed25519", r);
    cz_tty_printf(t, "%s\n", line);
    return 0;
}
CZ_SHELL_CMD(ssh-keygen, "ssh-keygen [-f file] [-y] [-F] - create/show the ed25519 client key", cmd_ssh_keygen);
