/* Live WireGuard (wg0) lwIP netif + Direct UDP + DERP TLS 1.2 relay (ts_wg.c).
 *
 * Uses vendored wireguardif.c (native lwIP UDP PCB for Direct UDP + DERP
 * fallback callback), mbedTLS 3.6.2 TLS 1.2 client, and nacl_box.c.
 * Tracks Direct UDP and DERP relay counters separately in t->perf. */
#include "ts_priv.h"
#include "wireguardif.h"
#include "nacl_box.h"
#include "mbedtls/base64.h"
#include "mbedtls/ssl.h"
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
#define DERP_FRAME_SRV_KEY 0x01
#define DERP_FRAME_CLI_INF 0x02
#define DERP_FRAME_SEND    0x04
#define DERP_FRAME_RECV    0x05
#define DERP_FRAME_KEEPALV 0x06
#define DERP_FRAME_PING    0x12
#define DERP_FRAME_PONG    0x13

extern void wireguardif_network_rx(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                                   const ip_addr_t *addr, u16_t port);

typedef struct {
    cz_sock_t *sk;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    bool tls_init;
    bool connected;
    int read_timeout_ms;
    u8 server_key[32];
} derp_conn_t;

static struct netif g_wg_netif;
static bool g_wg_up;
static derp_conn_t g_derp;
static cz_udp_t *g_udp;
static u8 g_peer_idx[TS_MAX_PEERS];
static int g_peer_map[TS_MAX_PEERS]; /* g_peer_idx slot -> t->peers[] index */
static int g_peer_cnt;
static u64 g_last_periodic_ms;

static const u8 k_disco_magic[6] = { 0x54, 0x53, 0xf0, 0x9f, 0x92, 0xac };

static int cz_tls_rng(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    cz_random_bytes(buf, len);
    return 0;
}

static int derp_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    derp_conn_t *d = ctx;
    if (!d || !d->sk)
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    ssize_t n = cz_sock_write(d->sk, buf, len);
    return n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : (int)n;
}

static int derp_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    derp_conn_t *d = ctx;
    if (!d || !d->sk)
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    ssize_t n = cz_sock_read(d->sk, buf, len, d->read_timeout_ms);
    if (n == 0)
        return MBEDTLS_ERR_SSL_WANT_READ;
    if (n < 0)
        return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    return (int)n;
}

static int derp_tls_write_all(derp_conn_t *d, const u8 *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        int r = mbedtls_ssl_write(&d->ssl, buf + off, len - off);
        if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ)
            continue;
        if (r <= 0)
            return -CZ_EIO;
        off += (size_t)r;
    }
    return 0;
}

static int derp_tls_read_exact(derp_conn_t *d, u8 *buf, size_t len, int timeout_ms)
{
    d->read_timeout_ms = timeout_ms;
    size_t got = 0;
    u64 deadline = cz_time_ms() + (u64)timeout_ms;
    while (got < len) {
        int r = mbedtls_ssl_read(&d->ssl, buf + got, len - got);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (cz_time_ms() >= deadline)
                return -CZ_ETIMEDOUT;
            continue;
        }
        if (r <= 0)
            return -CZ_EIO;
        got += (size_t)r;
    }
    return 0;
}

static int derp_write_frame(derp_conn_t *d, u8 type, const u8 *payload, u32 len)
{
    u8 hdr[5] = { type, (u8)(len >> 24), (u8)(len >> 16), (u8)(len >> 8), (u8)len };
    if (derp_tls_write_all(d, hdr, 5) < 0)
        return -CZ_EIO;
    return (len && payload) ? derp_tls_write_all(d, payload, len) : 0;
}

static void derp_close(void)
{
    if (g_derp.tls_init) {
        mbedtls_ssl_free(&g_derp.ssl);
        mbedtls_ssl_config_free(&g_derp.conf);
        g_derp.tls_init = false;
    }
    if (g_derp.sk) {
        cz_sock_close(g_derp.sk);
        g_derp.sk = NULL;
    }
    g_derp.connected = false;
}

