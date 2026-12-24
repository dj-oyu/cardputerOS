/* Network shell commands: ifconfig, ping, nslookup, ntp, netstat, http,
 * tcpecho (test server). */
#include "net_priv.h"
#include <cz/tty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/dns.h"
#include "lwip/stats.h"
#include "lwip/memp.h"
#include "lwip/netif.h"

static void print_if(cz_tty_t *tty, struct netif *n, net_if_t *ni)
{
    char ip[16], mask[16], gw[16];
    cz_ip_to_str(ip4_addr_get_u32(netif_ip4_addr(n)), ip);
    cz_ip_to_str(ip4_addr_get_u32(netif_ip4_netmask(n)), mask);
    cz_ip_to_str(ip4_addr_get_u32(netif_ip4_gw(n)), gw);
    const char *name = ni ? ni->dev->name : "lo";
    cz_tty_printf(tty, "%-6s %s%s%s mtu %u\n", name, netif_is_up(n) ? "UP" : "DOWN",
                  netif_is_link_up(n) ? ",LINK" : ",NO-LINK", netif_default == n ? ",DEFAULT" : "",
                  n->mtu);
    if (n->hwaddr_len == 6)
        cz_tty_printf(tty, "       ether %02x:%02x:%02x:%02x:%02x:%02x\n", n->hwaddr[0], n->hwaddr[1],
                      n->hwaddr[2], n->hwaddr[3], n->hwaddr[4], n->hwaddr[5]);
    cz_tty_printf(tty, "       inet %s netmask %s gateway %s%s\n", ip, mask, gw,
                  (ni && ni->dhcp_on) ? " (dhcp)" : "");
    if (ni)
        cz_tty_printf(tty, "       rx %llu frames (%llu dropped)  tx %llu frames (%llu dropped)\n",
                      (unsigned long long)ni->rx_frames, (unsigned long long)ni->rx_dropped,
                      (unsigned long long)ni->tx_frames, (unsigned long long)ni->tx_dropped);
}

static int cmd_ifconfig(cz_tty_t *tty, int argc, char **argv)
{
    net_ensure();
    struct netif *n;
    NETIF_FOREACH(n) {
        net_if_t *ni = NULL;
        for (net_if_t *x = net_if_first(); x; x = x->next)
            if (&x->nif == n)
                ni = x;
        print_if(tty, n, ni);
    }
    for (int i = 0; i < DNS_MAX_SERVERS; i++) {
        const ip_addr_t *d = dns_getserver((u8_t)i);
        if (d && !ip_addr_isany(d)) {
            char s[16];
            cz_ip_to_str(ip4_addr_get_u32(ip_2_ip4(d)), s);
            cz_tty_printf(tty, "dns%d   %s\n", i, s);
        }
    }
    return 0;
}
CZ_SHELL_CMD(ifconfig, "ifconfig - show network interfaces", cmd_ifconfig);

static int cmd_ping(cz_tty_t *tty, int argc, char **argv)
{
    int count = 4;
    const char *host = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc)
            count = atoi(argv[++i]);
        else
            host = argv[i];
    }
    if (!host || count <= 0) {
        cz_tty_puts(tty, "usage: ping [-c count] host\n");
        return 1;
    }
    u32 ip;
    int r = cz_dns_resolve(host, &ip, 5000);
    if (r < 0) {
        cz_tty_printf(tty, "ping: cannot resolve %s (%d)\n", host, r);
        return 1;
    }
    char s[16];
    cz_ip_to_str(ip, s);
    cz_tty_printf(tty, "PING %s (%s)\n", host, s);
    int ok = 0;
    u32 min = ~0u, max = 0;
    u64 sum = 0;
    for (int i = 0; i < count; i++) {
        u64 t0 = cz_time_ms();
        u32 rtt = 0;
        r = cz_ping(ip, 2000, &rtt);
        if (r == 0) {
            ok++;
            sum += rtt;
            min = CZ_MIN(min, rtt);
            max = CZ_MAX(max, rtt);
            cz_tty_printf(tty, "reply from %s: seq=%d time=%u.%03u ms\n", s, i + 1, rtt / 1000,
                          rtt % 1000);
        } else {
            cz_tty_printf(tty, "seq=%d: %s\n", i + 1, r == -CZ_ETIMEDOUT ? "timeout" : "error");
        }
        u64 el = cz_time_ms() - t0;
        if (i + 1 < count && el < 1000)
            cz_sleep_ms((u32)(1000 - el));
    }
    cz_tty_printf(tty, "%d sent, %d received", count, ok);
    if (ok)
        cz_tty_printf(tty, ", rtt min/avg/max %u/%u/%u us", min, (u32)(sum / (u64)ok), max);
    cz_tty_puts(tty, "\n");
    return ok ? 0 : 1;
}
CZ_SHELL_CMD(ping, "ping [-c n] host - ICMP echo", cmd_ping);

