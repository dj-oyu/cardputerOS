/* Tailscale client glue for CardputerOS (net/tailscale).
 *
 * Owns: the settings keys, one lazily created worker thread, and the shell
 * command. The worker registers and gets the peers (ts_ctrl.c, ts_map.c), then
 * runs WireGuard (ts_wg.c) and the relays (ts_derp.c) until it is stopped.
 * docs/modules/tailscale.md says exactly how far this goes.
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
#include "crypto.h"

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
    t->derp_region = cz_setting_get_int("tailscale.derp_region", 0);
}

/* Between two attempts to connect the worker sleeps here; connected it sleeps in
 * ts_wg_tick(), on ts_work(). */
static cz_waitq_t g_wake;
static bool g_wake_init;

static void ts_worker_fn(void *arg)
{
    ts_ctx_t *t = arg;
    if (!g_wake_init) {
        cz_waitq_init(&g_wake);
        g_wake_init = true;
    }
    while (!g_stop) {
        if (ts_ctrl_sync(t, &g_stop) == 0 && !g_stop) {
            if (ts_wg_start(t) == 0) {
                ts_apply_transition(t, CZ_TS_CONNECTED, "");
                while (!g_stop)
                    ts_wg_tick(t);
                ts_wg_stop(t);
                break;
            }
        }
        if (g_stop)
            break;
        ts_apply_transition(t, CZ_TS_CONNECTING, t->last_error);
        cz_waitq_wait(&g_wake, 5000);       /* retry after 5s or wake on down */
    }
    ts_wg_stop(t);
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
    g_worker = cz_thread_create("tailscale", ts_worker_fn, t, 16384, CZ_PRIO_LOW);
    if (!g_worker)
        return -CZ_ENOMEM;
    return ts_apply_transition(t, CZ_TS_CONNECTING, "connecting to control plane");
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
    if (t->state == CZ_TS_DISABLED)
        (void)ts_apply_transition(t, CZ_TS_DISCONNECTED, "");
    return worker_start(t);
}

