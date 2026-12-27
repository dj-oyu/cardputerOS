/* DERP relays: which region is ours, and the connections to them (ts_derp.c).
 *
 * The control server sends the list of regions (DERPMap).  Our home is the one
 * that answers a STUN request first, or tailscale.derp_region; peers send to us
 * there, so the control server is told.  A packet for a peer goes to that peer's
 * home, over a second connection when it is another region.
 *
 * Every TLS connection belongs to the worker thread.  WireGuard sends from any
 * thread, so ts_derp_send() only queues.  A relay's certificate is not checked:
 * it only carries WireGuard packets, which are encrypted end to end. */
#include "ts_priv.h"
#include "nacl_box.h"

#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/net.h>
#include <cz/tls.h>
#include <stdio.h>
#include <string.h>

#define TAG               "ts_derp"
#define FRAME_SRV_KEY     0x01
#define FRAME_CLIENT_INFO 0x02
#define FRAME_SEND        0x04
#define FRAME_RECV        0x05
#define FRAME_PREFERRED   0x07
#define FRAME_PING        0x12
#define FRAME_PONG        0x13

#define CONNS             4         /* [0] is the home                                */
#define QUEUE             32
#define CONNECT_MS        5000
#define IDLE_MS           60000u    /* another region without traffic is closed       */
#define SILENT_MS         150000u   /* the server sends something every 60 s          */

typedef struct {
    cz_tls_t *tls;
    int region;                     /* 0 = free                                       */
    u64 rx_ms, tx_ms, retry_ms;
    int fails;
} conn_t;
static conn_t g_conn[CONNS];
static struct { u8 *frame; u32 len; } g_q[QUEUE];       /* frame: peer key, packet    */
static u32 g_q_head, g_q_tail;
static bool g_running;

cz_sock_t *tls_sock(cz_tls_t *t);   /* net/tls/tls.c */

cz_sem_t *ts_work(void)
{
    static cz_sem_t work;
    static bool ready;
    if (!ready)
        cz_sem_init(&work, 0);
    ready = true;
    return &work;
}

/* ---- the nearest region ---------------------------------------------------- */
int ts_derp_choose(ts_ctx_t *t, volatile bool *stop)
{
    if (t->derp_region > 0 && ts_derp_find(t, t->derp_region))
        return t->derp_region;
    if (t->derp_region > 0)
        CZ_LOGW(TAG, "region %d is not in the tailnet's list: looking for the nearest", t->derp_region);
    cz_udp_t *u = NULL;
    u8 txid[TS_MAX_REGIONS][12], buf[512];
    u64 sent[TS_MAX_REGIONS] = { 0 };
    u32 *rtt = t->region_us;
    memset(rtt, 0, sizeof(t->region_us));
    int asked = 0, heard = 0;
    if (cz_udp_open(0, &u) < 0)
        return ts_derp_nearest(t, rtt);
    u64 end = 0;
    for (int i = 0; !*stop;) {
        if (i < t->n_regions) {
            const ts_derp_node_t *n = &t->regions[i].node[0];
            u32 ip = n->ip;
            const size_t len = ts_stun_build_request(buf, sizeof(buf), txid[i]);
            if (!t->regions[i].avoid && n->stun_port && (ip || cz_dns_resolve(n->host, &ip, 1000) == 0)) {
                sent[i] = cz_time_us();
                if (cz_udp_sendto(u, ip, n->stun_port, buf, len) >= 0)
                    asked++;
            }
            if (++i == t->n_regions)
                end = cz_time_us() + 600000u;
        }
        const u64 now = cz_time_us();
        if (i >= t->n_regions && (now >= end || heard >= asked))
            break;
        /* between two requests 3 ms, so that the radio's queue does not overflow */
        const ssize_t r = cz_udp_recvfrom(u, buf, sizeof(buf), NULL, NULL, i < t->n_regions ? 3 : (int)((end - now) / 1000u) + 1);
        const u64 at = cz_time_us();
        for (int k = 0; r > 0 && k < i; k++) {
            u32 ip;
            u16 port;
            if (sent[k] && !rtt[k] && ts_stun_parse_response(buf, (size_t)r, txid[k], &ip, &port) == 0) {
                rtt[k] = (u32)(at - sent[k]);
                heard++;
                /* later answers are farther away */
                if (end)
                    end = CZ_MIN(end, at + 100000u);
                break;
            }
        }
    }
    cz_udp_close(u);
    const int home = ts_derp_nearest(t, rtt);
    for (int i = 0; i < t->n_regions; i++)
        if (t->regions[i].id == home)
            CZ_LOGI(TAG, "home region %d (%s), %u us; %d of %d answered", home, t->regions[i].code, rtt[i], heard, asked);
    return home;
}

