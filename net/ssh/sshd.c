/* sshd service for CardputerOS: listener thread on port 22, host key in
 * /sd/system/ssh/ssh_host_ed25519_key (generated on first start; kept in RAM
 * only if the SD card is missing or read-only), sessions run the shell.
 *
 * Settings: ssh.enabled (1)  ssh.port (22)  ssh.password ("cardputer", empty
 * = password login off)  ssh.user ("" = any user name)  ssh.idle_timeout
 * (seconds, 1800, 0 = never)  ssh.sftp (1: the SFTP subsystem, also used by
 * scp; 0 = off).  authorized_keys: /sd/system/ssh/authorized_keys.          */
#include "ssh_int.h"
#include <cz/kernel.h>
#include <cz/net.h>
#include <cz/services.h>
#include <stdio.h>
#include <string.h>

#define TAG "sshd"
#define SSHD_MAX_CONNS   4
#define SSHD_CONN_STACK  (32 * 1024)
#define SSHD_SHELL_STACK (64 * 1024)

ssh_io_t *ssh_cz_sock_io(cz_sock_t *s);
extern int (*const g_chan_tty_read)(cz_tty_t *t, void *buf, size_t n, int timeout_ms);

static struct {
    bool       thread_alive;     /* listener thread exists */
    bool       stop;
    bool       listening;
    u16        port;
    cz_sock_t *listener;
    ssh_key_t  hostkey;
    bool       have_key;
    char       fp[64];
    ssh_server_cfg_t cfg;
    char       password[64], user[32], ak[64];
    int        conns;
} g;

static int sh_shell(cz_tty_t *tty, void *ctx)
{
    (void)ctx;
    cz_shell_run(tty);
    return 0;
}

/* Requested from services/shell (docs/requests/ssh.md): raw output (no LF ->
 * CR LF) for a tty.  Used when present, otherwise the channel undoes it. */
extern int cz_tty_set_onlcr(cz_tty_t *t, bool on) __attribute__((weak));

static int sh_exec(cz_tty_t *tty, const char *cmd, void *ctx)
{
    (void)ctx;
    ssh_chan_t *ch = tty->priv;
    if (!ch->pty && cz_tty_set_onlcr && cz_tty_set_onlcr(tty, false) == 0)
        ch->strip_cr = false;
    if (!strncmp(cmd, "scp ", 4)) {          /* classic scp: binary, the client's EOF ends it */
        ch->strip_cr = false;
        ch->eof_is_close = true;
    }
    int st = cz_shell_exec(tty, cmd);
    cz_tty_release(tty);
    return st;
}

/* Re-read the settings for every new connection, so changes made in the
 * Settings app apply without restarting the service. */
static void load_settings(void)
{
    snprintf(g.password, sizeof(g.password), "%s", cz_setting_get("ssh.password", "cardputer"));
    snprintf(g.user, sizeof(g.user), "%s", cz_setting_get("ssh.user", ""));
    ssh_path(g.ak, sizeof(g.ak), "authorized_keys");
    g.cfg.hostkey = &g.hostkey;
    g.cfg.user = g.user;
    g.cfg.password = g.password;
    g.cfg.authorized_keys = g.ak;
    g.cfg.shell = sh_shell;
    g.cfg.exec = sh_exec;
    g.cfg.session_stack = SSHD_SHELL_STACK;
    g.cfg.idle_timeout_s = cz_setting_get_int("ssh.idle_timeout", 1800);
    g.cfg.login_grace_s = 60;
    g.cfg.max_auth_tries = 6;
    g.cfg.strip_cr = true;
    g.cfg.sftp_root = "";
    g.cfg.sftp_home = cz_setting_get_int("ssh.sftp", 1) ? "/sd" : NULL;
}

/* `scp -t|-f ...`: the remote end of a classic (`scp -O`) copy, run by sh_exec. */
static int cmd_scp(cz_tty_t *tty, int argc, char **argv)
{
    if (tty->read != g_chan_tty_read) {
        cz_tty_printf(tty, "scp: this is the remote end of scp; run scp on the other computer:\n"
                           "  scp FILE user@cardputer:/sd/   or   scp user@cardputer:/sd/FILE .\n");
        return 1;
    }
    return ssh_scp_main(tty, argc, argv, "", cz_shell_cwd(tty));
}
CZ_SHELL_CMD(scp, "scp -t|-f PATH - server side of scp (copy files over SSH from another computer)", cmd_scp);

