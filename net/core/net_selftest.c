/* Network self test, built with: python3 tools/build.py -B build/net -D CZ_SELFTEST_NET
 *
 * Part 1 (always): loopback (127.0.0.1) TCP echo/sink servers and clients via
 * the cz_sock API: basic echo, timeouts, refused, FIN/RST semantics, close
 * from another thread, concurrent clients, large transfer, many sequential
 * connections, UDP, ping, DNS local names, leak check.
 * Part 2 (when a netdev exists, e.g. czrun --net): DHCP lease, ping gateway,
 * DNS, HTTP GET to the host (10.0.2.2:CZ_NETTEST_HTTP_PORT), an echo server on
 * :22 reached from the host through the 2222 forward.
 * Prints "NETTEST PASSED" or "NETTEST FAILED (n failures)".            */
#ifdef CZ_SELFTEST_NET
#include "net_priv.h"
#include "lwip/dns.h"
#include <cz/ssh.h>
#include <stdio.h>
#include <string.h>

#pragma weak cz_sshd_running
#pragma weak cz_sshd_stop
#pragma weak cz_sshd_start

#ifndef CZ_NETTEST_HTTP_PORT
#define CZ_NETTEST_HTTP_PORT 18080
#endif
#ifndef CZ_NETTEST_ECHO_WAIT_MS
#define CZ_NETTEST_ECHO_WAIT_MS 60000
#endif

#define T "nettest"
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; CZ_LOGE(T, "FAIL %s:%d %s", __FILE__, __LINE__, #c); } } while (0)

static u32 lcg(u32 *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

/* ---- servers ---------------------------------------------------------------- */
static void echo_conn(void *arg)
{
    cz_sock_t *c = arg;
    char buf[3000];
    for (;;) {
        ssize_t n = cz_sock_read(c, buf, sizeof(buf), -1);
        if (n <= 0)
            break;
        if (cz_sock_write(c, buf, (size_t)n) != n)
            break;
    }
    cz_sock_close(c);
}

static volatile int echo_accepted;
static void echo_srv(void *arg)
{
    cz_sock_t *l = arg;
    for (;;) {
        cz_sock_t *c;
        int r = cz_tcp_accept(l, &c, -1);
        if (r == -CZ_ECLOSED)
            break;
        if (r < 0)
            continue;
        echo_accepted++;
        if (!cz_thread_create("echo-c", echo_conn, c, 16 * 1024, CZ_PRIO_NORMAL))
            cz_sock_close(c);
    }
}

/* sink: count bytes + checksum until FIN, then reply with both */
static void sink_srv(void *arg)
{
    cz_sock_t *l = arg;
    cz_sock_t *c;
    if (cz_tcp_accept(l, &c, 5000) < 0)
        return;
    static u8 buf[8192];
    u32 count = 0, sum = 0;
    for (;;) {
        ssize_t n = cz_sock_read(c, buf, sizeof(buf), 10000);
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++)
            sum = sum * 31 + buf[i];
        count += (u32)n;
    }
    u32 res[2] = { count, sum };
    cz_sock_write(c, res, sizeof(res));
    cz_sock_close(c);
}

/* ---- client helpers ---------------------------------------------------------- */
static int read_full(cz_sock_t *s, void *buf, size_t n, int timeout_ms)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = cz_sock_read(s, (u8 *)buf + got, n - got, timeout_ms);
        if (r <= 0)
            return r == 0 ? -CZ_ETIMEDOUT : (int)r;
        got += (size_t)r;
    }
    return 0;
}

static cz_sem_t client_done;
static volatile int client_errors;

static void echo_client(void *arg)
{
    u32 seed = (u32)(uintptr_t)arg * 7919u + 1;
    static const size_t total = 256 * 1024;
    u8 *tx = cz_malloc(8192), *rx = cz_malloc(8192);
    cz_sock_t *s = NULL;
    int r = cz_tcp_connect("127.0.0.1", 7777, 5000, &s);
    if (r < 0 || !tx || !rx) {
        CZ_LOGE(T, "client %d: connect %d", (int)(uintptr_t)arg, r);
        client_errors++;
        goto out;
    }
    for (size_t done = 0; done < total;) {
        size_t chunk = 1 + lcg(&seed) % 8192;
        if (chunk > total - done)
            chunk = total - done;
        for (size_t i = 0; i < chunk; i++)
            tx[i] = (u8)lcg(&seed);
        if (cz_sock_write(s, tx, chunk) != (ssize_t)chunk) {
            client_errors++;
            break;
        }
        if (read_full(s, rx, chunk, 5000) < 0 || memcmp(tx, rx, chunk) != 0) {
            CZ_LOGE(T, "client %d: echo mismatch at %u", (int)(uintptr_t)arg, (unsigned)done);
            client_errors++;
            break;
        }
        done += chunk;
    }
out:
    if (s)
        cz_sock_close(s);
    cz_free(tx);
    cz_free(rx);
    cz_sem_post(&client_done);
}