/* ---- one connection --------------------------------------------------------- */
static int read_exact(cz_tls_t *tls, u8 *buf, size_t len, int timeout_ms)
{
    const u64 end = cz_time_ms() + (u64)timeout_ms;
    for (size_t got = 0; got < len;) {
        const u64 now = cz_time_ms();
        const ssize_t r = cz_tls_read(tls, buf + got, len - got, now < end ? (int)(end - now) : 0);
        if (r <= 0)
            return r == -CZ_ETIMEDOUT ? -CZ_ETIMEDOUT : -CZ_EIO;
        got += (size_t)r;
    }
    return 0;
}

static u32 frame_len(const u8 *h) { return (u32)h[1] << 24 | (u32)h[2] << 16 | (u32)h[3] << 8 | h[4]; }

static int write_frame(cz_tls_t *tls, u8 type, const u8 *payload, u32 len)
{
    const u8 hdr[5] = { type, (u8)(len >> 24), (u8)(len >> 16), (u8)(len >> 8), (u8)len };
    return cz_tls_write(tls, hdr, 5) < 0 || cz_tls_write(tls, payload, len) < 0 || cz_tls_flush(tls) < 0 ? -CZ_EIO : 0;
}

static int handshake(const ts_ctx_t *t, cz_tls_t *tls, const char *host, bool home)
{
    char req[192];
    const int rl = snprintf(req, sizeof(req), "GET /derp HTTP/1.1\r\nHost: %s\r\nUpgrade: DERP\r\nConnection: Upgrade\r\n\r\n", host);
    if (cz_tls_write(tls, req, (size_t)rl) < 0 || cz_tls_flush(tls) < 0)
        return -CZ_EIO;
    u8 b[1024];
    size_t n = 0;
    do {                            /* frames follow at once: not a byte too many */
        if (n == sizeof(b) || read_exact(tls, b + n, 1, CONNECT_MS) < 0)
            return -CZ_EIO;
        n++;
    } while (n < 4 || memcmp(b + n - 4, "\r\n\r\n", 4) != 0);
    if (n < 12 || memcmp(b, "HTTP/1.1 101", 12) != 0)
        return -CZ_EPROTO;

    /* 8 bytes "DERP" and a key symbol, then the server's key */
    if (read_exact(tls, b, 45, CONNECT_MS) < 0 || b[0] != FRAME_SRV_KEY || frame_len(b) != 40u)
        return -CZ_EPROTO;
    static const char info[] = "{\"version\":2}";
    u8 cli[32 + 24 + sizeof(info) - 1 + 16];
    memcpy(cli, t->wg_pub, 32);
    cz_random_bytes(cli + 32, 24);
    if (nacl_box(cli + 56, (const u8 *)info, sizeof(info) - 1, cli + 32, b + 13, t->wg_priv) != 0)
        return -CZ_EIO;
    const u8 yes = home;
    if (write_frame(tls, FRAME_CLIENT_INFO, cli, (u32)sizeof(cli)) < 0)
        return -CZ_EIO;
    return write_frame(tls, FRAME_PREFERRED, &yes, 1);
}

static void hang_up(conn_t *c)
{
    if (c->tls)
        cz_tls_close(c->tls);
    c->tls = NULL;
}

static void lost(conn_t *c, const char *why)
{
    CZ_LOGW(TAG, "region %d: %s", c->region, why);
    hang_up(c);
    /* connecting blocks the worker: 5 s, 10 s, ... 5 min apart */
    c->retry_ms = cz_time_ms() + CZ_MIN(5000u << CZ_MIN(c->fails, 6), 300000u);
    c->fails++;
}

static void dial(const ts_ctx_t *t, conn_t *c)
{
    const ts_derp_region_t *r = ts_derp_find(t, c->region);
    for (int i = 0; r && i < r->n_nodes && !c->tls; i++) {
        const ts_derp_node_t *n = &r->node[i];
        if (cz_tls_connect(n->host, n->port, CZ_TLS_INSECURE, CONNECT_MS, &c->tls) < 0) {
            c->tls = NULL;
            continue;
        }
        if (handshake(t, c->tls, n->host, c == g_conn) < 0) {
            hang_up(c);
            continue;
        }
        c->rx_ms = c->tx_ms = cz_time_ms();
        cz_sock_set_notify(tls_sock(c->tls), ts_work());
        cz_sem_post(ts_work());       /* what came with the handshake */
        CZ_LOGI(TAG, "connected to region %d (%s)", c->region, n->host);
        return;
    }
    lost(c, "no connection");
}

