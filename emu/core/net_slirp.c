/* PV net rings <-> libslirp user-mode NAT.
 *
 * Guest network 10.0.2.0/24: guest 10.0.2.15 (DHCP), gateway/host 10.0.2.2,
 * DNS 10.0.2.3.  Host forwards: 127.0.0.1:2222 -> guest:22 (sshd) plus
 * configurable extras.
 *
 * IPv6 (libslirp answers router solicitations): prefix fd43:5a::/64, router and
 * host ::2, DNS ::3.  The prefix is a unique local one, so the guest prefers
 * IPv4 for the internet.  For tests, from the environment of the helper:
 *   CZEMU_NET6=off|PREFIX::     no IPv6, or another /64 (2001:db8:43:5a::)
 *   CZEMU_NET4=off              an IPv6-only network
 *   CZEMU_DNS=NAME=ADDR,...     answered here instead of by the host's DNS
 *                               (NAME alone: exists, without addresses)
 *   CZEMU_BLACKHOLE=ADDR,...    frames of the guest to these are dropped
 *
 * Frames only pass while czpv_net.link_up is set (the
 * WiFi simulator raises it on association, or the config forces it). */
#define _DARWIN_C_SOURCE 1
#include "internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef CZEMU_HAVE_SLIRP
#include <libslirp.h>
#endif

#define GUEST_IP "10.0.2.15"
#define MAX_FWD 32
#define PREFIX6 "fd43:5a::"

struct ntimer {
    struct ntimer *next;
    int id;
    void *cb_opaque;
    void (*cb)(void *);
    int64_t expire_ms;   /* -1 = disarmed */
};

struct czemu_net {
    czemu_t *e;
    volatile struct czpv_net *n;
    volatile uint8_t *rx, *tx;
#ifdef CZEMU_HAVE_SLIRP
    Slirp *slirp;
#endif
    struct pollfd *pfd;
    int npfd, cap;
    struct ntimer *timers;
    char fwd_text[4096];
    int ssh_port;
    uint32_t last_link;
    uint64_t frames_in, frames_out;
    const char *dns, *blackhole;         /* environment, see above */
};

const char *czemu_net_forwards(czemu_net_t *n) { return n->fwd_text; }
int czemu_net_ssh_port(czemu_net_t *n) { return n->ssh_port; }

/* ------------------------------------------------------------------------ */
/* frame trace                                                               */

static const char *dhcp_type(const uint8_t *opt, size_t len)
{
    static const char *names[] = {"?", "DISCOVER", "OFFER", "REQUEST", "DECLINE", "ACK", "NAK",
                                  "RELEASE", "INFORM"};
    for (size_t i = 0; i + 1 < len;) {
        uint8_t code = opt[i];
        if (code == 0) {
            i++;
            continue;
        }
        if (code == 255)
            break;
        uint8_t l = opt[i + 1];
        if (code == 53 && l >= 1 && i + 2 < len)
            return opt[i + 2] <= 8 ? names[opt[i + 2]] : "?";
        i += 2u + l;
    }
    return "BOOTP";
}