static int cmd_nslookup(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 2) {
        cz_tty_puts(tty, "usage: nslookup name\n");
        return 1;
    }
    u32 ip;
    u64 t0 = cz_time_ms();
    int r = cz_dns_resolve(argv[1], &ip, 10000);
    if (r < 0) {
        cz_tty_printf(tty, "%s: %s (%d)\n", argv[1],
                      r == -CZ_ENOENT ? "not found" : r == -CZ_ETIMEDOUT ? "timeout" :
                      r == -CZ_EHOSTUNREACH ? "no DNS server" : "error", r);
        return 1;
    }
    char s[16];
    cz_ip_to_str(ip, s);
    cz_tty_printf(tty, "%s -> %s (%llu ms)\n", argv[1], s, (unsigned long long)(cz_time_ms() - t0));
    return 0;
}
CZ_SHELL_CMD(nslookup, "nslookup name - resolve a host name", cmd_nslookup);

static int cmd_ntp(cz_tty_t *tty, int argc, char **argv)
{
    const char *server = argc > 1 ? argv[1] : NULL;
    int r = cz_sntp_sync(server, 15000);
    if (r < 0) {
        cz_tty_printf(tty, "ntp: failed (%d)\n", r);
        return 1;
    }
    cz_tty_printf(tty, "ntp: clock set, unix time %lld\n", (long long)cz_wallclock());
    return 0;
}
CZ_SHELL_CMD(ntp, "ntp [server] - set the clock via SNTP", cmd_ntp);

#if LWIP_STATS
static const char *const memp_names[] = {
#define LWIP_MEMPOOL(name, num, size, desc) desc,
#include "lwip/priv/memp_std.h"
};
#endif

static int cmd_netstat(cz_tty_t *tty, int argc, char **argv)
{
    net_ensure();
    net_sock_dump(tty);
    cz_net_stats_t st;
    cz_net_stats(&st);
    cz_tty_printf(tty, "sockets: tcp %d udp %d | pcbs active %d listen %d time-wait %d\n",
                  st.tcp_socks, st.udp_socks, st.tcp_pcbs_active, st.tcp_pcbs_listen,
                  st.tcp_pcbs_timewait);
    cz_tty_printf(tty, "pbuf pool %u/%u used, lwIP heap %u bytes, net thread wakeups %llu\n",
                  st.pbuf_pool_used, st.pbuf_pool_avail, st.mem_used,
                  (unsigned long long)st.net_wakeups);
    if (argc > 1 && !strcmp(argv[1], "-s")) {
#if LWIP_STATS
        const struct stats_proto *pr[] = { &lwip_stats.link, &lwip_stats.etharp, &lwip_stats.ip,
                                           &lwip_stats.icmp, &lwip_stats.udp, &lwip_stats.tcp };
        const char *nm[] = { "link", "etharp", "ip", "icmp", "udp", "tcp" };
        for (int i = 0; i < 6; i++)
            cz_tty_printf(tty, "%-6s xmit %u recv %u fw %u drop %u chkerr %u lenerr %u memerr %u "
                          "rterr %u proterr %u err %u\n", nm[i],
                          (unsigned)pr[i]->xmit, (unsigned)pr[i]->recv, (unsigned)pr[i]->fw,
                          (unsigned)pr[i]->drop, (unsigned)pr[i]->chkerr, (unsigned)pr[i]->lenerr,
                          (unsigned)pr[i]->memerr, (unsigned)pr[i]->rterr, (unsigned)pr[i]->proterr,
                          (unsigned)pr[i]->err);
        for (int i = 0; i < MEMP_MAX; i++) {
            const struct stats_mem *m = lwip_stats.memp[i];
            if (m)
                cz_tty_printf(tty, "memp %-16s used %u/%u max %u err %u\n", memp_names[i],
                              (unsigned)m->used, (unsigned)m->avail, (unsigned)m->max, (unsigned)m->err);
        }
#endif
    }
    return 0;
}
CZ_SHELL_CMD(netstat, "netstat [-s] - sockets and network statistics", cmd_netstat);

