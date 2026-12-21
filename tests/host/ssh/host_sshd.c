/* Host test server: the net/ssh server core over BSD sockets with a tiny
 * built-in shell standing in for cz_shell_run()/cz_shell_exec().
 *
 *   host_sshd -p PORT -d DIR [-P password] [-u user] [-R rekey_bytes] [-I idle_s]
 *
 * Shell commands: echo ARGS | big N (N bytes of a known pattern) | sha (sha256
 * of stdin) | cat | size | sleep MS | exit N                                 */
#include "os_posix.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

static int run_line(cz_tty_t *t, char *line, bool *quit);

static bool g_onlcr;    /* -C: behave like services/shell (LF -> CR LF on output) */

static int twrite(cz_tty_t *t, const char *s, size_t n)
{
    if (!g_onlcr)
        return t->write(t, s, n);
    char out[1024];
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (o >= sizeof(out) - 2) {
            if (t->write(t, out, o) < 0)
                return -1;
            o = 0;
        }
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r'))
            out[o++] = '\r';
        out[o++] = s[i];
    }
    return o ? t->write(t, out, o) : 0;
}

static int tputs(cz_tty_t *t, const char *s) { return twrite(t, s, strlen(s)); }

/* stdin EOF: server channels only report CLOSE through tty reads */
static bool stdin_eof(cz_tty_t *t) { return ((ssh_chan_t *)t->priv)->eof_rx; }