static cz_sock_t *blocked_sock;
static volatile ssize_t blocked_result = 1;
static void blocked_reader(void *arg)
{
    char b[16];
    blocked_result = cz_sock_read(blocked_sock, b, sizeof(b), -1);
    cz_sem_post(&client_done);
}

static void blocked_acceptor(void *arg)
{
    cz_sock_t *c = NULL;
    blocked_result = cz_tcp_accept(blocked_sock, &c, -1);
    cz_sem_post(&client_done);
}

/* ---- part 1: loopback ------------------------------------------------------------ */
static void test_loopback(void)
{
    cz_heap_stats_t h0, h1;
    cz_net_stats_t st0;
    cz_net_stats(&st0);           /* baseline: e.g. the DHCP state of pv0 */
    cz_sock_t *l = NULL, *s = NULL, *c = NULL;
    char buf[64];
    int r;

    cz_sem_init(&client_done, 0);
    CHECK(cz_tcp_listen(7777, 8, &l) == 0);
    CHECK(cz_thread_create("echo-srv", echo_srv, l, 16 * 1024, CZ_PRIO_NORMAL) != NULL);
    cz_sleep_ms(20);
    cz_heap_stats(&h0);

    /* basic echo */
    r = cz_tcp_connect("127.0.0.1", 7777, 2000, &s);
    CHECK(r == 0);
    if (r == 0) {
        u32 ip; u16 port;
        CHECK(cz_sock_peer(s, &ip, &port) == 0 && port == 7777 && ip == 0x0100007f);
        CHECK(cz_sock_write(s, "hello", 5) == 5);
        CHECK(read_full(s, buf, 5, 2000) == 0 && memcmp(buf, "hello", 5) == 0);
        /* read timeout on an idle connection */
        u64 t0 = cz_time_ms();
        CHECK(cz_sock_read(s, buf, sizeof(buf), 100) == 0);
        u64 dt = cz_time_ms() - t0;
        CHECK(dt >= 100 && dt < 300);
        CHECK(cz_sock_read(s, buf, sizeof(buf), 0) == 0);   /* poll */
        CHECK(cz_sock_avail(s) == 0);
        CHECK(cz_sock_close(s) == 0);
    }
    CZ_LOGI(T, "basic echo + read timeout ok");

    /* refused */
    s = NULL;
    r = cz_tcp_connect("127.0.0.1", 7779, 2000, &s);
    CHECK(r == -CZ_ECONNREFUSED);
    CZ_LOGI(T, "connect to closed port -> %d", r);

    /* no route (with a real uplink the NAT may refuse or time out instead) */
    r = cz_tcp_connect("10.255.255.1", 80, 1000, &s);
    CHECK(r == -CZ_EHOSTUNREACH || r == -CZ_ETIMEDOUT || r == -CZ_ECONNREFUSED);
    CZ_LOGI(T, "connect without route -> %d", r);

    /* accept timeout + port in use */
    cz_sock_t *l2 = NULL, *l3 = NULL;
    CHECK(cz_tcp_listen(7778, 2, &l2) == 0);
    u64 t0 = cz_time_ms();
    CHECK(cz_tcp_accept(l2, &c, 50) == -CZ_ETIMEDOUT);
    CHECK(cz_time_ms() - t0 >= 50);
    CHECK(cz_tcp_listen(7778, 2, &l3) == -CZ_EBUSY);

    /* peer close -> FIN -> -CZ_ECLOSED; abort -> -CZ_ECONNRESET */
    for (int mode = 0; mode < 2; mode++) {
        s = c = NULL;
        CHECK(cz_tcp_connect("127.0.0.1", 7778, 2000, &s) == 0);
        CHECK(cz_tcp_accept(l2, &c, 2000) == 0);
        if (s && c) {
            CHECK(cz_sock_write(c, "bye", 3) == 3);
            if (mode == 0)
                cz_sock_close(c);
            else
                cz_sock_abort(c);
            ssize_t n = cz_sock_read(s, buf, sizeof(buf), 2000);
            if (mode == 0) {
                CHECK(n == 3);
                n = cz_sock_read(s, buf, sizeof(buf), 2000);
                CHECK(n == -CZ_ECLOSED);
                CHECK(cz_sock_write(s, "x", 1) == 1);   /* half-closed: still writable */
            } else {
                CHECK(n == -CZ_ECONNRESET || n == 3);
                if (n == 3)
                    n = cz_sock_read(s, buf, sizeof(buf), 2000);
                CHECK(n == -CZ_ECONNRESET);
                CHECK(cz_sock_write(s, "x", 1) == -CZ_ECONNRESET);
            }
            CZ_LOGI(T, "%s -> read %d", mode ? "abort" : "close", (int)n);
            cz_sock_close(s);
        }
    }

    /* shutdown (half close) */
    s = c = NULL;
    CHECK(cz_tcp_connect("127.0.0.1", 7778, 2000, &s) == 0);
    CHECK(cz_tcp_accept(l2, &c, 2000) == 0);
    if (s && c) {
        CHECK(cz_sock_write(s, "abc", 3) == 3);
        CHECK(cz_sock_shutdown(s) == 0);
        CHECK(read_full(c, buf, 3, 2000) == 0);
        CHECK(cz_sock_read(c, buf, sizeof(buf), 2000) == -CZ_ECLOSED);
        CHECK(cz_sock_write(c, "def", 3) == 3);
        CHECK(read_full(s, buf, 3, 2000) == 0 && memcmp(buf, "def", 3) == 0);
        cz_sock_close(c);
        cz_sock_close(s);
    }

    /* close right after filling the peer's window; the peer reads late:
     * the FIN must follow promptly once the window opens (no ~1.5 s RTO) */
    s = c = NULL;
    CHECK(cz_tcp_connect("127.0.0.1", 7778, 2000, &s) == 0);
    CHECK(cz_tcp_accept(l2, &c, 2000) == 0);
    if (s && c) {
        static u8 fill[24000];
        memset(fill, 0x5a, sizeof(fill));
        CHECK(cz_sock_write(s, fill, 20000) == 20000);   /* > receive window */
        cz_sock_close(s);
        cz_sleep_ms(300);
        u64 t1 = cz_time_ms();
        size_t total = 0;
        ssize_t n;
        while ((n = cz_sock_read(c, fill, sizeof(fill), 3000)) > 0)
            total += (size_t)n;
        u64 dt = cz_time_ms() - t1;
        CHECK(n == -CZ_ECLOSED && total == 20000);
        CHECK(dt < 500);
        CZ_LOGI(T, "late reader: %u bytes + FIN in %llu ms", (unsigned)total, (unsigned long long)dt);
        cz_sock_close(c);
    }

    /* close from another thread while blocked in read */
    s = c = NULL;
    CHECK(cz_tcp_connect("127.0.0.1", 7778, 2000, &s) == 0);
    CHECK(cz_tcp_accept(l2, &c, 2000) == 0);
    if (s && c) {
        blocked_sock = s;
        cz_thread_create("blocked", blocked_reader, NULL, 8192, CZ_PRIO_NORMAL);
        cz_sleep_ms(20);
        cz_sock_close(s);
        CHECK(cz_sem_wait(&client_done, 1000) == 0);
        CHECK(blocked_result == -CZ_ECLOSED);
        cz_sock_close(c);
    }
    /* listener close wakes a blocked accept */
    blocked_sock = l2;
    blocked_result = 1;
    cz_thread_create("blocked-acc", blocked_acceptor, NULL, 8192, CZ_PRIO_NORMAL);
    cz_sleep_ms(20);
    cz_sock_close(l2);
    CHECK(cz_sem_wait(&client_done, 1000) == 0);
    CHECK(blocked_result == -CZ_ECLOSED);
    CZ_LOGI(T, "close/abort/shutdown semantics ok");

    /* concurrent echo clients */
    const int nclients = 8;
    client_errors = 0;
    u64 tc = cz_time_ms();
    for (int i = 0; i < nclients; i++)
        CHECK(cz_thread_create("echo-cl", echo_client, (void *)(uintptr_t)i, 16 * 1024, CZ_PRIO_NORMAL));
    for (int i = 0; i < nclients; i++)
        CHECK(cz_sem_wait(&client_done, 30000) == 0);
    CHECK(client_errors == 0);
    CZ_LOGI(T, "%d concurrent clients x 256 KB echoed in %llu ms", nclients,
            (unsigned long long)(cz_time_ms() - tc));

    /* large one-way transfer to a sink */
    cz_sock_t *ls = NULL;
    CHECK(cz_tcp_listen(7780, 1, &ls) == 0);
    cz_thread_create("sink", sink_srv, ls, 16 * 1024, CZ_PRIO_NORMAL);
    s = NULL;
    CHECK(cz_tcp_connect("127.0.0.1", 7780, 2000, &s) == 0);
    if (s) {
        const u32 total = 4 * 1024 * 1024;
        u8 *blk = cz_malloc(32768);
        u32 seed = 42, sum = 0;
        u64 t1 = cz_time_ms();
        bool ok = blk != NULL;
        for (u32 done = 0; ok && done < total; done += 32768) {
            for (int i = 0; i < 32768; i++) {
                blk[i] = (u8)lcg(&seed);
                sum = sum * 31 + blk[i];
            }
            ok = cz_sock_write(s, blk, 32768) == 32768;
        }
        CHECK(ok);
        u64 t2 = cz_time_ms();
        CHECK(cz_sock_shutdown(s) == 0);
        u32 res[2] = { 0, 0 };
        CHECK(read_full(s, res, sizeof(res), 10000) == 0);
        u64 ms = cz_time_ms() - t1, close_ms = cz_time_ms() - t2;
        CHECK(res[0] == total && res[1] == sum);
        CHECK(close_ms < 500);    /* FIN not lost in a full window (lwIP patch) */
        CZ_LOGI(T, "4 MB transfer: %u bytes, checksum %s, %llu ms (%llu KB/s), close %llu ms",
                res[0], res[1] == sum ? "ok" : "BAD", (unsigned long long)ms,
                (unsigned long long)(ms ? 4096ULL * 1000 / ms : 0), (unsigned long long)close_ms);
        cz_free(blk);
        cz_sock_close(s);
    }
    cz_sock_close(ls);

    /* many sequential short connections (TIME_WAIT recycling) */
    int seq_ok = 0;
    for (int i = 0; i < 100; i++) {
        s = NULL;
        if (cz_tcp_connect("127.0.0.1", 7777, 2000, &s) < 0)
            continue;
        char msg[16];
        int n = snprintf(msg, sizeof(msg), "conn %d", i);
        if (cz_sock_write(s, msg, (size_t)n) == n && read_full(s, buf, (size_t)n, 2000) == 0 &&
            memcmp(buf, msg, (size_t)n) == 0)
            seq_ok++;
        cz_sock_close(s);
    }
    CHECK(seq_ok == 100);
    CZ_LOGI(T, "100 sequential connections: %d ok", seq_ok);

    /* UDP */
    cz_udp_t *u1 = NULL, *u2 = NULL;
    CHECK(cz_udp_open(9999, &u1) == 0);
    CHECK(cz_udp_open(0, &u2) == 0);
    if (u1 && u2) {
        CHECK(cz_udp_sendto(u2, 0x0100007f, 9999, "ping", 4) == 4);
        u32 ip = 0; u16 port = 0;
        ssize_t n = cz_udp_recvfrom(u1, buf, sizeof(buf), &ip, &port, 1000);
        CHECK(n == 4 && memcmp(buf, "ping", 4) == 0 && ip == 0x0100007f && port != 0);
        CHECK(cz_udp_sendto(u1, ip, port, "pong!", 5) == 5);
        n = cz_udp_recvfrom(u2, buf, 3, &ip, &port, 1000);   /* truncated */
        CHECK(n == 3 && memcmp(buf, "pon", 3) == 0 && port == 9999);
        t0 = cz_time_ms();
        CHECK(cz_udp_recvfrom(u1, buf, sizeof(buf), NULL, NULL, 50) == -CZ_ETIMEDOUT);
        CHECK(cz_time_ms() - t0 >= 50);
        for (int i = 0; i < 20; i++)
            cz_udp_sendto(u2, 0x0100007f, 9999, &i, sizeof(i));
        int got = 0;
        while (cz_udp_recvfrom(u1, buf, sizeof(buf), NULL, NULL, 100) == sizeof(int))
            got++;
        CHECK(got == 20);
        cz_udp_t *u3 = NULL;
        CHECK(cz_udp_open(9999, &u3) == -CZ_EBUSY);
    }
    cz_udp_close(u1);
    cz_udp_close(u2);
    CZ_LOGI(T, "udp ok");

    /* ping + DNS (local) */
    u32 rtt = 0;
    CHECK(cz_ping(0x0100007f, 1000, &rtt) == 0);
    CZ_LOGI(T, "ping 127.0.0.1: %u us", rtt);
    u32 ip = 0;
    CHECK(cz_dns_resolve("localhost", &ip, 1000) == 0 && ip == 0x0100007f);
    CHECK(cz_dns_resolve("192.168.1.20", &ip, 1000) == 0 && ip == 0x1401a8c0);
    char str[16];
    cz_ip_to_str(0x1401a8c0, str);
    CHECK(strcmp(str, "192.168.1.20") == 0);

    /* shut everything down and look for leaks */
    cz_sock_close(l);
    cz_sleep_ms(300);
    cz_net_stats_t st;
    cz_net_stats(&st);
    cz_heap_stats(&h1);
    CZ_LOGI(T, "after close: socks %d/%d pcbs active %d listen %d tw %d, pool %u, lwip heap %u, "
               "kernel heap %+ld bytes (baseline lwip heap %u)", st.tcp_socks, st.udp_socks, st.tcp_pcbs_active,
            st.tcp_pcbs_listen, st.tcp_pcbs_timewait, st.pbuf_pool_used, st.mem_used,
            (long)h1.used - (long)h0.used, st0.mem_used);
    CHECK(st.tcp_socks == st0.tcp_socks && st.udp_socks == st0.udp_socks);   /* e.g. sshd */
    CHECK(st.tcp_pcbs_active == st0.tcp_pcbs_active && st.tcp_pcbs_listen == st0.tcp_pcbs_listen);
    CHECK(st.pbuf_pool_used <= st0.pbuf_pool_used);
    CHECK(st.mem_used == st0.mem_used);
}

