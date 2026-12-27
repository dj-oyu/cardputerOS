/* Live WireGuard (wg0) lwIP netif + Direct UDP (ts_wg.c); the relays are in ts_derp.c.
 *
 * Uses vendored wireguardif.c (native lwIP UDP PCB for Direct UDP + DERP
 * fallback callback) and ts_disco.c.
 * Tracks Direct UDP and DERP relay counters separately in t->perf. */
#include "ts_priv.h"
#include "wireguardif.h"
#include "lwip/ip.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"

#include <cz/kernel.h>
#include <cz/crypto.h>
#include <cz/mem.h>
#include <cz/net.h>
#include <stdio.h>
#include <string.h>

#define TS_WG_TAG          "ts_wg"
#define TS_PERIOD_MS       400u
#define TS_RELAY_AFTER_MS  5000u    /* no direct session by then: through the relay */

extern void wireguardif_network_rx(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                                   const ip_addr_t *addr, u16_t port);

static struct netif g_wg_netif;
static bool g_wg_up;
static bool g_force_relay;
static u64 g_down_ms[TS_MAX_PEERS];      /* since when a peer that is wanted has no session, 0 = it has, or gave up */
static cz_udp_t *g_udp;
static u8 g_peer_idx[TS_MAX_PEERS];
static int g_peer_map[TS_MAX_PEERS]; /* g_peer_idx slot -> t->peers[] index */
static int g_peer_cnt;
static u64 g_last_periodic_ms;

static const u8 k_disco_magic[6] = { 0x54, 0x53, 0xf0, 0x9f, 0x92, 0xac };

static err_t ts_derp_wg_tx(const uint8_t *peer_pubkey, const uint8_t *data, size_t len, void *ctx)
{
    ts_ctx_t *t = ctx;
    if (!peer_pubkey || !data || ts_derp_send(peer_pubkey, data, len) < 0)
        return ERR_CONN;
    if (t && t->perf.path == CZ_TS_PATH_NONE)
        t->perf.path = CZ_TS_PATH_DERP_RELAY;
    return ERR_OK;
}

static err_t ts_udp_wg_tx(uint32_t dest_ip, uint16_t port, const uint8_t *data,
                          size_t len, void *ctx)
{
    ts_ctx_t *t = ctx;
    if (!g_udp || !dest_ip || !data || len == 0)
        return ERR_CONN;
    int r = cz_udp_sendto(g_udp, dest_ip, port, data, len);
    if (r < 0)
        return ERR_IF;
    if (t)
        t->perf.direct_tx_pkts++;
    return ERR_OK;
}

static void key_to_b64(const u8 key[32], char out[48])
{
    cz_base64_encode(out, 48, key, 32);
}

static const ts_endpoint_t *pick_best_endpoint(const ts_peer_t *p, u32 local_ip)
{
    const ts_endpoint_t *best = NULL;
    const ts_endpoint_t *lan = NULL;
    for (int e = 0; e < p->n_endpoints; e++) {
        if (!p->endpoints[e].valid || !p->endpoints[e].ip)
            continue;
        if (!best)
            best = &p->endpoints[e];
        /* Highest priority: exact same /24 LAN subnet as wlan0. */
        if (local_ip && ((p->endpoints[e].ip & 0x00FFFFFFu) == (local_ip & 0x00FFFFFFu)))
            return &p->endpoints[e];
        u8 o0 = (u8)(p->endpoints[e].ip & 0xFFu);
        u8 o1 = (u8)((p->endpoints[e].ip >> 8) & 0xFFu);
        if (!lan && ((o0 == 192u && o1 == 168u) || o0 == 10u))
            lan = &p->endpoints[e];
    }
    return lan ? lan : best;
}