static void trace_ip6(char *buf, size_t cap, const uint8_t *p, size_t pl)
{
    char s[INET6_ADDRSTRLEN], d[INET6_ADDRSTRLEN], t[INET6_ADDRSTRLEN] = "";
    inet_ntop(AF_INET6, p + 8, s, sizeof(s));
    inet_ntop(AF_INET6, p + 24, d, sizeof(d));
    const uint8_t *l4 = p + 40;
    size_t l4len = pl - 40;
    if (p[6] == 58 && l4len >= 4) {
        const char *k = l4[0] == 128 ? "echo-request" : l4[0] == 129 ? "echo-reply" : l4[0] == 133 ? "RS" :
                        l4[0] == 134 ? "RA" : l4[0] == 135 ? "NS" : l4[0] == 136 ? "NA" : l4[0] == 2 ? "too-big" :
                        l4[0] == 1 ? "unreachable" : "type";
        if ((l4[0] == 135 || l4[0] == 136) && l4len >= 24)
            inet_ntop(AF_INET6, l4 + 8, t, sizeof(t));
        snprintf(buf, cap, "ICMP6 %s %s%s%s -> %s", k, t, *t ? " " : "", s, d);
    } else if ((p[6] == 6 && l4len >= 20) || (p[6] == 17 && l4len >= 8)) {
        int sp = l4[0] << 8 | l4[1], dp = l4[2] << 8 | l4[3];
        if (p[6] == 6)
            snprintf(buf, cap, "TCP6 [%s]:%d -> [%s]:%d [%s%s%s%s%s] len %zu", s, sp, d, dp, l4[13] & 2 ? "S" : "",
                     l4[13] & 16 ? "." : "", l4[13] & 8 ? "P" : "", l4[13] & 1 ? "F" : "", l4[13] & 4 ? "R" : "",
                     l4len - (size_t)((l4[12] >> 4) * 4));
        else
            snprintf(buf, cap, "%s [%s]:%d -> [%s]:%d len %zu",
                     sp == 53 || dp == 53 ? "DNS6" : sp == 547 || dp == 547 ? "DHCP6" : "UDP6", s, sp, d, dp,
                     l4len - 8);
    } else {
        snprintf(buf, cap, "IPv6 next %d %s -> %s", p[6], s, d);       /* 0 = hop-by-hop: MLD */
    }
}

static void trace_frame(czemu_net_t *n, const char *dir, const uint8_t *f, size_t len)
{
    char buf[256];
    if (len < 14) {
        czemu_logf(n->e, "net %s runt frame (%zu bytes)", dir, len);
        return;
    }
    uint16_t et = (uint16_t)(f[12] << 8 | f[13]);
    const uint8_t *p = f + 14;
    size_t pl = len - 14;
    if (et == 0x0806 && pl >= 28) {
        char a[INET_ADDRSTRLEN], b[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, p + 24, a, sizeof(a));
        inet_ntop(AF_INET, p + 14, b, sizeof(b));
        if (p[7] == 1)
            snprintf(buf, sizeof(buf), "ARP who-has %s tell %s", a, b);
        else
            snprintf(buf, sizeof(buf), "ARP %s is-at %02x:%02x:%02x:%02x:%02x:%02x", b, p[8], p[9],
                     p[10], p[11], p[12], p[13]);
    } else if (et == 0x0800 && pl >= 20) {
        size_t ihl = (size_t)(p[0] & 15) * 4;
        size_t tot = (size_t)(p[2] << 8 | p[3]);
        if (tot >= ihl && tot < pl)
            pl = tot;                                  /* drop Ethernet padding */
        char s[INET_ADDRSTRLEN], d[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, p + 12, s, sizeof(s));
        inet_ntop(AF_INET, p + 16, d, sizeof(d));
        const uint8_t *l4 = p + ihl;
        size_t l4len = pl > ihl ? pl - ihl : 0;
        if (p[9] == 17 && l4len >= 8) {
            int sp = l4[0] << 8 | l4[1], dp = l4[2] << 8 | l4[3];
            if ((sp == 67 || sp == 68) && l4len >= 8 + 240)
                snprintf(buf, sizeof(buf), "DHCP %s %s -> %s", dhcp_type(l4 + 8 + 240, l4len - 248), s, d);
            else if (sp == 53 || dp == 53)
                snprintf(buf, sizeof(buf), "DNS %s:%d -> %s:%d", s, sp, d, dp);
            else
                snprintf(buf, sizeof(buf), "UDP %s:%d -> %s:%d len %zu", s, sp, d, dp, l4len - 8);
        } else if (p[9] == 6 && l4len >= 20) {
            int sp = l4[0] << 8 | l4[1], dp = l4[2] << 8 | l4[3];
            uint8_t fl = l4[13];
            snprintf(buf, sizeof(buf), "TCP %s:%d -> %s:%d [%s%s%s%s%s] len %zu", s, sp, d, dp,
                     fl & 2 ? "S" : "", fl & 16 ? "." : "", fl & 8 ? "P" : "", fl & 1 ? "F" : "",
                     fl & 4 ? "R" : "", l4len - (size_t)((l4[12] >> 4) * 4));
        } else if (p[9] == 1 && l4len >= 4) {
            snprintf(buf, sizeof(buf), "ICMP %s %s -> %s",
                     l4[0] == 8 ? "echo-request" : l4[0] == 0 ? "echo-reply" : "type", s, d);
        } else {
            snprintf(buf, sizeof(buf), "IPv4 proto %d %s -> %s", p[9], s, d);
        }
    } else if (et == 0x86dd && pl >= 40) {
        size_t tot = 40 + (size_t)(p[4] << 8 | p[5]);
        trace_ip6(buf, sizeof(buf), p, tot < pl ? tot : pl);
    } else {
        snprintf(buf, sizeof(buf), "ethertype 0x%04x (%zu bytes)", et, len);
    }
    czemu_logf(n->e, "net %s %s", dir, buf);
}

