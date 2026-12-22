/* UDP sockets and ICMP echo (ping) on the lwIP raw API. */
#include "net_priv.h"
#include <string.h>

#include "lwip/udp.h"
#include "lwip/raw.h"
#include "lwip/icmp.h"
#include "lwip/icmp6.h"
#include "lwip/inet_chksum.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/ip6.h"

#define UDP_QMAX 32

typedef struct {
    struct pbuf *p;
    cz_ipaddr_t  ip;
    u16          port;
} dgram_t;

struct cz_udp {
    struct udp_pcb *pcb;
    dgram_t         q[UDP_QMAX];
    u32             qh, qt;
    cz_waitq_t      wq;
    bool            closed;
    int             users;
    u32             drops;
};

static int nudp;
int net_udp_count(void) { return nudp; }

static void udp_free(cz_udp_t *u)
{
    while (u->qt != u->qh) {
        pbuf_free(u->q[u->qt % UDP_QMAX].p);
        u->qt++;
    }
    nudp--;
    cz_free(u);
}

static void udp_recv_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port)
{
    cz_udp_t *u = arg;
    if (!u || u->closed || u->qh - u->qt >= UDP_QMAX) {
        if (u)
            u->drops++;
        pbuf_free(p);
        return;
    }
    dgram_t *d = &u->q[u->qh % UDP_QMAX];
    d->p = p;
    d->ip = net_from_ip(addr);
    d->port = port;
    u->qh++;
    cz_waitq_wake_all(&u->wq);
}

int cz_udp_open(u16 local_port, cz_udp_t **out)
{
    if (!out)
        return -CZ_EINVAL;
    *out = NULL;
    net_ensure();
    cz_udp_t *u = cz_calloc(1, sizeof(*u));
    if (!u)
        return -CZ_ENOMEM;
    cz_waitq_init(&u->wq);
    u->pcb = udp_new_ip_type(IPADDR_TYPE_ANY);
    if (!u->pcb) {
        cz_free(u);
        return -CZ_ENOMEM;
    }
    ip_set_option(u->pcb, SOF_BROADCAST);
    err_t e = udp_bind(u->pcb, IP_ANY_TYPE, local_port);
    if (e != ERR_OK) {
        udp_remove(u->pcb);
        cz_free(u);
        return net_err(e);
    }
    udp_recv(u->pcb, udp_recv_cb, u);
    nudp++;
    *out = u;
    return 0;
}

int cz_udp_sendto(cz_udp_t *u, u32 ip_be, u16 port, const void *buf, size_t n)
{
    cz_ipaddr_t a = cz_ipaddr_v4(ip_be);
    return cz_udp_sendto_ip(u, &a, port, buf, n);
}

int cz_udp_sendto_ip(cz_udp_t *u, const cz_ipaddr_t *ip, u16 port, const void *buf, size_t n)
{
    ip_addr_t dst;
    if (!u || !ip || net_to_ip(ip, &dst) < 0 || u->closed || !port || (!buf && n) || n > 65507)
        return -CZ_EINVAL;
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)n, PBUF_RAM);
    if (!p)
        return -CZ_ENOMEM;
    if (n)
        pbuf_take(p, buf, (u16_t)n);
    err_t e = udp_sendto(u->pcb, p, &dst, port);
    pbuf_free(p);
    net_kick();
    return e == ERR_OK ? (int)n : net_err(e);
}

ssize_t cz_udp_recvfrom(cz_udp_t *u, void *buf, size_t n, u32 *ip_be, u16 *port, int timeout_ms)
{
    cz_ipaddr_t a;
    ssize_t r = cz_udp_recvfrom_ip(u, buf, n, &a, port, timeout_ms);
    if (r >= 0 && ip_be)
        *ip_be = a.family == 4 ? a.v4 : 0;
    return r;
}

ssize_t cz_udp_recvfrom_ip(cz_udp_t *u, void *buf, size_t n, cz_ipaddr_t *ip, u16 *port, int timeout_ms)
{
    if (!u || (!buf && n))
        return -CZ_EINVAL;
    if (u->closed)
        return -CZ_ECLOSED;
    u->users++;
    cz_wait_event(&u->wq, u->qt != u->qh || u->closed, timeout_ms);
    ssize_t r;
    if (u->closed) {
        r = -CZ_ECLOSED;
    } else if (u->qt != u->qh) {
        dgram_t *d = &u->q[u->qt % UDP_QMAX];
        u->qt++;
        size_t take = CZ_MIN(n, (size_t)d->p->tot_len);
        if (take)
            pbuf_copy_partial(d->p, buf, (u16_t)take, 0);
        if (ip)
            *ip = d->ip;
        if (port)
            *port = d->port;
        pbuf_free(d->p);
        r = (ssize_t)take;
    } else {
        r = -CZ_ETIMEDOUT;
    }
    if (--u->users == 0 && u->closed)
        udp_free(u);
    return r;
}