/* ---- part 1b: fake Ethernet device with a scripted peer ---------------------
 * Exercises the driver-facing API (register, link, static IP, RX queue, IRQ RX
 * ring, TX queue) plus ARP/ICMP/UDP over Ethernet. The "peer" 10.9.0.2 lives
 * inside veth_tx(): it answers ARP, ICMP echo and echoes UDP datagrams.    */
static const u8 self_mac[6] = { 0x02, 0xcc, 0, 0, 0, 1 };
static const u8 peer_mac[6] = { 0x02, 0xcc, 0, 0, 0, 2 };
static const u8 peer_ip[4] = { 10, 9, 0, 2 };
#define SELF_IP 0x0100090aU   /* 10.9.0.1 */
#define PEER_IP 0x0200090aU   /* 10.9.0.2 */
static cz_netdev_t veth;
static u32 veth_replies, veth_tx_frames;

static u16 csum16(const u8 *p, size_t n)
{
    u32 s = 0;
    for (size_t i = 0; i + 1 < n; i += 2)
        s += (u32)(p[i] << 8 | p[i + 1]);
    if (n & 1)
        s += (u32)p[n - 1] << 8;
    while (s >> 16)
        s = (s & 0xffff) + (s >> 16);
    return (u16)~s;
}

static void veth_reply(const u8 *f, size_t len)
{
    /* alternate between the thread and the IRQ-safe RX entry points */
    if (veth_replies++ & 1)
        cz_netdev_rx_irq(&veth, f, len);
    else
        cz_netdev_rx(&veth, f, len);
}

