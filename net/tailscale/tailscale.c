/* Tailscale client glue for CardputerOS (net/tailscale).
 *
 * Owns: the settings keys, one lazily created worker thread, and the shell
 * command. The protocol work lives in ts_state.c / ts_map.c / ts_disco.c /
 * ts_stun.c and in the vendored trees; nothing here talks to the control plane
 * yet (docs/modules/tailscale.md says exactly how far this goes).
 *
 * Power rule: with tailscale.enabled=0 - the default - no context, no thread,
 * no socket and no timer exist, so the idle path is untouched and wakeups per
 * second stay zero. `tailscale up` opts in for the boot only. */
#include "cz/tailscale.h"
#include "cz/services.h"
#include "cz/tty.h"
#include "cz/kernel.h"
#include "cz/mem.h"          /* cz_calloc for the lazy context */
#include "ts_priv.h"

#include <stdio.h>
#include <string.h>

static ts_ctx_t *g_ts;
static cz_thread_t *g_worker;
static volatile bool g_stop;

static const char *setting_hostname(void)
{
    const char *h = cz_setting_get("tailscale.hostname", "cardputer-zero");
    return h && *h ? h : "cardputer-zero";
}

/* Snapshot of the visible settings. The auth key value is never kept or read
 * into this struct: only whether one exists. */
static void settings_snapshot(ts_ctx_t *t)
{
    t->enabled = cz_setting_get_int("tailscale.enabled", 0) != 0;
    const char *key = cz_setting_get("tailscale.authkey", "");
    t->authkey_set = key && *key;
    snprintf(t->hostname, sizeof(t->hostname), "%.63s", setting_hostname());
    t->derp_region = cz_setting_get_int("tailscale.derp_region", 20);
}

/* One wait queue, no timer: the worker parks until it is asked to stop, so an
 * enabled-but-idle client produces zero wakeups per second (the power rule).
 * The control plane itself (Noise over TLS, the map long-poll, DERP) is not
 * wired yet, which is reported honestly rather than pretended away. */
static cz_waitq_t g_wake;
static bool g_wake_init;

static void ts_worker_fn(void *arg)
{
    (void)arg;
    if (!g_wake_init) {
        cz_waitq_init(&g_wake);
        g_wake_init = true;
    }
    while (!g_stop)
        cz_waitq_wait(&g_wake, -1);       /* woken only by cz_tailscale_down */
}

static ts_ctx_t *ctx_ensure(void)
{
    if (!g_ts) {
        g_ts = cz_calloc(1, sizeof(ts_ctx_t));
        if (!g_ts)
            return NULL;
        ts_peer_table_clear(g_ts);
        settings_snapshot(g_ts);
        g_ts->state = g_ts->enabled ? CZ_TS_DISCONNECTED : CZ_TS_DISABLED;
    }
    return g_ts;
}

static bool want_running(const ts_ctx_t *t)
{
    return t->enabled || t->user_up;
}

static int worker_start(ts_ctx_t *t)
{
    if (g_worker)
        return 0;
    g_stop = false;
    if (!g_wake_init) {
        cz_waitq_init(&g_wake);
        g_wake_init = true;
    }
    g_worker = cz_thread_create("tailscale", ts_worker_fn, t, 4096, CZ_PRIO_LOW);
    if (!g_worker)
        return -CZ_ENOMEM;
    return ts_apply_transition(t, CZ_TS_CONNECTING, "control plane bring-up pending");
}

int cz_tailscale_up(void)
{
    ts_ctx_t *t = ctx_ensure();
    if (!t)
        return -CZ_ENOMEM;
    settings_snapshot(t);
    cz_netinfo_t ni;
    if (cz_net_info(&ni) != 0 || !ni.up) {
        snprintf(t->last_error, sizeof(t->last_error), "no network interface yet");
        return -CZ_ENODEV;
    }
    if (!t->authkey_set) {
        snprintf(t->last_error, sizeof(t->last_error),
                 "tailscale.authkey is not set");
        return -CZ_EINVAL;
    }
    t->user_up = true;
    return worker_start(t);
}

int cz_tailscale_down(void)
{
    ts_ctx_t *t = ctx_ensure();
    if (!t)
        return -CZ_ENOMEM;
    g_stop = true;
    if (g_worker) {
        cz_waitq_wake_all(&g_wake);         /* cooperative: it exits promptly */
        cz_thread_join(g_worker);
        g_worker = NULL;
    }
    t->user_up = false;
    settings_snapshot(t);
    int r = ts_apply_transition(t, CZ_TS_DISCONNECTED, "");
    if (t->state == CZ_TS_DISCONNECTED && !want_running(t))
        ts_apply_transition(t, CZ_TS_DISABLED, "");
    return r;
}

int cz_tailscale_status(cz_tailscale_status_t *out)
{
    if (!out)
        return -CZ_EINVAL;
    memset(out, 0, sizeof(*out));
    ts_ctx_t *t = ctx_ensure();
    if (!t)
        return -CZ_ENOMEM;
    settings_snapshot(t);
    out->enabled = want_running(t);
    out->authkey_set = t->authkey_set;
    snprintf(out->hostname, sizeof(out->hostname), "%.63s", t->hostname);
    out->derp_region = t->derp_region;
    out->vpn_ip = t->vpn_ip;
    out->peer_count = ts_peer_count_online(t);
    snprintf(out->last_error, sizeof(out->last_error), "%.47s", t->last_error);
    /* The context state is authoritative; disabled by settings means the
     * client never started even if `up` was pressed before a reboot. */
    out->state = (want_running(t) || t->state != CZ_TS_DISABLED) ? t->state
                                                                : CZ_TS_DISABLED;
    return 0;
}