/* ------------------------------------------------------------------------ */
/* rings                                                                     */

static void ring_geom(volatile struct czpv_net_ring *r, uint32_t *slots, uint32_t *ssize)
{
    uint32_t s = RD32(&r->slots), z = RD32(&r->slot_size);
    if (!s || !z || (uint64_t)s * z > 0x20000u || z < 64) {
        s = CZPV_NET_SLOTS;
        z = CZPV_NET_SLOT_SIZE;
    }
    *slots = s;
    *ssize = z;
}

/* host -> guest */
static int rx_put(czemu_net_t *n, const uint8_t *frame, size_t len)
{
    if (!RD32(&n->n->link_up))
        return 0;
    uint32_t slots, ssize;
    ring_geom(&n->n->rx, &slots, &ssize);
    if (len + 4 > ssize) {
        __atomic_fetch_add((volatile uint32_t *)&n->n->rx_dropped, 1, __ATOMIC_RELAXED);
        return -1;
    }
    uint32_t head = RD32(&n->n->rx.head), tail = RD32(&n->n->rx.tail);
    if (head - tail >= slots) {
        __atomic_fetch_add((volatile uint32_t *)&n->n->rx_dropped, 1, __ATOMIC_RELAXED);
        return -1;
    }
    volatile uint8_t *slot = n->rx + (size_t)(head % slots) * ssize;
    uint32_t l = (uint32_t)len;
    memcpy((void *)slot, &l, 4);
    memcpy((void *)(slot + 4), frame, len);
    CZEMU_BARRIER();
    WR32(&n->n->rx.head, head + 1);
    n->frames_out++;
    if (n->e->cfg.trace_net)
        trace_frame(n, "h->g", frame, len);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* test hooks: names and unreachable addresses                               */

/* Is addr (family, bytes) in the comma-separated list? */
static int listed(const char *list, int af, const uint8_t *addr)
{
    char item[64];
    while (list && *list) {
        size_t l = strcspn(list, ",");
        uint8_t a[16];
        if (l < sizeof(item)) {
            memcpy(item, list, l);
            item[l] = 0;
            if (inet_pton(af, item, a) == 1 && !memcmp(a, addr, af == AF_INET ? 4 : 16))
                return 1;
        }
        list += l + (list[l] == ',');
    }
    return 0;
}

static uint32_t sum16(const uint8_t *p, size_t n, uint32_t s)
{
    for (size_t i = 0; i < n; i++)
        s += i & 1 ? p[i] : (uint32_t)p[i] << 8;
    return s;
}

static uint16_t fold(uint32_t s)
{
    while (s >> 16)
        s = (s & 0xffff) + (s >> 16);
    return (uint16_t)~s;
}

/* Answer a DNS query for a name of CZEMU_DNS.  Returns 1 when done. */
static int dns_answer(czemu_net_t *n, const uint8_t *f, size_t len)
{
    int v6 = f[12] == 0x86;
    const uint8_t *ip = f + 14;
    size_t ihl = v6 ? 40 : (size_t)(ip[0] & 15) * 4, off = 14 + ihl;
    if (len < off + 8 + 12 + 5 || ip[v6 ? 6 : 9] != 17 || f[off + 2] || f[off + 3] != 53)
        return 0;
    const uint8_t *q = f + off + 8;
    size_t ql = (size_t)(f[off + 4] << 8 | f[off + 5]);
    if (ql < 8 + 12 + 5 || off + ql > len || q[4] || q[5] != 1)
        return 0;
    ql -= 8;
    char name[256];
    size_t i = 12, o = 0;
    while (i < ql && q[i]) {
        size_t l = q[i++];
        if (l > 63 || i + l >= ql || o + l + 2 > sizeof(name))
            return 0;
        if (o)
            name[o++] = '.';
        memcpy(name + o, q + i, l);
        o += l;
        i += l;
    }
    name[o] = 0;
    if (i + 5 > ql)
        return 0;
    size_t qend = i + 5;
    int type = q[i + 1] << 8 | q[i + 2];

    uint8_t r[1024];
    if (off + 8 + qend + 28 > sizeof(r))
        return 0;
    memcpy(r, f, off + 8 + qend);
    uint8_t *a = r + off + 8 + qend;
    int known = 0, count = 0;
    for (const char *t = n->dns; t && *t;) {
        char item[256];
        size_t l = strcspn(t, ",");
        if (l < sizeof(item)) {
            memcpy(item, t, l);
            item[l] = 0;
            char *eq = strchr(item, '=');
            if (eq)
                *eq++ = 0;
            uint8_t b[16];
            if (!strcasecmp(item, name)) {
                known = 1;
                int af = type == 1 ? AF_INET : type == 28 ? AF_INET6 : 0;
                size_t al = type == 1 ? 4 : 16;
                if (eq && af && !count && inet_pton(af, eq, b) == 1) {
                    const uint8_t h[12] = {0xc0, 12, 0, (uint8_t)type, 0, 1, 0, 0, 0, 5, 0, (uint8_t)al};
                    memcpy(a, h, 12);
                    memcpy(a + 12, b, al);
                    a += 12 + al;
                    count++;
                }
            }
        }
        t += l + (t[l] == ',');
    }
    if (!known)
        return 0;
    uint8_t *d = r + off + 8;
    d[2] = 0x81;                                 /* response, recursion */
    d[3] = 0x80;
    d[7] = (uint8_t)count;
    d[9] = d[11] = 0;
    memcpy(r, f + 6, 6);
    memcpy(r + 6, f, 6);
    size_t al = v6 ? 16 : 4, sa = 14 + (v6 ? 8u : 12u), rl = (size_t)(a - r), ul = rl - off;
    memcpy(r + sa, f + sa + al, al);
    memcpy(r + sa + al, f + sa, al);
    memcpy(r + off, f + off + 2, 2);
    memcpy(r + off + 2, f + off, 2);
    r[off + 4] = (uint8_t)(ul >> 8);
    r[off + 5] = (uint8_t)ul;
    r[off + 6] = r[off + 7] = 0;
    if (v6) {
        r[18] = (uint8_t)(ul >> 8);
        r[19] = (uint8_t)ul;
        uint16_t c = fold(sum16(r + off, ul, sum16(r + sa, 32, (uint32_t)ul + 17)));
        c = c ? c : 0xffff;
        r[off + 6] = (uint8_t)(c >> 8);
        r[off + 7] = (uint8_t)c;
    } else {
        r[16] = (uint8_t)((rl - 14) >> 8);
        r[17] = (uint8_t)(rl - 14);
        r[24] = r[25] = 0;
        uint16_t c = fold(sum16(r + 14, ihl, 0));
        r[24] = (uint8_t)(c >> 8);
        r[25] = (uint8_t)c;
    }
    rx_put(n, r, rl);
    return 1;
}

/* Returns 1 when the frame does not go to libslirp. */
static int test_hook(czemu_net_t *n, const uint8_t *f, size_t len)
{
    int v6 = f[12] == 0x86 && f[13] == 0xdd, v4 = f[12] == 8 && f[13] == 0;
    if ((!v4 && !v6) || len < 14u + (v6 ? 40u : 20u))
        return 0;
    if (listed(n->blackhole, v6 ? AF_INET6 : AF_INET, f + (v6 ? 38 : 30)))
        return 1;
    return n->dns && dns_answer(n, f, len);
}

static void tx_drain(czemu_net_t *n)
{
    uint32_t slots, ssize;
    ring_geom(&n->n->tx, &slots, &ssize);
    uint32_t head = RD32(&n->n->tx.head), tail = RD32(&n->n->tx.tail);
    if (head - tail > slots) {       /* guest restarted: resync */
        WR32(&n->n->tx.tail, head);
        return;
    }
    int link = (int)RD32(&n->n->link_up);
    while (tail != head) {
        CZEMU_BARRIER();
        volatile uint8_t *slot = n->tx + (size_t)(tail % slots) * ssize;
        uint32_t len;
        memcpy(&len, (const void *)slot, 4);
        if (len >= 14 && len + 4 <= ssize && link) {
            uint8_t frame[CZPV_NET_SLOT_SIZE];
            memcpy(frame, (const void *)(slot + 4), len);
            n->frames_in++;
            if (n->e->cfg.trace_net)
                trace_frame(n, "g->h", frame, len);
#ifdef CZEMU_HAVE_SLIRP
            if (n->slirp && !test_hook(n, frame, len))
                slirp_input(n->slirp, frame, (int)len);
#endif
        } else {
            __atomic_fetch_add((volatile uint32_t *)&n->n->tx_dropped, 1, __ATOMIC_RELAXED);
        }
        tail++;
        CZEMU_BARRIER();
        WR32(&n->n->tx.tail, tail);
        head = RD32(&n->n->tx.head);
    }
}

void czemu_net_reset(czemu_net_t *n)
{
    volatile struct czpv_net *p = n->n;
    WR32(&p->rx.head, 0);
    WR32(&p->rx.tail, 0);
    WR32(&p->tx.head, 0);
    WR32(&p->tx.tail, 0);
    WR32(&p->rx.slots, CZPV_NET_SLOTS);
    WR32(&p->rx.slot_size, CZPV_NET_SLOT_SIZE);
    WR32(&p->tx.slots, CZPV_NET_SLOTS);
    WR32(&p->tx.slot_size, CZPV_NET_SLOT_SIZE);
    static const uint8_t mac[6] = {0x02, 0x43, 0x5a, 0x00, 0x00, 0x01};   /* "CZ", locally administered */
    for (int i = 0; i < 6; i++)
        p->mac[i] = mac[i];
    n->last_link = RD32(&p->link_up);
}

#ifdef CZEMU_HAVE_SLIRP
/* ------------------------------------------------------------------------ */
/* libslirp callbacks                                                        */

#if SLIRP_CONFIG_VERSION_MAX < 6
typedef ssize_t slirp_ssize_t;
#endif
static slirp_ssize_t cb_send_packet(const void *buf, size_t len, void *opaque)
{
    czemu_net_t *n = opaque;
    rx_put(n, buf, len);
    return (slirp_ssize_t)len;
}

static void cb_guest_error(const char *msg, void *opaque)
{
    czemu_net_t *n = opaque;
    czemu_logf(n->e, "slirp: guest error: %s", msg);
}

static int64_t cb_clock_get_ns(void *opaque)
{
    (void)opaque;
    return czemu_now_ns();
}

static struct ntimer *timer_add(czemu_net_t *n)
{
    struct ntimer *t = calloc(1, sizeof(*t));
    t->expire_ms = -1;
    t->next = n->timers;
    n->timers = t;
    return t;
}

static void *cb_timer_new(SlirpTimerCb cb, void *cb_opaque, void *opaque)
{
    struct ntimer *t = timer_add(opaque);
    t->cb = cb;
    t->cb_opaque = cb_opaque;
    t->id = -1;
    return t;
}

static void *cb_timer_new_opaque(SlirpTimerId id, void *cb_opaque, void *opaque)
{
    struct ntimer *t = timer_add(opaque);
    t->id = (int)id;
    t->cb_opaque = cb_opaque;
    return t;
}

static void cb_timer_free(void *timer, void *opaque)
{
    czemu_net_t *n = opaque;
    for (struct ntimer **pp = &n->timers; *pp; pp = &(*pp)->next)
        if (*pp == timer) {
            *pp = ((struct ntimer *)timer)->next;
            free(timer);
            return;
        }
}

static void cb_timer_mod(void *timer, int64_t expire_ms, void *opaque)
{
    (void)opaque;
    ((struct ntimer *)timer)->expire_ms = expire_ms;
}

static void cb_notify(void *opaque) { (void)opaque; }
#if SLIRP_CONFIG_VERSION_MAX >= 6
static void cb_register_poll_socket(slirp_os_socket s, void *opaque) { (void)s; (void)opaque; }
typedef slirp_os_socket cz_slirp_fd_t;
#else
typedef int cz_slirp_fd_t;
#endif
static void cb_register_poll_fd(int fd, void *opaque) { (void)fd; (void)opaque; }

static int cb_add_poll(cz_slirp_fd_t fd, int events, void *opaque)
{
    czemu_net_t *n = opaque;
    if (n->npfd == n->cap) {
        n->cap = n->cap ? n->cap * 2 : 32;
        n->pfd = realloc(n->pfd, sizeof(*n->pfd) * (size_t)n->cap);
    }
    short ev = 0;
    if (events & SLIRP_POLL_IN)
        ev |= POLLIN;
    if (events & SLIRP_POLL_OUT)
        ev |= POLLOUT;
    if (events & SLIRP_POLL_PRI)
        ev |= POLLPRI;
    n->pfd[n->npfd].fd = fd;
    n->pfd[n->npfd].events = ev;
    n->pfd[n->npfd].revents = 0;
    return n->npfd++;
}

static int cb_get_revents(int idx, void *opaque)
{
    czemu_net_t *n = opaque;
    if (idx < 0 || idx >= n->npfd)
        return 0;
    short r = n->pfd[idx].revents;
    int ev = 0;
    if (r & POLLIN)
        ev |= SLIRP_POLL_IN;
    if (r & POLLOUT)
        ev |= SLIRP_POLL_OUT;
    if (r & POLLPRI)
        ev |= SLIRP_POLL_PRI;
    if (r & POLLERR)
        ev |= SLIRP_POLL_ERR;
    if (r & POLLHUP)
        ev |= SLIRP_POLL_HUP;
    return ev;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
static const SlirpCb callbacks = {
    .send_packet = cb_send_packet,
    .guest_error = cb_guest_error,
    .clock_get_ns = cb_clock_get_ns,
    .timer_new = cb_timer_new,
    .timer_free = cb_timer_free,
    .timer_mod = cb_timer_mod,
    .notify = cb_notify,
    .timer_new_opaque = cb_timer_new_opaque,
    .register_poll_fd = cb_register_poll_fd,      /* used when cfg.version < 6 */
    .unregister_poll_fd = cb_register_poll_fd,
#if SLIRP_CONFIG_VERSION_MAX >= 6
    .register_poll_socket = cb_register_poll_socket,
    .unregister_poll_socket = cb_register_poll_socket,
#endif
};
#pragma clang diagnostic pop

/* ------------------------------------------------------------------------ */
/* host forwards                                                             */

static int free_port(int udp)
{
    int s = socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    if (s < 0)
        return 0;
    struct sockaddr_in a = {.sin_family = AF_INET};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof(a);
    int port = 0;
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 && getsockname(s, (struct sockaddr *)&a, &al) == 0)
        port = ntohs(a.sin_port);
    close(s);
    return port;
}

/* returns the host port actually bound, or -1 */
static int add_fwd(czemu_net_t *n, int udp, const char *haddr, int hport, const char *gaddr, int gport,
                   int fallback)
{
    struct in_addr h, g;
#if SLIRP_CHECK_VERSION(4, 7, 0)
    if (gaddr && *gaddr == '[') {               /* the guest's IPv6 address: from [::1] */
        struct sockaddr_in6 h6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)hport)};
        struct sockaddr_in6 g6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)gport)};
        char a[64];
        snprintf(a, sizeof(a), "%.*s", (int)strcspn(gaddr + 1, "]"), gaddr + 1);
        h6.sin6_addr = in6addr_loopback;
        if (inet_pton(AF_INET6, a, &g6.sin6_addr) != 1 ||
            slirp_add_hostxfwd(n->slirp, (struct sockaddr *)&h6, sizeof(h6), (struct sockaddr *)&g6, sizeof(g6),
                               SLIRP_HOSTFWD_V6ONLY | (udp ? SLIRP_HOSTFWD_UDP : 0))) {
            czemu_logf(n->e, "hostfwd: cannot forward [::1]:%d to %s:%d", hport, gaddr, gport);
            return -1;
        }
        size_t l = strlen(n->fwd_text);
        snprintf(n->fwd_text + l, sizeof(n->fwd_text) - l, "%s [::1]:%d -> %s:%d\n", udp ? "udp" : "tcp", hport,
                 gaddr, gport);
        return hport;
    }