int cz_tailscale_down(void)
{
    ts_ctx_t *t = ctx_ensure();
    if (!t)
        return -CZ_ENOMEM;
    g_stop = true;
    if (g_worker) {
        cz_sem_post(ts_work());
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
    out->derp_region = t->derp_home;
    const ts_derp_region_t *home = ts_derp_find(t, t->derp_home);
    snprintf(out->derp_code, sizeof(out->derp_code), "%s", home ? home->code : "");
    out->derp_up = ts_derp_up();
    out->vpn_ip = t->vpn_ip;
    out->peer_count = ts_peer_count_online(t);
    snprintf(out->last_error, sizeof(out->last_error), "%.47s", t->last_error);
    out->perf = t->perf;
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
    ts_wg_wake_peer(t, ip);
    *ip_out = ip;
    return 0;
}

/* ---- shell --------------------------------------------------------------- */

static void print_status(cz_tty_t *tty, const cz_tailscale_status_t *s)
{
    char ip[16] = "none";
    if (s->vpn_ip)
        cz_ip_to_str(s->vpn_ip, ip);
    cz_tty_printf(tty, "state=%s hostname=%s derp=%d%s%s%s peers=%d addr=%s authkey=%s\n",
                  cz_ts_state_name(s->state), s->hostname, s->derp_region, s->derp_code[0] ? "/" : "",
                  s->derp_code, s->derp_up ? "/up" : "/down",
                  s->peer_count, ip, s->authkey_set ? "<set>" : "<empty>");
    const char *pm = s->perf.path == CZ_TS_PATH_DIRECT_UDP ? "direct-udp"
                   : s->perf.path == CZ_TS_PATH_DERP_RELAY ? "derp-relay" : "none";
    cz_tty_printf(tty, "path=%s direct(tx=%llu rx=%llu rtt=%u us) derp(tx=%llu rx=%llu rtt=%u us)\n",
                  pm, (unsigned long long)s->perf.direct_tx_pkts,
                  (unsigned long long)s->perf.direct_rx_pkts, s->perf.direct_rtt_us,
                  (unsigned long long)s->perf.derp_tx_pkts,
                  (unsigned long long)s->perf.derp_rx_pkts, s->perf.derp_rtt_us);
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
    if (r == 0) {
        if (g_ts) {
            if (g_ts->perf.path == CZ_TS_PATH_DERP_RELAY)
                g_ts->perf.derp_rtt_us = rtt_us;
            else
                g_ts->perf.direct_rtt_us = rtt_us;
        }
        cz_tty_printf(tty, "%s (%s): %u us round trip\n", name, s, rtt_us);
    } else {
        cz_tty_printf(tty, "%s (%s): no reply (%d)\n", name, s, -r);
    }
    return r;
}

static int cmd_regions(cz_tty_t *tty)
{
    const ts_ctx_t *t = g_ts;
    if (!t || !t->n_regions) {
        cz_tty_printf(tty, "no list yet (it comes from the control server: tailscale up)\n");
        return 1;
    }
    for (int i = 0; i < t->n_regions; i++) {
        const ts_derp_region_t *r = &t->regions[i];
        cz_tty_printf(tty, "%c%3d %-7s %-28s", r->id == t->derp_home ? '*' : ' ', r->id, r->code, r->node[0].host);
        if (t->region_us[i])
            cz_tty_printf(tty, " %u.%u ms", t->region_us[i] / 1000u, t->region_us[i] / 100u % 10u);
        cz_tty_printf(tty, "\n");
    }
    return 0;
}

static int cmd_relay(cz_tty_t *tty, int argc, char **argv)
{
    if (argc > 2)
        ts_wg_force_relay(!strcmp(argv[2], "on"));
    cz_tty_printf(tty, "%s\n", ts_wg_relay_forced() ? "everything goes through the relay, direct packets are dropped"
                                                    : "direct where possible, else through the relay");
    return 0;
}

static int cmd_bench(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc; (void)argv;
    static u8 pt[1420], ct[1420 + 16], dec[1420];
    u8 key[32], pub[32], out[32];
    for (int i = 0; i < 32; i++) { key[i] = (u8)(i * 7 + 1); pub[i] = (u8)(i * 13 + 3); }
    for (int i = 0; i < (int)sizeof(pt); i++) pt[i] = (u8)(i & 0xFF);

    const int nx = 20;
    u64 t0 = cz_time_us();
    for (int i = 0; i < nx; i++) wireguard_x25519(out, key, pub);
    u64 us_x25519 = (cz_time_us() - t0) / nx;

    const int nb = 500;
    t0 = cz_time_us();
    for (int i = 0; i < nb; i++) wireguard_blake2s(out, 32, key, 32, pt, 128);
    u64 us_blake = (cz_time_us() - t0) / nb;

    const int na = 200;
    t0 = cz_time_us();
    for (int i = 0; i < na; i++)
        wireguard_aead_encrypt(ct, pt, sizeof(pt), key, 16, 0, key);
    u64 us_enc = (cz_time_us() - t0) / na;

    int ok = 1;
    t0 = cz_time_us();
    for (int i = 0; i < na; i++)
        ok &= wireguard_aead_decrypt(dec, ct, sizeof(ct), key, 16, 0, key) ? 1 : 0;
    u64 us_dec = (cz_time_us() - t0) / na;
    ok = ok && memcmp(pt, dec, sizeof(pt)) == 0;

    double mb_enc = us_enc ? (1420.0 / (double)us_enc) : 0.0;
    double mb_dec = us_dec ? (1420.0 / (double)us_dec) : 0.0;
    cz_tty_printf(tty, "tailscale crypto bench (Cortex-A53 +nocrypto, 1420B WG MTU):\n");
    cz_tty_printf(tty, "  x25519:           %5llu us/op\n", (unsigned long long)us_x25519);
    cz_tty_printf(tty, "  blake2s (128B):   %5llu us/op\n", (unsigned long long)us_blake);
    cz_tty_printf(tty, "  aead_enc (1420B): %5llu us/pkt (%.2f MB/s)\n", (unsigned long long)us_enc, mb_enc);
    cz_tty_printf(tty, "  aead_dec (1420B): %5llu us/pkt (%.2f MB/s) verify=%s\n",
                  (unsigned long long)us_dec, mb_dec, ok ? "OK" : "FAIL");
    cz_tty_printf(tty, "  note: Direct UDP = WG AEAD + WiFi; DERP adds TLS 1.2 record + relay RTT.\n");
    return ok ? 0 : 1;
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
    if (strcmp(sub, "regions") == 0)
        return cmd_regions(tty);
    if (strcmp(sub, "relay") == 0)
        return cmd_relay(tty, argc, argv);
    if (strcmp(sub, "bench") == 0)
        return cmd_bench(tty, argc, argv);
    cz_tty_printf(tty, "usage: tailscale status | up | down | peers | ping <peer> | regions | relay [on|off] | bench\n");
    return -CZ_EINVAL;
}

CZ_SHELL_CMD(tailscale,
             "status | up | down | peers | ping <peer> | regions | relay [on|off] | bench - Tailscale tailnet client",
             cmd_tailscale);