static int veth_tx(cz_netdev_t *dev, const void *frame, size_t len)
{
    const u8 *f = frame;
    static u8 out[1514];
    veth_tx_frames++;
    if (len < 14 || len > sizeof(out))
        return -CZ_EINVAL;
    u16 et = (u16)(f[12] << 8 | f[13]);
    if (et == 0x0806 && len >= 42) {                 /* ARP request for the peer */
        const u8 *a = f + 14;
        if (a[7] != 1 || memcmp(a + 24, peer_ip, 4) != 0)
            return 0;
        memcpy(out, f + 6, 6);
        memcpy(out + 6, peer_mac, 6);
        out[12] = 0x08; out[13] = 0x06;
        u8 *r = out + 14;
        memcpy(r, a, 6);
        r[6] = 0; r[7] = 2;
        memcpy(r + 8, peer_mac, 6);
        memcpy(r + 14, peer_ip, 4);
        memcpy(r + 18, a + 8, 6);
        memcpy(r + 24, a + 14, 4);
        veth_reply(out, 42);
        return 0;
    }
    if (et != 0x0800 || len < 34)
        return 0;
    const u8 *ip = f + 14;
    size_t ihl = (size_t)(ip[0] & 15) * 4, tot = (size_t)(ip[2] << 8 | ip[3]);
    if (memcmp(ip + 16, peer_ip, 4) != 0 || 14 + tot > len || ((ip[6] & 0x3f) | ip[7]))
        return 0;                                       /* not for the peer / fragment */
    memcpy(out, f, 14 + tot);
    memcpy(out, f + 6, 6);
    memcpy(out + 6, peer_mac, 6);
    u8 *oip = out + 14;
    memcpy(oip + 12, ip + 16, 4);                       /* swapping keeps the IP checksum */
    memcpy(oip + 16, ip + 12, 4);
    u8 *l4 = oip + ihl;
    size_t l4len = tot - ihl;
    if (ip[9] == 1 && l4[0] == 8) {                     /* ICMP echo -> reply */
        l4[0] = 0;
        l4[2] = l4[3] = 0;
        u16 c = csum16(l4, l4len);
        l4[2] = (u8)(c >> 8);
        l4[3] = (u8)c;
    } else if (ip[9] == 17) {                           /* UDP: echo, no checksum */
        u8 t[2];
        memcpy(t, l4, 2);
        memcpy(l4, l4 + 2, 2);
        memcpy(l4 + 2, t, 2);
        l4[6] = l4[7] = 0;
    } else {
        return 0;
    }
    veth_reply(out, 14 + tot);
    return 0;
}