static int derp_handshake(const ts_ctx_t *t, const char *host)
{
    char req[256];
    int rl = snprintf(req, sizeof(req),
        "GET /derp HTTP/1.1\r\nHost: %s\r\nUpgrade: DERP\r\n"
        "Connection: Upgrade\r\n\r\n", host);
    if (derp_tls_write_all(&g_derp, (const u8 *)req, (size_t)rl) < 0)
        return -CZ_EIO;

    u8 rbuf[512];
    size_t rpos = 0;
    while (rpos + 1 < sizeof(rbuf)) {
        if (derp_tls_read_exact(&g_derp, rbuf + rpos, 1, 5000) < 0)
            return -CZ_EIO;
        rpos++;
        if (rpos >= 4 && memcmp(rbuf + rpos - 4, "\r\n\r\n", 4) == 0)
            break;
    }
    if (rpos < 12 || strncmp((char *)rbuf, "HTTP/1.1 101", 12) != 0)
        return -CZ_EPROTO;

    u8 hdr[5], skbuf[40];
    if (derp_tls_read_exact(&g_derp, hdr, 5, 5000) < 0 || hdr[0] != DERP_FRAME_SRV_KEY)
        return -CZ_EPROTO;
    u32 slen = ((u32)hdr[1] << 24) | ((u32)hdr[2] << 16) | ((u32)hdr[3] << 8) | hdr[4];
    if (slen != 40u || derp_tls_read_exact(&g_derp, skbuf, 40, 5000) < 0)
        return -CZ_EPROTO;
    memcpy(g_derp.server_key, skbuf + 8, 32);

    static const char info_json[] = "{\"version\":2}";
    u8 nonce[24], cli[32 + 24 + sizeof(info_json) - 1 + 16];
    cz_random_bytes(nonce, 24);
    memcpy(cli, t->wg_pub, 32);
    memcpy(cli + 32, nonce, 24);
    if (nacl_box(cli + 56, (const u8 *)info_json, sizeof(info_json) - 1,
                 nonce, g_derp.server_key, t->wg_priv) != 0)
        return -CZ_EIO;
    return derp_write_frame(&g_derp, DERP_FRAME_CLI_INF, cli, (u32)sizeof(cli));
}

static int derp_connect(const ts_ctx_t *t)
{
    derp_close();
    char host[64];
    int region = t->derp_region > 0 ? t->derp_region : 20;
    snprintf(host, sizeof(host), "derp%d.tailscale.com", region);
    if (cz_tcp_connect(host, 443, 10000, &g_derp.sk) < 0)
        return -CZ_EIO;

    mbedtls_ssl_init(&g_derp.ssl);
    mbedtls_ssl_config_init(&g_derp.conf);
    g_derp.tls_init = true;
    g_derp.read_timeout_ms = 10000;
    if (mbedtls_ssl_config_defaults(&g_derp.conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0)
        goto fail;
    mbedtls_ssl_conf_authmode(&g_derp.conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&g_derp.conf, cz_tls_rng, NULL);
    if (mbedtls_ssl_setup(&g_derp.ssl, &g_derp.conf) != 0 ||
        mbedtls_ssl_set_hostname(&g_derp.ssl, host) != 0)
        goto fail;
    mbedtls_ssl_set_bio(&g_derp.ssl, &g_derp, derp_bio_send, derp_bio_recv, NULL);

    int hr;
    while ((hr = mbedtls_ssl_handshake(&g_derp.ssl)) != 0) {
        if (hr != MBEDTLS_ERR_SSL_WANT_READ && hr != MBEDTLS_ERR_SSL_WANT_WRITE)
            goto fail;
    }
    if (derp_handshake(t, host) < 0)
        goto fail;

    g_derp.connected = true;
    CZ_LOGI(TS_WG_TAG, "DERP connected (%s)", host);
    return 0;
fail:
    derp_close();
    return -CZ_EIO;
}

static err_t ts_derp_wg_tx(const uint8_t *peer_pubkey, const uint8_t *data, size_t len, void *ctx)
{
    ts_ctx_t *t = ctx;
    if (!g_derp.connected || !peer_pubkey || !data || len == 0 || len > 2048u)
        return ERR_CONN;
    u8 *frame = cz_malloc(32u + len);
    if (!frame)
        return ERR_MEM;
    memcpy(frame, peer_pubkey, 32);
    memcpy(frame + 32, data, len);
    int r = derp_write_frame(&g_derp, DERP_FRAME_SEND, frame, (u32)(32u + len));
    cz_free(frame);
    if (r < 0) {
        g_derp.connected = false;
        return ERR_CONN;
    }
    if (t) {
        t->perf.derp_tx_pkts++;
        if (t->perf.path == CZ_TS_PATH_NONE)
            t->perf.path = CZ_TS_PATH_DERP_RELAY;
    }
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
    size_t n = 0;
    mbedtls_base64_encode((u8 *)out, 48, &n, key, 32);
    out[n] = '\0';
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
            g_peer_cnt++;
            if (best && p->online) {
                (void)wireguardif_connect(&g_wg_netif, idx);
                cz_sleep_ms(15); /* pace handshakes so CYW43 TX queue never drops */
            } else if (!best && p->online && g_derp.connected) {
                (void)wireguardif_connect_derp(&g_wg_netif, idx);
            }
        }
    }
}

int ts_wg_start(ts_ctx_t *t)
{
    ts_wg_stop(t);
    (void)derp_connect(t);
    if (cz_udp_open(WIREGUARDIF_DEFAULT_PORT, &g_udp) < 0) {
        snprintf(t->last_error, sizeof(t->last_error), "udp:51820 open failed");
        derp_close();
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
        derp_close();
        return -CZ_ENOMEM;
    }
    g_wg_netif.name[0] = 'w';
    g_wg_netif.name[1] = 'g';
    netif_set_up(&g_wg_netif);
    netif_set_link_up(&g_wg_netif);
    wireguardif_set_udp_output(&g_wg_netif, ts_udp_wg_tx, t);
    wireguardif_set_derp_output(&g_wg_netif, ts_derp_wg_tx, t);

    wg_add_peers(t);
    netif_set_link_up(&g_wg_netif);
    g_wg_up = true;
    g_last_periodic_ms = cz_time_ms();
    CZ_LOGI(TS_WG_TAG, "wg0 up (%d peers, derp=%s)", g_peer_cnt, g_derp.connected ? "up" : "down");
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
    derp_close();
}