int cz_udp_close(cz_udp_t *u)
{
    if (!u || u->closed)
        return -CZ_EINVAL;
    u->closed = true;
    udp_recv(u->pcb, NULL, NULL);
    udp_remove(u->pcb);
    u->pcb = NULL;
    cz_waitq_wake_all(&u->wq);
    if (u->users == 0)
        udp_free(u);
    return 0;
}

/* ---- ping ------------------------------------------------------------------- */
typedef struct {
    u16        id, seq;
    cz_ipaddr_t target;
    bool       got;
    u64        t_recv;
    cz_waitq_t wq;
} ping_ctx_t;

static u16 ping_seq;

static u8_t ping_recv_cb(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    ping_ctx_t *c = arg;
    u8 vhl;
    struct icmp_echo_hdr eh;
    if (pbuf_copy_partial(p, &vhl, 1, 0) != 1)
        return 0;
    bool v6 = c->target.family == 6;
    u16 hl = v6 ? IP6_HLEN : (u16)((vhl & 0x0f) * 4);
    u8 nexth;
    if (v6 && (pbuf_copy_partial(p, &nexth, 1, 6) != 1 || nexth != IP6_NEXTH_ICMP6))
        return 0;                 /* extension headers: not our echo */
    if (p->tot_len < hl + sizeof(eh) || pbuf_copy_partial(p, &eh, sizeof(eh), hl) != sizeof(eh))
        return 0;
    if (eh.type != (v6 ? ICMP6_TYPE_EREP : ICMP_ER) || eh.id != lwip_htons(c->id) || eh.seqno != lwip_htons(c->seq))
        return 0;
    cz_ipaddr_t from = net_from_ip(addr);
    if (!cz_ipaddr_eq(&from, &c->target))
        return 0;
    c->got = true;
    c->t_recv = cz_time_us();
    cz_waitq_wake_all(&c->wq);
    pbuf_free(p);
    return 1;                     /* eaten */
}

int cz_ping(u32 ip_be, int timeout_ms, u32 *rtt_us)
{
    cz_ipaddr_t a = cz_ipaddr_v4(ip_be);
    return cz_ping_ip(&a, timeout_ms, rtt_us);
}

int cz_ping_ip(const cz_ipaddr_t *ip, int timeout_ms, u32 *rtt_us)
{
    ip_addr_t dst;
    if (!ip)
        return -CZ_EINVAL;
    net_ensure();
    ping_ctx_t c;
    memset(&c, 0, sizeof(c));
    cz_waitq_init(&c.wq);
    c.id = (u16)(0xC200 | (cz_net_rand() & 0xff));
    c.seq = ++ping_seq;
    if (net_to_ip(ip, &dst) < 0)
        return -CZ_EINVAL;
    c.target = net_from_ip(&dst);
    bool v6 = c.target.family == 6;
    struct raw_pcb *pcb = v6 ? raw_new_ip_type(IPADDR_TYPE_V6, IP6_NEXTH_ICMP6)
                             : raw_new_ip_type(IPADDR_TYPE_V4, IP_PROTO_ICMP);
    if (!pcb)
        return -CZ_ENOMEM;
    raw_recv(pcb, ping_recv_cb, &c);
    if (v6) {                     /* the checksum covers the addresses: raw_sendto fills it in */
        pcb->chksum_reqd = 1;
        pcb->chksum_offset = 2;
    } else {
        raw_bind(pcb, IP4_ADDR_ANY);
    }

    const u16 payload = 32;
    struct pbuf *p = pbuf_alloc(PBUF_IP, (u16_t)(sizeof(struct icmp_echo_hdr) + payload), PBUF_RAM);
    if (!p) {
        raw_remove(pcb);
        return -CZ_ENOMEM;
    }
    struct icmp_echo_hdr *eh = p->payload;
    ICMPH_TYPE_SET(eh, v6 ? ICMP6_TYPE_EREQ : ICMP_ECHO);
    ICMPH_CODE_SET(eh, 0);
    eh->chksum = 0;
    eh->id = lwip_htons(c.id);
    eh->seqno = lwip_htons(c.seq);
    u8 *d = (u8 *)(eh + 1);
    for (u16 i = 0; i < payload; i++)
        d[i] = (u8)('a' + i % 23);
    if (!v6)
        eh->chksum = inet_chksum(eh, p->len);

    u64 t0 = cz_time_us();
    err_t e = raw_sendto(pcb, p, &dst);
    pbuf_free(p);
    int r;
    if (e != ERR_OK) {
        r = net_err(e);
    } else {
        net_kick();
        r = cz_wait_event(&c.wq, c.got, timeout_ms);
        if (r == 0 && rtt_us)
            *rtt_us = (u32)(c.t_recv - t0);
    }
    raw_remove(pcb);              /* no callback can run after this */
    return r;
}