static void wg_add_peers(const ts_ctx_t *t)
{
    cz_netinfo_t ni;
    u32 local_ip = (cz_net_info(&ni) == 0 && ni.has_ip) ? ni.ip : 0;
    g_peer_cnt = 0;
    for (int i = 0; i < TS_MAX_PEERS; i++) {
        const ts_peer_t *p = &t->peers[i];
        if (!p->active || !p->key_valid || !p->vpn_ip)
            continue;
        char pub_b64[48];
        key_to_b64(p->public_key, pub_b64);
        struct wireguardif_peer wp;
        wireguardif_peer_init(&wp);
        wp.public_key = pub_b64;
        ip_addr_set_ip4_u32(&wp.allowed_ip, p->vpn_ip);
        IP_ADDR4(&wp.allowed_mask, 255, 255, 255, 255);
        wp.keep_alive = 25;
        const ts_endpoint_t *best = pick_best_endpoint(p, local_ip);
        if (best) {
            ip_addr_set_ip4_u32(&wp.endpoint_ip, best->ip);
            wp.endport_port = best->port;
        }
        u8 idx = WIREGUARDIF_INVALID_INDEX;
        if (wireguardif_add_peer(&g_wg_netif, &wp, &idx) == ERR_OK &&
            idx != WIREGUARDIF_INVALID_INDEX) {
            g_peer_idx[g_peer_cnt] = idx;
            g_peer_map[g_peer_cnt] = i;
            g_down_ms[g_peer_cnt] = best && p->online ? cz_time_ms() : 0;
            g_peer_cnt++;
            if (best && p->online) {
                (void)wireguardif_connect(&g_wg_netif, idx);
                cz_sleep_ms(15); /* pace handshakes so CYW43 TX queue never drops */
            } else if (!best && p->online && ts_derp_up()) {
                (void)wireguardif_connect_derp(&g_wg_netif, idx);
            }
        }
    }
}

int ts_wg_start(ts_ctx_t *t)
{
    ts_wg_stop(t);
    ts_derp_start(t);
    if (cz_udp_bind(0, WIREGUARDIF_DEFAULT_PORT, ts_work(), &g_udp) < 0) {
        snprintf(t->last_error, sizeof(t->last_error), "udp:51820 open failed");
        ts_derp_stop();
        return -CZ_EIO;
    }
    wireguardif_disable_socket_bind();

    static char priv_b64[48];
    key_to_b64(t->wg_priv, priv_b64);
    struct wireguardif_init_data wg_data;
    memset(&wg_data, 0, sizeof(wg_data));
    wg_data.private_key = priv_b64;
    wg_data.listen_port = WIREGUARDIF_DEFAULT_PORT;
    wg_data.bind_netif = NULL;

    ip4_addr_t ip, mask, gw;
    ip4_addr_set_u32(&ip, t->vpn_ip);
    IP4_ADDR(&mask, 255, 192, 0, 0); /* 100.64.0.0/10 Tailscale CGNAT */
    ip4_addr_set_zero(&gw);

    if (!netif_add(&g_wg_netif, &ip, &mask, &gw, &wg_data, wireguardif_init, ip_input)) {
        snprintf(t->last_error, sizeof(t->last_error), "wg0 netif_add failed");
        cz_udp_close(g_udp);
        g_udp = NULL;
        ts_derp_stop();
        return -CZ_ENOMEM;
    }
    g_wg_netif.name[0] = 'w';
    g_wg_netif.name[1] = 'g';
    netif_set_up(&g_wg_netif);
    netif_set_link_up(&g_wg_netif);
    wireguardif_set_udp_output(&g_wg_netif, ts_udp_wg_tx, t);
    wireguardif_set_derp_output(&g_wg_netif, ts_derp_wg_tx, t);

    wireguardif_force_derp_output(&g_wg_netif, g_force_relay);

    wg_add_peers(t);
    netif_set_link_up(&g_wg_netif);
    g_wg_up = true;
    g_last_periodic_ms = cz_time_ms();
    CZ_LOGI(TS_WG_TAG, "wg0 up (%d peers, derp=%s)", g_peer_cnt, ts_derp_up() ? "up" : "down");
    return 0;
}

void ts_wg_stop(ts_ctx_t *t)
{
    (void)t;
    if (g_wg_up) {
        wireguardif_detach_outputs(&g_wg_netif);
        wireguardif_shutdown(&g_wg_netif);
        netif_set_down(&g_wg_netif);
        netif_remove(&g_wg_netif);
        wireguardif_free(&g_wg_netif);
        g_wg_up = false;
        g_peer_cnt = 0;
    }
    if (g_udp) {
        cz_udp_close(g_udp);
        g_udp = NULL;
    }
    ts_derp_stop();
}