#endif
    if (!haddr || !*haddr)
        haddr = "127.0.0.1";
    if (!gaddr || !*gaddr)
        gaddr = GUEST_IP;
    if (inet_pton(AF_INET, haddr, &h) != 1 || inet_pton(AF_INET, gaddr, &g) != 1) {
        czemu_logf(n->e, "hostfwd: bad address %s / %s", haddr, gaddr);
        return -1;
    }
    int port = hport > 0 ? hport : free_port(udp);
    int rc = slirp_add_hostfwd(n->slirp, udp, h, port, g, gport);
    if (rc != 0 && fallback) {
        int alt = free_port(udp);
        czemu_logf(n->e, "hostfwd: %s %s:%d busy, using port %d instead", udp ? "udp" : "tcp", haddr,
                   port, alt);
        port = alt;
        rc = slirp_add_hostfwd(n->slirp, udp, h, port, g, gport);
    }
    if (rc != 0) {
        czemu_logf(n->e, "hostfwd: cannot bind %s %s:%d", udp ? "udp" : "tcp", haddr, port);
        return -1;
    }
    size_t l = strlen(n->fwd_text);
    snprintf(n->fwd_text + l, sizeof(n->fwd_text) - l, "%s %s:%d -> %s:%d\n", udp ? "udp" : "tcp", haddr,
             port, gaddr, gport);
    return port;
}