static void test_veth(bool is_default)
{
    memcpy(veth.mac, self_mac, 6);
    veth.name = "veth0";
    veth.mtu = 1500;
    veth.tx = veth_tx;
    CHECK(cz_netdev_register(&veth) == 0);
    CHECK(cz_netdev_register(&veth) == -CZ_EEXIST);
    CHECK(cz_net_set_static("veth0", SELF_IP, 0x00ffffff, PEER_IP, 0) == 0);
    u32 rtt;
    CHECK(cz_ping(PEER_IP, 300, &rtt) != 0);           /* link still down */
    cz_netdev_link(&veth, true);
    cz_sleep_ms(20);
    if (is_default) {
        cz_netinfo_t ni;
        CHECK(cz_net_info(&ni) == 0 && ni.up && ni.has_ip && ni.ip == SELF_IP && ni.gw == PEER_IP);
        CHECK(memcmp(ni.mac, self_mac, 6) == 0);
    }
    int pings = 0;
    for (int i = 0; i < 5; i++)
        if (cz_ping(PEER_IP, 1000, &rtt) == 0)
            pings++;
    CHECK(pings == 5);
    CZ_LOGI(T, "veth: %d/5 pings to the fake peer, last %u us", pings, rtt);

    cz_udp_t *u = NULL;
    CHECK(cz_udp_open(0, &u) == 0);
    static u8 tx[1472], rx[1600];
    static const u16 sizes[] = { 1, 100, 512, 1400, 1472 };
    int ok = 0;
    u32 seed = 5;
    for (unsigned i = 0; u && i < CZ_ARRAY_SIZE(sizes); i++) {
        for (int k = 0; k < sizes[i]; k++)
            tx[k] = (u8)lcg(&seed);
        CHECK(cz_udp_sendto(u, PEER_IP, 7, tx, sizes[i]) == sizes[i]);
        u32 from = 0; u16 port = 0;
        ssize_t n = cz_udp_recvfrom(u, rx, sizeof(rx), &from, &port, 1000);
        if (n == sizes[i] && !memcmp(tx, rx, sizes[i]) && from == PEER_IP && port == 7)
            ok++;
    }
    CHECK(ok == (int)CZ_ARRAY_SIZE(sizes));
    /* burst: 24 datagrams back to back (12 replies via the 16-slot IRQ ring,
     * all fit the 32-entry socket queue) */
    for (int i = 0; u && i < 24; i++)
        cz_udp_sendto(u, PEER_IP, 7, &i, sizeof(i));
    int got = 0;
    while (u && cz_udp_recvfrom(u, rx, sizeof(rx), NULL, NULL, 200) == sizeof(int))
        got++;
    CHECK(got == 24);
    CZ_LOGI(T, "veth: udp echo sizes %d/%d ok, burst %d/24, tx frames %u", ok,
            (int)CZ_ARRAY_SIZE(sizes), got, veth_tx_frames);
    if (u)
        cz_udp_close(u);

    cz_netdev_link(&veth, false);
    cz_sleep_ms(20);
    int r = cz_ping(PEER_IP, 300, &rtt);
    CHECK(r == -CZ_EHOSTUNREACH || r == -CZ_ETIMEDOUT);
    cz_net_stats_t st;
    cz_net_stats(&st);
    CHECK(st.rx_dropped == 0);
}