static void load_hostkey(void)
{
    if (g.have_key)
        return;
    char path[96];
    bool created, saved;
    ssh_path(path, sizeof(path), "ssh_host_ed25519_key");
    if (ssh_key_load_or_create(path, &g.hostkey, "cardputer", &created, &saved) < 0) {
        /* unreadable / passphrase protected: do not overwrite it, use a RAM key */
        CZ_LOGW(TAG, "%s unusable, using a temporary host key", path);
        ssh_key_generate(&g.hostkey, "cardputer");
        created = true;
        saved = false;
    }
    g.have_key = true;
    ssh_fingerprint(g.hostkey.pub, g.fp);
    if (created && !saved)
        CZ_LOGW(TAG, "no writable SD card: host key kept in RAM only (changes on reboot)");
    CZ_LOGI(TAG, "host key %s ED25519 %s%s", path, g.fp, created && saved ? " (new)" : "");
}

static void conn_main(void *arg)
{
    ssh_server_conn(arg, &g.cfg);
    g.conns--;
}

static void listener_main(void *arg)
{
    (void)arg;
    while (!g.stop) {
        if (cz_net_wait_any(-1) < 0)  /* blocks (no polling) until there is an address */
            continue;
        if (g.stop)
            break;
        load_hostkey();
        load_settings();
        cz_sock_t *l;
        int r = cz_tcp_listen(g.port, 4, &l);
        if (r < 0) {
            CZ_LOGE(TAG, "cannot listen on port %u (%d)", g.port, r);
            break;
        }
        g.listener = l;
        g.listening = true;
        char ip[CZ_IPADDR_STRLEN];      /* both families, whichever came first */
        cz_netinfo_t ni;
        cz_netinfo6_t n6;
        if (cz_net_info(&ni) == 0 && ni.has_ip) {
            cz_ip_to_str(ni.ip, ip);
            CZ_LOGI(TAG, "listening on %s:%u", ip, g.port);
        } else if (cz_net_info6(&n6) == 0 && n6.has_ip6) {
            CZ_LOGI(TAG, "listening on [%s]:%u", cz_ipaddr_to_str(&n6.addr[0], ip), g.port);
        }
        while (!g.stop) {
            cz_sock_t *s;
            r = cz_tcp_accept(l, &s, -1);   /* cz_sshd_stop closes the listener */
            if (r == -CZ_ETIMEDOUT)
                continue;
            if (r < 0)
                break;
            if (g.conns >= SSHD_MAX_CONNS) {
                CZ_LOGW(TAG, "too many connections, refusing one");
                cz_sock_close(s);
                continue;
            }
            cz_sock_set_keepalive(s, 300);  /* drop vanished peers eventually */
            ssh_io_t *io = ssh_cz_sock_io(s);
            if (!io) {
                cz_sock_close(s);
                continue;
            }
            load_settings();
            g.conns++;
            if (!cz_thread_create("sshd-conn", conn_main, io, SSHD_CONN_STACK, CZ_PRIO_NORMAL)) {
                g.conns--;
                io->close(io);
            }
        }
        g.listening = false;
        if (g.listener == l) {        /* not closed by cz_sshd_stop */
            g.listener = NULL;
            cz_sock_close(l);
        }
    }
    g.thread_alive = false;
    CZ_LOGI(TAG, "stopped");
}

/* ---- public API -------------------------------------------------------------------- */
int cz_sshd_start(u16 port)
{
    g.port = port ? port : 22;
    g.stop = false;
    if (g.thread_alive)               /* still waiting for the network, or running */
        return 0;
    g.thread_alive = true;
    if (!cz_thread_create("sshd", listener_main, NULL, 24 * 1024, CZ_PRIO_NORMAL)) {
        g.thread_alive = false;
        return -CZ_ENOMEM;
    }
    return 0;
}

void cz_sshd_stop(void)
{
    g.stop = true;
    if (g.listener) {
        cz_sock_t *l = g.listener;
        g.listener = NULL;
        cz_sock_close(l);             /* wakes cz_tcp_accept with -CZ_ECLOSED */
    }
    ssh_server_stop_all();
}

bool cz_sshd_running(void) { return g.thread_alive && !g.stop; }
int  cz_sshd_sessions(void) { return ssh_server_count(); }
const char *cz_sshd_fingerprint(void) { return g.have_key ? g.fp : ""; }
u16  cz_sshd_port(void) { return g.listening ? g.port : 0; }

static int sshd_init(void)
{
    if (cz_setting_get_int("ssh.enabled", 1))
        cz_sshd_start((u16)cz_setting_get_int("ssh.port", 22));
    return 0;
}
CZ_INIT(sshd_init, CZ_INIT_SERVICE);