/* via: the node key of the sender when a relay brought the packet, else NULL. */
static void handle_disco_rx(ts_ctx_t *t, const u8 *pkt, size_t len, u32 src_ip, u16 src_port, const u8 *via)
{
    if (len < 62u)
        return;
    for (int i = 0; i < g_peer_cnt; i++) {
        const ts_peer_t *p = &t->peers[g_peer_map[i]];
        if (!p->disco_valid || memcmp(p->disco_key, pkt + 6, 32) != 0)
            continue;
        u8 plain[128];
        size_t plen = 0;
        ts_disco_type_t dt = ts_disco_parse(pkt, len, p->disco_key, t->disco_priv,
                                            NULL, NULL, plain, sizeof(plain), &plen);
        if (dt == TS_DISCO_PING && plen >= 14u) {
            u8 nonce[24], pong[128];
            cz_random_bytes(nonce, 24);
            size_t n = ts_disco_build_pong(pong, sizeof(pong), t->disco_pub,
                                           p->disco_key, t->disco_priv, nonce,
                                           plain + 2, src_ip, src_port);
            if (via) {              /* answers the way it came, and says nothing about a direct path */
                if (n > 0)
                    (void)ts_derp_send(via, pong, n);
                return;
            }
            if (n > 0 && g_udp) {
                (void)cz_udp_sendto(g_udp, src_ip, src_port, pong, n);
                CZ_LOGI(TS_WG_TAG, "DISCO pong -> %s (port %u)", p->hostname, src_port);
            }
            ip_addr_t ep;
            ip_addr_set_ip4_u32_val(ep, src_ip);
            (void)wireguardif_set_endpoint(&g_wg_netif, g_peer_idx[i], &ep, src_port);
            if (wireguardif_peer_is_up(&g_wg_netif, g_peer_idx[i], NULL, NULL) != ERR_OK)
                (void)wireguardif_connect(&g_wg_netif, g_peer_idx[i]);
        } else if (dt == TS_DISCO_PONG && !via) {
            ip_addr_t ep;
            ip_addr_set_ip4_u32_val(ep, src_ip);
            (void)wireguardif_set_endpoint(&g_wg_netif, g_peer_idx[i], &ep, src_port);
        }
        return;
    }
}

static void udp_poll_once(ts_ctx_t *t)
{
    if (!g_udp || !g_wg_up)
        return;
    static u8 buf[2048];
    for (int n = 0;; n++) {
        if (n == 16) {              /* the relays first */
            cz_sem_post(ts_work());
            break;
        }
        u32 sip = 0;
        u16 sport = 0;
        ssize_t r = cz_udp_recvfrom(g_udp, buf, sizeof(buf), &sip, &sport, 0);
        if (r <= 0)
            break;
        if (g_force_relay)
            continue;               /* as if nothing got through directly */
        if ((size_t)r >= 62u && memcmp(buf, k_disco_magic, 6) == 0) {
            handle_disco_rx(t, buf, (size_t)r, sip, sport, NULL);
        } else if (g_wg_netif.state) {
            struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)r, PBUF_RAM);
            if (p) {
                memcpy(p->payload, buf, (size_t)r);
                ip_addr_t sa;
                ip_addr_set_ip4_u32_val(sa, sip);
                wireguardif_network_rx(g_wg_netif.state, NULL, p, &sa, sport);
                t->perf.direct_rx_pkts++;
            }
        }
    }
}

/* A packet that a relay delivered from the node with this key. */
void ts_wg_from_derp(ts_ctx_t *t, const u8 key[32], const u8 *pkt, size_t len)
{
    if (!g_wg_up || !g_wg_netif.state)
        return;
    if (len >= 62u && memcmp(pkt, k_disco_magic, 6) == 0) {
        /* a pong names where the ping came from: Tailscale's address for "a relay", and the region */
        handle_disco_rx(t, pkt, len, PP_HTONL(0x7F030328u), (u16)t->derp_home, key);
        return;
    }
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)len, PBUF_RAM);
    if (!p)
        return;
    memcpy(p->payload, pkt, len);
    ip_addr_t zero;
    ip_addr_set_zero(&zero);
    wireguardif_network_rx(g_wg_netif.state, NULL, p, &zero, 0);
}