/* ---- part 2: real link (emulator --net / hardware) ------------------------ */
static int http_get(const char *host, u16 port, const char *path, int *status, u32 *body)
{
    cz_sock_t *s;
    int r = cz_tcp_connect(host, port, 5000, &s);
    if (r < 0)
        return r;
    char req[256];
    int n = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n", path, host);
    cz_sock_write(s, req, (size_t)n);
    static char head[512];
    size_t hl = 0;
    u32 total = 0;
    char buf[1024];
    for (;;) {
        ssize_t g = cz_sock_read(s, buf, sizeof(buf), 5000);
        if (g <= 0) {
            r = g == -CZ_ECLOSED ? 0 : (g == 0 ? -CZ_ETIMEDOUT : (int)g);
            break;
        }
        size_t c = CZ_MIN((size_t)g, sizeof(head) - hl);
        memcpy(head + hl, buf, c);
        hl += c;
        total += (u32)g;
    }
    cz_sock_close(s);
    *status = net_http_status(head, hl);
    long he = net_http_header_end(head, hl);
    *body = he >= 0 ? total - (u32)he : 0;
    return r;
}

static void test_link(void)
{
    cz_netinfo_t ni;
    CZ_LOGI(T, "netdev present: waiting for DHCP");
    int r = cz_net_wait_ip(20000);
    CHECK(r == 0);
    if (r < 0)
        return;
    CHECK(cz_net_info(&ni) == 0);
    char ip[16], gw[16], dns[16];
    cz_ip_to_str(ni.ip, ip);
    cz_ip_to_str(ni.gw, gw);
    cz_ip_to_str(ni.dns, dns);
    CZ_LOGI(T, "lease: ip %s gw %s dns %s up %d", ip, gw, dns, ni.up);
    CHECK(ni.up && ni.has_ip && ni.gw != 0);

    u32 rtt = 0;
    r = cz_ping(ni.gw, 2000, &rtt);
    CHECK(r == 0);
    CZ_LOGI(T, "ping %s -> %d (%u us)", gw, r, rtt);

    u32 a = 0;
    r = cz_dns_resolve("example.com", &a, 8000);
    char as[16];
    cz_ip_to_str(a, as);
    if (r == 0)
        CZ_LOGI(T, "dns example.com -> %s", as);
    else
        CZ_LOGW(T, "dns example.com failed (%d) - no internet on the host?", r);
    r = cz_dns_resolve("no-such-host.invalid", &a, 8000);
    CZ_LOGI(T, "dns no-such-host.invalid -> %d", r);
    CHECK(r == -CZ_ENOENT || r == -CZ_ETIMEDOUT);

    int status = 0;
    u32 body = 0;
    r = http_get(gw, CZ_NETTEST_HTTP_PORT, "/", &status, &body);
    CZ_LOGI(T, "http://%s:%d/ -> %d status %d body %u", gw, CZ_NETTEST_HTTP_PORT, r, status, body);
    CHECK(r == 0 && status == 200 && body > 0);

    /* echo server on :22 for the host (127.0.0.1:2222 -> guest:22); borrow
     * the port from sshd if it is running */
    bool sshd_was_running = cz_sshd_running && cz_sshd_stop && cz_sshd_running();
    if (sshd_was_running) {
        CZ_LOGI(T, "stopping sshd for the :22 echo test");
        cz_sshd_stop();
        cz_sleep_ms(100);
    }
    cz_sock_t *l = NULL;
    r = cz_tcp_listen(22, 2, &l);
    CHECK(r == 0);
    if (r == 0) {
        CZ_LOGI(T, "echo server on :22 ready");
        cz_sock_t *c;
        r = cz_tcp_accept(l, &c, CZ_NETTEST_ECHO_WAIT_MS);
        CHECK(r == 0);
        if (r == 0) {
            u32 pip; u16 pport;
            cz_sock_peer(c, &pip, &pport);
            char ps[16];
            cz_ip_to_str(pip, ps);
            u32 echoed = 0;
            char buf[1500];
            for (;;) {
                ssize_t n = cz_sock_read(c, buf, sizeof(buf), 20000);
                if (n <= 0)
                    break;
                if (cz_sock_write(c, buf, (size_t)n) != n)
                    break;
                echoed += (u32)n;
            }
            CZ_LOGI(T, "echo session from %s:%u: %u bytes", ps, pport, echoed);
            CHECK(echoed > 0);
            cz_sock_close(c);
        }
        cz_sock_close(l);
    }
    if (sshd_was_running && cz_sshd_start)
        cz_sshd_start(22);

    r = cz_sntp_sync(NULL, 8000);
    CZ_LOGI(T, "sntp -> %d (soft check)", r);
}