int cz_tailscale_resolve(const char *name, u32 *ip_out)
{
    if (!name || !ip_out)
        return -CZ_EINVAL;
    ts_ctx_t *t = g_ts;
    if (!t) {
        /* A resolve without a running client must not allocate anything. */
        return -CZ_ENOENT;
    }
    u32 ip = ts_peer_resolve(t, name);
    if (!ip)
        return -CZ_ENOENT;
    *ip_out = ip;
    return 0;
}

int cz_tailscale_peer_count(void)
{
    return g_ts ? ts_peer_count_online(g_ts) : 0;
}

/* ---- shell --------------------------------------------------------------- */

static void print_status(cz_tty_t *tty, const cz_tailscale_status_t *s)
{
    char ip[16] = "none";
    if (s->vpn_ip)
        cz_ip_to_str(s->vpn_ip, ip);
    cz_tty_printf(tty, "state=%s hostname=%s derp_region=%d peers=%d addr=%s authkey=%s\n",
                  cz_ts_state_name(s->state), s->hostname, s->derp_region,
                  s->peer_count, ip, s->authkey_set ? "<set>" : "<empty>");
    if (s->last_error[0])
        cz_tty_printf(tty, "note: %s\n", s->last_error);
}

static int cmd_status(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc; (void)argv;
    cz_tailscale_status_t s;
    int r = cz_tailscale_status(&s);
    if (r)
        cz_tty_printf(tty, "status failed (%d)\n", -r);
    else
        print_status(tty, &s);
    return r;
}

static int cmd_up(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc; (void)argv;
    int r = cz_tailscale_up();
    if (r == -CZ_EINVAL)
        cz_tty_printf(tty, "set tailscale.authkey first (its value is never shown)\n");
    else if (r == -CZ_ENODEV)
        cz_tty_printf(tty, "no network interface yet - connect WiFi first\n");
    else if (r)
        cz_tty_printf(tty, "up failed (%d)\n", -r);
    else
        cz_tty_printf(tty, "connecting\n");
    return r;
}

static int cmd_down(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc; (void)argv;
    int r = cz_tailscale_down();
    cz_tty_printf(tty, r ? "down failed (%d)\n" : "disconnected\n", -r);
    return r;
}

static int cmd_peers(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc; (void)argv;
    ts_ctx_t *t = g_ts;
    if (!t || t->n_peers == 0) {
        cz_tty_printf(tty, "no peers known (not connected to a tailnet)\n");
        return 0;
    }
    for (int i = 0; i < TS_MAX_PEERS; i++) {
        if (!t->peers[i].active)
            continue;
        char ip[16] = "none";
        if (t->peers[i].vpn_ip)
            cz_ip_to_str(t->peers[i].vpn_ip, ip);
        /* The public node key is not secret; show 8 bytes like upstream. */
        cz_tty_printf(tty, "%-24s %-15s %s derp=%d key=%02x%02x%02x%02x endpoints=%d\n",
                      t->peers[i].hostname, ip, t->peers[i].online ? "online" : "offline",
                      t->peers[i].home_derp, t->peers[i].public_key[0],
                      t->peers[i].public_key[1], t->peers[i].public_key[2],
                      t->peers[i].public_key[3], t->peers[i].n_endpoints);
    }
    return 0;
}

/* The shell passes argv[0] = "tailscale", argv[1] = "ping", argv[2] = <peer>. */
static int cmd_ping(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 3) {
        cz_tty_printf(tty, "usage: tailscale ping <peer>\n");
        return -CZ_EINVAL;
    }
    /* Never echo what followed `ping` verbatim: a stray credential on that
     * line would land in the console log. */
    char name[TS_HOSTNAME_LEN];
    snprintf(name, sizeof(name), "%.63s", argv[2]);
    cz_ts_redact(name, strlen(name));

    u32 ip = 0;
    if (cz_tailscale_resolve(argv[2], &ip) != 0) {
        cz_tty_printf(tty, "no peer named %s\n", name);
        return -CZ_ENOENT;
    }
    char s[16];
    cz_ip_to_str(ip, s);
    u32 rtt_us = 0;
    int r = cz_ping(ip, 3000, &rtt_us);
    if (r == 0)
        cz_tty_printf(tty, "%s (%s): %u us round trip\n", name, s, rtt_us);
    else
        cz_tty_printf(tty, "%s (%s): no reply (%d)\n", name, s, -r);
    return r;
}

static int cmd_tailscale(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc >= 2 ? argv[1] : "status";
    if (strcmp(sub, "status") == 0)
        return cmd_status(tty, argc, argv);
    if (strcmp(sub, "up") == 0)
        return cmd_up(tty, argc, argv);
    if (strcmp(sub, "down") == 0)
        return cmd_down(tty, argc, argv);
    if (strcmp(sub, "peers") == 0)
        return cmd_peers(tty, argc, argv);
    if (strcmp(sub, "ping") == 0)
        return cmd_ping(tty, argc, argv);
    cz_tty_printf(tty, "usage: tailscale status | up | down | peers | ping <peer>\n");
    return -CZ_EINVAL;
}

CZ_SHELL_CMD(tailscale,
             "status | up | down | peers | ping <peer> - Tailscale tailnet client",
             cmd_tailscale);