static int cmd_http(cz_tty_t *tty, int argc, char **argv)
{
    bool print = false;
    const char *url = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p"))
            print = true;
        else
            url = argv[i];
    }
    net_url_t u;
    int r = url ? net_parse_url(url, &u) : -CZ_EINVAL;
    if (r < 0) {
        cz_tty_puts(tty, r == -CZ_ENOSYS ? "http: https is not supported\n"
                                         : "usage: http [-p] http://host[:port]/path\n");
        return 1;
    }
    u64 t0 = cz_time_ms();
    cz_sock_t *s;
    r = cz_tcp_connect(u.host, u.port, 10000, &s);
    if (r < 0) {
        cz_tty_printf(tty, "http: connect %s:%u failed (%d)\n", u.host, u.port, r);
        return 1;
    }
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: CardputerOS\r\nAccept: */*\r\n"
                     "Connection: close\r\n\r\n", u.path, u.host);
    if (cz_sock_write(s, req, (size_t)n) != n) {
        cz_tty_puts(tty, "http: send failed\n");
        cz_sock_close(s);
        return 1;
    }
    char head[1024];              /* per call: several shells may run http at once */
    size_t hlen = 0;
    long hdr_end = -1;
    u64 total = 0;
    char *buf = cz_malloc(4096);
    if (!buf) {
        cz_sock_close(s);
        return 1;
    }
    int err = 0;
    for (;;) {
        ssize_t got = cz_sock_read(s, buf, 4096, 15000);
        if (got == -CZ_ECLOSED)
            break;
        if (got <= 0) {
            err = got == 0 ? -CZ_ETIMEDOUT : (int)got;
            break;
        }
        total += (u64)got;
        if (hdr_end < 0) {
            size_t c = CZ_MIN((size_t)got, sizeof(head) - hlen);
            memcpy(head + hlen, buf, c);
            hlen += c;
            hdr_end = net_http_header_end(head, hlen);
            if (hdr_end >= 0 && print && (size_t)hdr_end < hlen)
                tty->write(tty, head + hdr_end, hlen - (size_t)hdr_end);
            if (hdr_end < 0 && hlen == sizeof(head))
                hdr_end = (long)hlen;     /* giant header: give up parsing */
        } else if (print) {
            tty->write(tty, buf, (size_t)got);
        }
    }
    cz_free(buf);
    cz_sock_close(s);
    u64 ms = cz_time_ms() - t0;
    int status = net_http_status(head, hlen);
    size_t line = strcspn(head, "\r\n");
    if (line > hlen)
        line = hlen;
    if (print)
        cz_tty_puts(tty, "\n");
    if (status < 0) {
        cz_tty_printf(tty, "http: no valid response (%llu bytes)%s\n", (unsigned long long)total,
                      err ? " - connection error" : "");
        return 1;
    }
    u64 body = hdr_end >= 0 && total >= (u64)hdr_end ? total - (u64)hdr_end : 0;
    cz_tty_printf(tty, "%.*s\n", (int)line, head);
    cz_tty_printf(tty, "status %d, body %llu bytes, %llu ms (%llu KB/s)%s\n", status,
                  (unsigned long long)body, (unsigned long long)ms,
                  (unsigned long long)(ms ? total * 1000 / 1024 / ms : 0), err ? ", truncated" : "");
    return status >= 200 && status < 400 && !err ? 0 : 1;
}
CZ_SHELL_CMD(http, "http [-p] url - HTTP/1.0 GET, prints status and size (-p body)", cmd_http);

/* ---- tcpecho: tiny test server (e.g. port 22 via the emulator's 2222
 * forward, or throughput from a PC).  Modes: echo (default), discard (reads
 * and drops: the device receives only), source (sends a pattern until the
 * peer closes: the device sends only).  Runs until "tcpecho stop". ------- */
enum { ECHO_ECHO, ECHO_DISCARD, ECHO_SOURCE };
static cz_sock_t *echo_listener;
static int echo_mode;

static void echo_conn(void *arg)
{
    cz_sock_t *c = arg;
    char buf[2048];
    if (echo_mode == ECHO_SOURCE) {
        for (size_t i = 0; i < sizeof(buf); i++)
            buf[i] = (char)('A' + i % 26);
        while (cz_sock_write(c, buf, sizeof(buf)) == (ssize_t)sizeof(buf))
            ;
        cz_sock_close(c);
        return;
    }
    for (;;) {
        ssize_t n = cz_sock_read(c, buf, sizeof(buf), -1);
        if (n <= 0)
            break;
        if (echo_mode == ECHO_ECHO && cz_sock_write(c, buf, (size_t)n) != n)
            break;
    }
    cz_sock_close(c);
}