/* Local DNS responder. Reuse a cancelled slot before its delayed reply. */
static void test_dns_events(void)
{
    cz_udp_t *server = NULL;
    CHECK(cz_udp_open(53, &server) == 0);
    if (!server) return;
    ip_addr_t saved = *dns_getserver(0), local;
    ip_addr_set_ip4_u32_val(local, 0x0100007f);
    dns_setserver(0, &local);
    cz_sem_t ready;
    cz_sem_init(&ready, 0);
    u32 ticket[2] = {0}, ip = 0;
    bool pending[2] = {false};
    for (int i = 0; i < 2; i++) {
        int rc = cz_dns_start(i ? "new.test" : "old.test", &ready, &ticket[i], &ip);
        CHECK(rc == -CZ_EAGAIN);
        if (rc != -CZ_EAGAIN) goto done;
        pending[i] = true;
        CHECK(cz_dns_finish(ticket[i], &ip) == -CZ_EAGAIN);
        if (!i) {
            CHECK(cz_dns_finish(ticket[i], NULL) == 0);
            pending[i] = false;
        }
    }
    for (int i = 0; i < 2; i++) {
        u8 packet[512];
        u32 peer;
        u16 port;
        int n = cz_udp_recvfrom(server, packet, 480, &peer, &port, 1000);
        CHECK(n > 12);
        if (n <= 12) goto done;
        packet[2] = 0x81;
        packet[3] = 0x80;
        packet[7] = 1;
        u8 a[] = {0xc0,12, 0,1, 0,1, 0,0,0,1, 0,4, 127,0,0,(u8)(i+1)};
        memcpy(packet+n, a, sizeof(a));
        n += sizeof(a);
        CHECK(cz_udp_sendto(server, peer, port, packet, n) == n);
        if (!i) CHECK(cz_sem_wait(&ready, 20) == -CZ_ETIMEDOUT);
    }
    CHECK(cz_sem_wait(&ready, 1000) == 0);
    CHECK(cz_dns_finish(ticket[1], &ip) == 0 && ip == 0x0200007f);
done:
    for (int i = 0; i < 2; i++) if (pending[i]) cz_dns_finish(ticket[i], NULL);
    dns_setserver(0, &saved);
    cz_udp_close(server);
}

static void nettest_thread(void *arg)
{
    cz_sleep_ms(200);
    bool have_real = net_if_first() != NULL;   /* e.g. pv0 with czrun --net */
    CZ_LOGI(T, "starting");
    test_loopback();
    if (!have_real) test_dns_events();
    CZ_LOGI(T, "loopback part: %d failures", fails);
    test_veth(!have_real);
    CZ_LOGI(T, "veth part: %d failures", fails);
    if (have_real)
        test_link();
    cz_net_stats_t st;
    cz_net_stats(&st);
    CZ_LOGI(T, "frames rx %llu tx %llu dropped rx %llu tx %llu", (unsigned long long)st.rx_frames,
            (unsigned long long)st.tx_frames, (unsigned long long)st.rx_dropped,
            (unsigned long long)st.tx_dropped);
    if (fails)
        CZ_LOGE(T, "NETTEST FAILED (%d failures)", fails);
    else
        CZ_LOGI(T, "NETTEST PASSED");
}

static int nettest_init(void)
{
    cz_thread_create("nettest", nettest_thread, NULL, 32 * 1024, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(nettest_init, CZ_INIT_APP);
#endif