static int cmd_big(cz_tty_t *t, unsigned long n)
{
    static const char tail[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789\n";
    char buf[8192];
    size_t used = 0;
    unsigned long done = 0, lineno = 0;
    while (done < n) {
        char line[96];
        int l = snprintf(line, sizeof(line), "%08lx%s", lineno++, tail);
        size_t take = (size_t)l;
        if (take > n - done)
            take = n - done;
        if (used + take > sizeof(buf)) {
            if (twrite(t, buf, used) < 0)
                return 1;
            used = 0;
        }
        memcpy(buf + used, line, take);
        used += take;
        done += take;
    }
    if (used && twrite(t, buf, used) < 0)
        return 1;
    return 0;
}

static int cmd_sha(cz_tty_t *t, bool echo)
{
    cz_sha256_ctx h;
    cz_sha256_init(&h);
    unsigned long total = 0;
    char buf[4096];
    for (;;) {
        int r = t->read(t, buf, sizeof(buf), 100);
        if (r < 0)
            break;
        if (r == 0) {
            if (stdin_eof(t))
                break;
            continue;
        }
        if (echo) {
            if (t->write(t, buf, (size_t)r) < 0)
                return 1;
        } else
            cz_sha256_update(&h, buf, (size_t)r);
        total += (unsigned long)r;
    }
    if (echo)
        return 0;
    u8 d[32];
    cz_sha256_final(&h, d);
    char out[100];
    for (int i = 0; i < 32; i++)
        snprintf(out + 2 * i, sizeof(out) - 2 * i, "%02x", d[i]);
    snprintf(out + 64, sizeof(out) - 64, " %lu\n", total);
    tputs(t, out);
    return 0;
}

static int run_line(cz_tty_t *t, char *line, bool *quit)
{
    char *argv[16];
    int argc = 0;
    for (char *s = strtok(line, " \t"); s && argc < 16; s = strtok(NULL, " \t"))
        argv[argc++] = s;
    if (!argc)
        return 0;
    if (!strcmp(argv[0], "echo")) {
        for (int i = 1; i < argc; i++) {
            tputs(t, argv[i]);
            tputs(t, i + 1 < argc ? " " : "");
        }
        tputs(t, "\n");
        return 0;
    }
    if (!strcmp(argv[0], "big"))
        return cmd_big(t, argc > 1 ? strtoul(argv[1], NULL, 0) : 1000);
    if (!strcmp(argv[0], "sha"))
        return cmd_sha(t, false);
    if (!strcmp(argv[0], "cat"))
        return cmd_sha(t, true);
    if (!strcmp(argv[0], "size")) {
        int c, r;
        t->get_size(t, &c, &r);
        char b[32];
        snprintf(b, sizeof(b), "%dx%d\n", c, r);
        tputs(t, b);
        return 0;
    }
    if (!strcmp(argv[0], "true"))
        return 0;
    if (!strcmp(argv[0], "sleep")) {
        ssh_os_sleep_ms(argc > 1 ? (u32)atoi(argv[1]) : 1000);
        return 0;
    }
    if (!strcmp(argv[0], "exit")) {
        *quit = true;
        return argc > 1 ? atoi(argv[1]) : 0;
    }
    tputs(t, "czsh: ");
    tputs(t, argv[0]);
    tputs(t, ": not found\n");
    return 127;
}

static const char *g_sftp_root;   /* -S DIR: SFTP and scp serve DIR as "/" */

static int fake_exec(cz_tty_t *t, const char *cmd, void *ctx)
{
    (void)ctx;
    if (g_sftp_root && !strncmp(cmd, "scp ", 4)) {   /* like sshd.c: the classic scp protocol */
        ssh_chan_t *ch = t->priv;
        ch->strip_cr = false;
        ch->eof_is_close = true;
        char *line = strdup(cmd), *argv[16];
        int argc = 0;
        for (char *tok = strtok(line, " "); tok && argc < 16; tok = strtok(NULL, " "))
            argv[argc++] = tok;
        int st = ssh_scp_main(t, argc, argv, g_sftp_root, "/");
        free(line);
        return st;
    }
    char *line = strdup(cmd);
    bool quit = false;
    int st = run_line(t, line, &quit);
    free(line);
    return st;
}

/* minimal line editor with echo (the pty is raw, like on the device) */
static int read_line(cz_tty_t *t, char *buf, size_t len)
{
    size_t n = 0;
    for (;;) {
        char c;
        int r = t->read(t, &c, 1, 60000);
        if (r < 0)
            return -1;
        if (r == 0)
            continue;
        if (c == '\r' || c == '\n') {
            tputs(t, "\r\n");
            buf[n] = 0;
            return (int)n;
        }
        if (c == 0x7f || c == 8) {
            if (n) {
                n--;
                tputs(t, "\b \b");
            }
        } else if (c == 3) {
            tputs(t, "^C\r\n");
            n = 0;
            buf[0] = 0;
            return 0;
        } else if (c == 4 && n == 0) {
            return -1;
        } else if ((unsigned char)c >= 32 && n + 1 < len) {
            buf[n++] = c;
            t->write(t, &c, 1);
        }
    }
}

static int fake_shell(cz_tty_t *t, void *ctx)
{
    (void)ctx;
    tputs(t, "Welcome to the czsh test shell\n");
    char line[256];
    for (;;) {
        tputs(t, "czsh$ ");
        if (read_line(t, line, sizeof(line)) < 0)
            return 0;
        bool quit = false;
        int st = run_line(t, line, &quit);
        if (quit)
            return st;
    }
}

static ssh_server_cfg_t cfg;

static void conn_main(void *arg)
{
    ssh_server_conn(arg, &cfg);
}

int main(int argc, char **argv)
{
    int port = 2222;
    const char *dir = NULL, *pw = "cardputer", *user = NULL;
    unsigned long long rekey = 0;
    int idle = 0, opt;
    while ((opt = getopt(argc, argv, "p:d:P:u:R:I:S:vC")) != -1) {
        switch (opt) {
        case 'C': g_onlcr = true; cfg.strip_cr = true; break;
        case 'p': port = atoi(optarg); break;
        case 'd': dir = optarg; break;
        case 'P': pw = optarg; break;
        case 'u': user = optarg; break;
        case 'R': rekey = strtoull(optarg, NULL, 0); break;
        case 'I': idle = atoi(optarg); break;
        case 'S': g_sftp_root = optarg; break;
        case 'v': ssh_host_log_level = 3; break;
        default:
            fprintf(stderr, "usage: host_sshd -p port -d dir [-P pw] [-u user] [-R bytes] [-I idle_s] [-S sftp_root] [-v]\n");
            return 2;
        }
    }
    if (dir)
        setenv("CZSSH_DIR", dir, 1);
    host_lock();
    static ssh_key_t hk;
    char path[256], fp[64];
    bool created, saved;
    ssh_os_mkdirs(ssh_os_dir());
    if (ssh_key_load_or_create(ssh_path(path, sizeof(path), "ssh_host_ed25519_key"), &hk, "czsshd",
                               &created, &saved) < 0) {
        fprintf(stderr, "cannot load host key\n");
        return 1;
    }
    ssh_fingerprint(hk.pub, fp);
    fprintf(stderr, "host key %s%s%s\n", fp, created ? " (new)" : "", saved ? "" : " (not saved)");
    static char ak[256];
    cfg.hostkey = &hk;
    cfg.user = user;
    cfg.password = pw;
    cfg.authorized_keys = ssh_path(ak, sizeof(ak), "authorized_keys");
    cfg.shell = fake_shell;
    cfg.exec = fake_exec;
    cfg.idle_timeout_s = idle;
    cfg.rekey_limit = rekey;
    cfg.sftp_root = g_sftp_root;
    cfg.sftp_home = g_sftp_root ? "/" : NULL;
    int lfd = host_listen((u16)port);
    if (lfd < 0)
        return 1;
    fprintf(stderr, "listening on 127.0.0.1:%d\n", port);
    for (;;) {
        host_unlock();
        int fd = accept(lfd, NULL, NULL);
        host_lock();
        if (fd < 0)
            continue;
        ssh_io_t *io = host_sock_io(fd);
        if (ssh_os_thread("conn", conn_main, io, 0) < 0)
            io->close(io);
    }
}