static void handle_disco_rx(ts_ctx_t *t, const u8 *pkt, size_t len, u32 src_ip, u16 src_port)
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
            if (n > 0 && g_udp) {
                (void)cz_udp_sendto(g_udp, src_ip, src_port, pong, n);
                CZ_LOGI(TS_WG_TAG, "DISCO pong -> %s (port %u)", p->hostname, src_port);
            }
            ip_addr_t ep;
            ip_addr_set_ip4_u32_val(ep, src_ip);
            (void)wireguardif_set_endpoint(&g_wg_netif, g_peer_idx[i], &ep, src_port);
            if (wireguardif_peer_is_up(&g_wg_netif, g_peer_idx[i], NULL, NULL) != ERR_OK)
                (void)wireguardif_connect(&g_wg_netif, g_peer_idx[i]);
        } else if (dt == TS_DISCO_PONG) {
            ip_addr_t ep;
            ip_addr_set_ip4_u32_val(ep, src_ip);
            (void)wireguardif_set_endpoint(&g_wg_netif, g_peer_idx[i], &ep, src_port);
        }
        return;
    }
}

static void udp_poll_once(ts_ctx_t *t, int wait_ms)
{
    if (!g_udp || !g_wg_up)
        return;
    static u8 buf[2048];
    int w = wait_ms;
    for (int n = 0; n < 16; n++) {
        u32 sip = 0;
        u16 sport = 0;
        ssize_t r = cz_udp_recvfrom(g_udp, buf, sizeof(buf), &sip, &sport, w);
        if (r <= 0)
            break;
        w = 0;
        if ((size_t)r >= 62u && memcmp(buf, k_disco_magic, 6) == 0) {
            handle_disco_rx(t, buf, (size_t)r, sip, sport);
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

static void derp_poll_once(ts_ctx_t *t, int wait_ms)
{
    if (!g_derp.connected)
        return;
    g_derp.read_timeout_ms = wait_ms;
    u8 hdr[5];
    int r = mbedtls_ssl_read(&g_derp.ssl, hdr, 5);
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
        return;
    if (r <= 0) {
        g_derp.connected = false;
        return;
    }
    if (r < 5 && derp_tls_read_exact(&g_derp, hdr + r, (size_t)(5 - r), 2000) < 0) {
        g_derp.connected = false;
        return;
    }
    u32 flen = ((u32)hdr[1] << 24) | ((u32)hdr[2] << 16) | ((u32)hdr[3] << 8) | hdr[4];
    if (flen > 4096u) {
        g_derp.connected = false;
        return;
    }
    u8 *buf = flen ? cz_malloc(flen) : NULL;
    if (flen && (!buf || derp_tls_read_exact(&g_derp, buf, flen, 3000) < 0)) {
        cz_free(buf);
        g_derp.connected = false;
        return;
    }
    if (hdr[0] == DERP_FRAME_RECV && flen > 32u && g_wg_up && g_wg_netif.state) {
        u32 plen = flen - 32u;
        struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)plen, PBUF_RAM);
        if (p) {
            memcpy(p->payload, buf + 32, plen);
            ip_addr_t zero;
            ip_addr_set_zero(&zero);
            wireguardif_network_rx(g_wg_netif.state, NULL, p, &zero, 0);
            t->perf.derp_rx_pkts++;
        }
    } else if (hdr[0] == DERP_FRAME_PING && flen == 8u) {
        (void)derp_write_frame(&g_derp, DERP_FRAME_PONG, buf, 8);
    }
    cz_free(buf);
}

void ts_wg_tick(ts_ctx_t *t, int wait_ms)
{
    udp_poll_once(t, wait_ms > 0 ? wait_ms : 20);
    if (g_derp.connected)
        derp_poll_once(t, 0);
    u64 now = cz_time_ms();
    if (g_wg_up && now - g_last_periodic_ms >= 400u) {
        g_last_periodic_ms = now;
        wireguardif_periodic(&g_wg_netif);
        /* Keep wg0 link up so lwIP routes 100.64.0.0/10 into WireGuard to
         * trigger on-demand handshakes. */
        netif_set_link_up(&g_wg_netif);
        for (int i = 0; i < g_peer_cnt; i++) {
            ip_addr_t ep;
            u16_t port = 0;
            if (wireguardif_peer_is_up(&g_wg_netif, g_peer_idx[i], &ep, &port) == ERR_OK) {
                if (!ip_addr_isany(&ep) && port != 0)
                    t->perf.path = CZ_TS_PATH_DIRECT_UDP;
                else if (t->perf.path == CZ_TS_PATH_NONE)
                    t->perf.path = CZ_TS_PATH_DERP_RELAY;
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
        (void)wireguardif_connect(&g_wg_netif, g_peer_idx[i]);
        return;
    }
}