/* "[tcp|udp:][haddr]:hport-[gaddr]:gport" or "hport:gport" or "hport-gport";
 * an IPv6 gaddr is written in brackets ("tcp:8022-[fd43:5a::1]:22") */
static void parse_fwd(czemu_net_t *n, const char *spec)
{
    char s[256];
    snprintf(s, sizeof(s), "%s", spec);
    char *p = s;
    int udp = 0;
    if (!strncmp(p, "tcp:", 4))
        p += 4;
    else if (!strncmp(p, "udp:", 4)) {
        udp = 1;
        p += 4;
    }
    char haddr[64] = "", gaddr[64] = "";
    int hport = 0, gport = 0;
    char *dash = strchr(p, '-');
    if (dash) {
        *dash = 0;
        char *hp = p, *gp = dash + 1;
        char *c = strrchr(hp, ':');
        if (c) {
            *c = 0;
            snprintf(haddr, sizeof(haddr), "%s", hp);
            hport = atoi(c + 1);
        } else {
            hport = atoi(hp);
        }
        c = strrchr(gp, ':');
        if (c) {
            *c = 0;
            snprintf(gaddr, sizeof(gaddr), "%s", gp);
            gport = atoi(c + 1);
        } else {
            gport = atoi(gp);
        }
    } else {
        char *c = strchr(p, ':');
        if (!c) {
            czemu_logf(n->e, "hostfwd: cannot parse '%s'", spec);
            return;
        }
        *c = 0;
        hport = atoi(p);
        gport = atoi(c + 1);
    }
    if (gport <= 0 || gport > 65535 || hport < 0 || hport > 65535) {
        czemu_logf(n->e, "hostfwd: bad ports in '%s'", spec);
        return;
    }
    add_fwd(n, udp, haddr, hport, gaddr, gport, 0);
}
#endif /* CZEMU_HAVE_SLIRP */