static void echo_server(void *arg)
{
    cz_sock_t *l = arg;
    for (;;) {
        cz_sock_t *c;
        int r = cz_tcp_accept(l, &c, -1);
        if (r == -CZ_ECLOSED)
            break;
        if (r < 0)
            continue;
        if (!cz_thread_create("tcpecho-c", echo_conn, c, 16 * 1024, CZ_PRIO_NORMAL))
            cz_sock_close(c);
    }
}

static int cmd_tcpecho(cz_tty_t *tty, int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "stop")) {
        if (echo_listener)
            cz_sock_close(echo_listener);
        echo_listener = NULL;
        return 0;
    }
    if (echo_listener) {
        cz_tty_puts(tty, "tcpecho: already running\n");
        return 1;
    }
    int port = argc > 1 ? atoi(argv[1]) : 7;
    const char *mode = argc > 2 ? argv[2] : "echo";
    if (!strcmp(mode, "echo"))
        echo_mode = ECHO_ECHO;
    else if (!strcmp(mode, "discard"))
        echo_mode = ECHO_DISCARD;
    else if (!strcmp(mode, "source"))
        echo_mode = ECHO_SOURCE;
    else {
        cz_tty_puts(tty, "usage: tcpecho [port [echo|discard|source]] | tcpecho stop\n");
        return 1;
    }
    int r = cz_tcp_listen((u16)port, 4, &echo_listener);
    if (r < 0) {
        cz_tty_printf(tty, "tcpecho: listen on %d failed (%d)\n", port, r);
        echo_listener = NULL;
        return 1;
    }
    cz_thread_create("tcpecho", echo_server, echo_listener, 16 * 1024, CZ_PRIO_NORMAL);
    cz_tty_printf(tty, "tcpecho: listening on port %d (%s)\n", port, mode);
    return 0;
}
CZ_SHELL_CMD(tcpecho, "tcpecho [port [echo|discard|source]] | stop - TCP test server (echo, receive, send)",
             cmd_tcpecho);

#if defined(CZ_OXIDE_SHELL) && defined(CZ_OXIDE_METRICS)
#include "lwip/tcp.h"

/* Diagnostic image only. Record the connection and oldest unacknowledged
 * sequence without printing or changing timers in the network thread. */
typedef struct {
    u64 us;
    u32 ack, pending;
    u16 local, remote;
    bool fast;
} retry_t;
static retry_t retries[64];
static u32 retry_count;

static void note_retry(const struct tcp_pcb *pcb, bool fast)
{
    retries[retry_count++ % 64] = (retry_t){
        cz_time_us(), pcb->lastack, pcb->snd_nxt - pcb->lastack,
        pcb->local_port, pcb->remote_port, fast
    };
}

extern void __real_tcp_rexmit_rto_commit(struct tcp_pcb *);
extern void __real_tcp_rexmit_fast(struct tcp_pcb *);
void __wrap_tcp_rexmit_rto_commit(struct tcp_pcb *pcb)
{
    note_retry(pcb, false);
    __real_tcp_rexmit_rto_commit(pcb);
}
void __wrap_tcp_rexmit_fast(struct tcp_pcb *pcb)
{
    note_retry(pcb, true);
    __real_tcp_rexmit_fast(pcb);
}

static int cmd_tcpretry(cz_tty_t *tty, int argc, char **argv)
{
    retry_t snapshot[64];
    u64 ready[4];
    u32 count = retry_count;
    memcpy(snapshot, retries, sizeof(snapshot));
    cz_sched_ready_max(ready);
    cz_tty_printf(tty, "retry %u now_us %lu ready_us %lu %lu %lu %lu\n",
                  count, cz_time_us(), ready[0], ready[1], ready[2], ready[3]);
    for (u32 i = count > 64 ? count - 64 : 0; i < count; i++) {
        retry_t v = snapshot[i % 64];
        cz_tty_printf(tty, "%u %s %lu %u %u %u %u\n", i, v.fast ? "fast" : "rto",
                      v.us, v.local, v.remote, v.ack, v.pending);
    }
    return 0;
}
CZ_SHELL_CMD(tcpretry, "tcpretry - recent TCP retransmissions", cmd_tcpretry);
#endif