void ts_wg_force_relay(bool on)
{
    g_force_relay = on;
    if (g_wg_up)
        wireguardif_force_derp_output(&g_wg_netif, on);
}

bool ts_wg_relay_forced(void) { return g_force_relay; }

/* Sleeps until something comes or the 400 ms period of wireguardif is over. */
void ts_wg_tick(ts_ctx_t *t)
{
    const u64 due = g_last_periodic_ms + TS_PERIOD_MS, at = cz_time_ms();
    (void)cz_sem_wait(ts_work(), at < due ? (int)(due - at) : 0);
    while (cz_sem_wait(ts_work(), 0) == 0) { }      /* one round for all of it */
    udp_poll_once(t);
    ts_derp_tick(t);
    u64 now = cz_time_ms();
    if (g_wg_up && now - g_last_periodic_ms >= TS_PERIOD_MS) {
        g_last_periodic_ms = now;
        wireguardif_periodic(&g_wg_netif);
        /* Keep wg0 link up so lwIP routes 100.64.0.0/10 into WireGuard to
         * trigger on-demand handshakes. */
        netif_set_link_up(&g_wg_netif);
        for (int i = 0; i < g_peer_cnt; i++) {
            ip_addr_t ep;
            u16_t port = 0;
            if (wireguardif_peer_is_up(&g_wg_netif, g_peer_idx[i], &ep, &port) == ERR_OK) {
                g_down_ms[i] = 0;
                if (!ip_addr_isany(&ep) && port != 0 && !g_force_relay)
                    t->perf.path = CZ_TS_PATH_DIRECT_UDP;
                else if (t->perf.path == CZ_TS_PATH_NONE || g_force_relay)
                    t->perf.path = CZ_TS_PATH_DERP_RELAY;
            } else if (g_down_ms[i] && now > g_down_ms[i] + TS_RELAY_AFTER_MS && ts_derp_up()) {
                g_down_ms[i] = 0;                       /* once each time it is wanted */
                CZ_LOGI(TS_WG_TAG, "%s: no direct answer, through the relay", t->peers[g_peer_map[i]].hostname);
                (void)wireguardif_connect_derp(&g_wg_netif, g_peer_idx[i]);
            }
        }
    }
    cz_yield();
}

void ts_wg_wake_peer(const ts_ctx_t *t, u32 vpn_ip)
{
    if (!g_wg_up || !vpn_ip)
        return;
    for (int i = 0; i < g_peer_cnt; i++) {
        const ts_peer_t *p = &t->peers[g_peer_map[i]];
        if (p->vpn_ip != vpn_ip)
            continue;
        if (wireguardif_peer_is_up(&g_wg_netif, g_peer_idx[i], NULL, NULL) == ERR_OK)
            return;
        if (p->disco_valid && g_udp) {
            cz_netinfo_t ni;
            u32 lip = (cz_net_info(&ni) == 0 && ni.has_ip) ? ni.ip : 0;
            const ts_endpoint_t *ep = pick_best_endpoint(p, lip);
            if (ep) {
                u8 txid[12], nonce[24], dp[160];
                cz_random_bytes(txid, 12);
                cz_random_bytes(nonce, 24);
                size_t dn = ts_disco_build_ping(dp, sizeof(dp), t->disco_pub,
                                                p->disco_key, t->disco_priv,
                                                t->wg_pub, txid, nonce);
                if (dn > 0)
                    (void)cz_udp_sendto(g_udp, ep->ip, ep->port, dp, dn);
            }
        }
        if (p->n_endpoints == 0) {
            (void)wireguardif_connect_derp(&g_wg_netif, g_peer_idx[i]);
        } else {
            (void)wireguardif_connect(&g_wg_netif, g_peer_idx[i]);
            if (!g_down_ms[i])
                g_down_ms[i] = cz_time_ms();
        }
        return;
    }
}