czemu_net_t *czemu_net_new(czemu_t *e)
{
    czemu_net_t *n = calloc(1, sizeof(*n));
    n->e = e;
    n->n = (volatile struct czpv_net *)(e->pv + CZPV_OFF_NET);
    n->rx = e->pv + CZPV_OFF_NET_RX;
    n->tx = e->pv + CZPV_OFF_NET_TX;
#ifdef CZEMU_HAVE_SLIRP
    SlirpConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.version = SLIRP_CONFIG_VERSION_MAX >= 6 ? 6 : 4;
    cfg.restricted = 0;
    const char *p4 = getenv("CZEMU_NET4");
    cfg.in_enabled = !p4 || strcmp(p4, "off");
    inet_pton(AF_INET, "10.0.2.0", &cfg.vnetwork);
    inet_pton(AF_INET, "255.255.255.0", &cfg.vnetmask);
    inet_pton(AF_INET, "10.0.2.2", &cfg.vhost);
    n->dns = getenv("CZEMU_DNS");
    n->blackhole = getenv("CZEMU_BLACKHOLE");
    const char *p6 = getenv("CZEMU_NET6");
    if (!p6 || !*p6)
        p6 = PREFIX6;
    cfg.in6_enabled = inet_pton(AF_INET6, p6, &cfg.vprefix_addr6) == 1;
    if (cfg.in6_enabled) {
        cfg.vprefix_len = 64;
        memset(&cfg.vprefix_addr6.s6_addr[8], 0, 8);
        cfg.vhost6 = cfg.vnameserver6 = cfg.vprefix_addr6;
        cfg.vhost6.s6_addr[15] = 2;
        cfg.vnameserver6.s6_addr[15] = 3;
    } else if (strcmp(p6, "off")) {
        czemu_logf(e, "CZEMU_NET6: bad prefix '%s', no IPv6", p6);
    }
    cfg.vhostname = "cardputer";
    inet_pton(AF_INET, GUEST_IP, &cfg.vdhcp_start);
    inet_pton(AF_INET, "10.0.2.3", &cfg.vnameserver);
    cfg.if_mtu = 1500;
    cfg.if_mru = 1500;
    n->slirp = slirp_new(&cfg, &callbacks, n);
    if (!n->slirp) {
        free(n);
        return NULL;
    }
    if (e->cfg.ssh_fwd_port)
        n->ssh_port = add_fwd(n, 0, "127.0.0.1", e->cfg.ssh_fwd_port > 0 ? e->cfg.ssh_fwd_port : 0, GUEST_IP,
                              22, 1);
    if (n->ssh_port < 0)
        n->ssh_port = 0;
    if (e->cfg.hostfwd) {
        char *list = strdup(e->cfg.hostfwd), *save = NULL;
        for (char *t = strtok_r(list, ", ", &save); t; t = strtok_r(NULL, ", ", &save))
            parse_fwd(n, t);
        free(list);
    }
#else
    czemu_logf(e, "built without libslirp: guest frames are only traced/dropped");
#endif
    czemu_net_reset(n);
    return n;
}