/* ---- sending ------------------------------------------------------------------ */
int ts_derp_send(const u8 key[32], const u8 *data, size_t len)
{
    if (!g_running || !len || len > 2048u || g_q_head - g_q_tail >= QUEUE)
        return -CZ_ENOMEM;
    u8 *f = cz_malloc(32u + len);
    if (!f)
        return -CZ_ENOMEM;
    memcpy(f, key, 32);
    memcpy(f + 32, data, len);
    g_q[g_q_head % QUEUE].frame = f;
    g_q[g_q_head++ % QUEUE].len = (u32)(32u + len);
    cz_sem_post(ts_work());
    return 0;
}

/* The connection to a peer's home; ours when it is not known. */
static conn_t *conn_for(const ts_ctx_t *t, const u8 *key)
{
    int region = 0;
    for (int i = 0; i < TS_MAX_PEERS; i++)
        if (t->peers[i].active && !memcmp(t->peers[i].public_key, key, 32))
            region = t->peers[i].home_derp;
    if (!region || region == g_conn[0].region || !ts_derp_find(t, region))
        return g_conn;
    conn_t *use = &g_conn[1];
    for (conn_t *c = &g_conn[1]; c < g_conn + CONNS; c++) {
        if (c->region == region)
            return c;
        if (!c->region || (use->region && c->tx_ms < use->tx_ms))
            use = c;
    }
    hang_up(use);
    *use = (conn_t){ .region = region };
    return use;
}

static void drain(ts_ctx_t *t)
{
    while (g_q_tail != g_q_head) {
        u8 *f = g_q[g_q_tail % QUEUE].frame;
        const u32 len = g_q[g_q_tail++ % QUEUE].len;
        conn_t *c = conn_for(t, f);
        if (!c->tls && cz_time_ms() >= c->retry_ms)
            dial(t, c);
        if (c->tls) {
            if (write_frame(c->tls, FRAME_SEND, f, len) < 0) {
                lost(c, "write failed");
            } else {
                c->tx_ms = cz_time_ms();
                t->perf.derp_tx_pkts++;
            }
        }
        cz_free(f);
    }
}

/* ---- receiving ---------------------------------------------------------------- */
static void receive(ts_ctx_t *t, conn_t *c)
{
    u8 h[5];
    for (int n = 0; c->tls; n++) {
        if (n == 16) {              /* the others first */
            cz_sem_post(ts_work());
            return;
        }
        const ssize_t r = cz_tls_read(c->tls, h, 5, 0);
        if (r == -CZ_ETIMEDOUT)
            break;
        if (r <= 0 || (r < 5 && read_exact(c->tls, h + r, (size_t)(5 - r), 2000) < 0)) {
            lost(c, "closed");
            return;
        }
        const u32 len = frame_len(h);
        u8 *b = len <= 65536u ? cz_malloc(len + 1u) : NULL;
        if (!b || (len && read_exact(c->tls, b, len, 3000) < 0)) {
            cz_free(b);
            lost(c, "bad frame");
            return;
        }
        c->rx_ms = cz_time_ms();
        c->fails = 0;
        if (h[0] == FRAME_RECV && len > 32u && len <= 32u + 2048u) {
            t->perf.derp_rx_pkts++;
            c->tx_ms = c->rx_ms;
            ts_wg_from_derp(t, b, b + 32, len - 32u);
        } else if (h[0] == FRAME_PING && len == 8u && write_frame(c->tls, FRAME_PONG, b, 8) < 0) {
            lost(c, "write failed");
        }
        cz_free(b);
    }
}

/* ---- life --------------------------------------------------------------------- */
void ts_derp_start(ts_ctx_t *t)
{
    ts_derp_stop();
    g_running = true;
    g_conn[0].region = t->derp_home;
    if (t->derp_home)
        dial(t, g_conn);
}

void ts_derp_stop(void)
{
    g_running = false;
    for (int i = 0; i < CONNS; i++)
        hang_up(&g_conn[i]);
    memset(g_conn, 0, sizeof(g_conn));
    while (g_q_tail != g_q_head)
        cz_free(g_q[g_q_tail++ % QUEUE].frame);
}

bool ts_derp_up(void) { return g_conn[0].tls != NULL; }

void ts_derp_tick(ts_ctx_t *t)
{
    drain(t);
    for (conn_t *c = g_conn; c < g_conn + CONNS; c++) {
        const u64 now = cz_time_ms();
        if (c->tls) {
            receive(t, c);
            if (c->tls && c != g_conn && now > c->tx_ms + IDLE_MS)
                hang_up(c);
            else if (c->tls && now > c->rx_ms + SILENT_MS)
                lost(c, "silent");
        } else if (c == g_conn && c->region && now >= c->retry_ms) {
            dial(t, c);
        }
    }
    drain(t);                       /* the answers to what came */
}