void czemu_net_poll(czemu_net_t *n, int timeout_ms)
{
    uint32_t link = RD32(&n->n->link_up);
    if (link != n->last_link) {
        czemu_logf(n->e, "net: link %s", link ? "up" : "down");
        n->last_link = link;
    }
#ifdef CZEMU_HAVE_SLIRP
    uint32_t to = (uint32_t)timeout_ms;
    n->npfd = 0;
#if SLIRP_CONFIG_VERSION_MAX >= 6
    slirp_pollfds_fill_socket(n->slirp, &to, cb_add_poll, n);
#else
    slirp_pollfds_fill(n->slirp, &to, cb_add_poll, n);
#endif
    if ((int)to > timeout_ms)
        to = (uint32_t)timeout_ms;
    int rc = poll(n->pfd, (nfds_t)n->npfd, (int)to);
    slirp_pollfds_poll(n->slirp, rc < 0, cb_get_revents, n);
    int64_t now = czemu_now_ns() / 1000000;
    for (struct ntimer *t = n->timers; t; t = t->next) {
        if (t->expire_ms >= 0 && t->expire_ms <= now) {
            t->expire_ms = -1;
            if (t->cb)
                t->cb(t->cb_opaque);
            else
                slirp_handle_timer(n->slirp, (SlirpTimerId)t->id, t->cb_opaque);
            break;   /* list may have changed */
        }
    }
#else
    usleep((useconds_t)timeout_ms * 1000);
#endif
    tx_drain(n);
}

void czemu_net_free(czemu_net_t *n)
{
#ifdef CZEMU_HAVE_SLIRP
    if (n->slirp)
        slirp_cleanup(n->slirp);
#endif
    while (n->timers) {
        struct ntimer *t = n->timers;
        n->timers = t->next;
        free(t);
    }
    free(n->pfd);
    free(n);
}
