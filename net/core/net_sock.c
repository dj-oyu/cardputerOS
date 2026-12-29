/* Blocking TCP sockets on top of the lwIP raw API (see include/cz/net.h).
 *
 * Each cz_sock_t wraps a tcp_pcb. lwIP callbacks (run by whichever thread is
 * inside lwIP, usually the net thread) only queue data / record state and
 * wake waiters. Received pbufs are kept until the application reads them and
 * the receive window is reopened (tcp_recved) only then, which gives proper
 * flow control. A socket is freed when it was closed and no thread is
 * blocked on it anymore (users == 0).                                      */
#include "net_priv.h"
#include <cz/tty.h>
#include <stdio.h>
#include <string.h>

#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"

enum { SK_CONN = 1, SK_LISTEN = 2 };
#define RX_MAX_BUFS   64    /* coalesce the RX chain beyond this many pbufs */
#define BACKLOG_MAX   16

struct cz_sock {
    cz_list_t       node;        /* all sockets */
    u8              kind;
    bool            connected;   /* handshake done */
    bool            fin;         /* peer sent FIN */
    bool            closed;      /* closed by the application */
    bool            shut_wr;
    int             err;         /* sticky error after the pcb died */
    struct tcp_pcb *pcb;
    struct pbuf    *rx;          /* unread data */
    u32             rx_len;
    u32             rx_bufs;
    cz_waitq_t      wq;
    int             users;       /* threads inside a blocking call */
    cz_ipaddr_t     rip, lip;
    u16             rport, lport;
    /* listener */
    cz_list_t       accq;
    int             nacc, backlog;
    /* not yet accepted connection */
    cz_list_t       accnode;
    cz_sock_t      *parent;
    cz_sem_t       *notify;
    u32            *ready;
    u32             bits;
    u64             rx_bytes, tx_bytes;
};

static cz_list_t all_socks = CZ_LIST_INIT(all_socks);
static int nsocks;

int net_sock_count(void) { return nsocks; }

static cz_sock_t *sk_alloc(u8 kind)
{
    cz_sock_t *s = cz_calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->kind = kind;
    cz_waitq_init(&s->wq);
    cz_list_init(&s->accq);
    cz_list_init(&s->accnode);
    cz_list_add_tail(&all_socks, &s->node);
    nsocks++;
    return s;
}

static void sk_free(cz_sock_t *s)
{
    if (s->rx)
        pbuf_free(s->rx);
    s->rx = NULL;
    cz_list_del(&s->node);
    nsocks--;
    cz_free(s);
}

static void sk_put(cz_sock_t *s)
{
    if (--s->users == 0 && s->closed)
        sk_free(s);
}

static void sk_wake(cz_sock_t *s)
{
    cz_waitq_wake_all(&s->wq);
    if (s->ready) *s->ready |= s->bits;
    if (s->notify)
        cz_sem_post(s->notify);
}

static void sk_detach(struct tcp_pcb *pcb)
{
    tcp_arg(pcb, NULL);
    if (pcb->state == LISTEN) {
        tcp_accept(pcb, NULL);
        return;
    }
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
}

/* ---- lwIP callbacks ------------------------------------------------------ */
static err_t sk_recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    cz_sock_t *s = arg;
    if (!s) {                     /* detached: behave like tcp_recv_null */
        if (p) {
            tcp_recved(pcb, p->tot_len);
            pbuf_free(p);
        }
        return ERR_OK;
    }
    if (!p) {
        s->fin = true;
        sk_wake(s);
        return ERR_OK;
    }
    if (s->rx) {
        pbuf_cat(s->rx, p);
    } else {
        s->rx = p;
    }
    s->rx_len += p->tot_len;
    s->rx_bufs += pbuf_clen(p);
    if (s->rx_bufs > RX_MAX_BUFS) {
        /* many tiny segments: copy into one RAM pbuf to free pool buffers */
        struct pbuf *q = pbuf_clone(PBUF_RAW, PBUF_RAM, s->rx);
        if (q) {
            pbuf_free(s->rx);
            s->rx = q;
            s->rx_bufs = 1;
        }
    }
    sk_wake(s);
    return ERR_OK;
}

static err_t sk_sent_cb(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    cz_sock_t *s = arg;
    if (s)
        sk_wake(s);
    return ERR_OK;
}

static void sk_err_cb(void *arg, err_t err)
{
    cz_sock_t *s = arg;
    if (!s)
        return;
    s->pcb = NULL;                /* already freed by lwIP */
    if (err == ERR_CLSD) {
        s->fin = true;
    } else if (err == ERR_RST && !s->connected) {
        s->err = -CZ_ECONNREFUSED;
    } else {
        s->err = net_err(err);
        if (!s->err)
            s->err = -CZ_ECONNRESET;
    }
    sk_wake(s);
}

/* Many IPv4 lines carry less than 1500 bytes (PPPoE 1492 or 1454, IPv4 over IPv6 1460), and lwIP
 * neither discovers the path MTU nor hears that a full-size segment was dropped: anything longer
 * than one segment would be sent again forever.  Beyond the local network, packets stay at 1400. */
#define SK_WAN_MSS (1400 - 40)
static void sk_limit_mss(struct tcp_pcb *pcb)
{
    if (!IP_IS_V4_VAL(pcb->remote_ip) || pcb->mss <= SK_WAN_MSS)
        return;
    const ip4_addr_t *to = ip_2_ip4(&pcb->remote_ip);
    struct netif *nif = ip4_route(to);
    if (nif && !ip4_addr_isloopback(to) && !ip4_addr_net_eq(to, netif_ip4_addr(nif), netif_ip4_netmask(nif)))
        pcb->mss = SK_WAN_MSS;
}

static err_t sk_connected_cb(void *arg, struct tcp_pcb *pcb, err_t err)
{
    cz_sock_t *s = arg;
    if (s) {
        s->connected = true;
        s->lip = net_from_ip(&pcb->local_ip);
        s->lport = pcb->local_port;
        sk_limit_mss(pcb);
        sk_wake(s);
    }
    return ERR_OK;
}

static void sk_setup(cz_sock_t *s, struct tcp_pcb *pcb)
{
    s->pcb = pcb;
    tcp_arg(pcb, s);
    tcp_recv(pcb, sk_recv_cb);
    tcp_sent(pcb, sk_sent_cb);
    tcp_err(pcb, sk_err_cb);
    tcp_nagle_disable(pcb);
}

static err_t sk_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    cz_sock_t *l = arg;
    if (err != ERR_OK || !newpcb)
        return ERR_VAL;
    if (!l || l->closed || l->nacc >= l->backlog)
        return ERR_MEM;           /* lwIP aborts (RST) the new connection */
    cz_sock_t *s = sk_alloc(SK_CONN);
    if (!s)
        return ERR_MEM;
    sk_setup(s, newpcb);
    sk_limit_mss(newpcb);
    s->connected = true;
    s->rip = net_from_ip(&newpcb->remote_ip);
    s->rport = newpcb->remote_port;
    s->lip = net_from_ip(&newpcb->local_ip);
    s->lport = newpcb->local_port;
    s->parent = l;
    cz_list_add_tail(&l->accq, &s->accnode);
    l->nacc++;
    sk_wake(l);
    return ERR_OK;
}

/* ---- API ---------------------------------------------------------------------- */
static int sk_start(const cz_ipaddr_t *to, u16 port, cz_sem_t *sem, cz_sock_t **out)
{
    ip_addr_t ip;
    int r = net_to_ip(to, &ip);
    if (r < 0)
        return r;
    cz_sock_t *s = sk_alloc(SK_CONN);
    if (!s)
        return -CZ_ENOMEM;
    struct tcp_pcb *pcb = tcp_new_ip_type(IP_GET_TYPE(&ip));
    if (!pcb) {
        sk_free(s);
        return -CZ_ENOMEM;
    }
    sk_setup(s, pcb);
    s->rip = net_from_ip(&ip);
    s->rport = port;
    s->notify = sem;
    err_t e = tcp_connect(pcb, &ip, port, sk_connected_cb);
    if (e != ERR_OK) {
        sk_detach(pcb);
        tcp_close(pcb);           /* still CLOSED: just frees it */
        sk_free(s);
        return net_err(e);
    }
    net_kick();
    *out = s;
    return 0;
}

static void sk_drop(cz_sock_t *s)
{
    if (s->pcb) {
        sk_detach(s->pcb);
        tcp_abort(s->pcb);
        s->pcb = NULL;
        net_kick();
    }
    sk_free(s);
}

/* Connect to the first of n addresses that answers (net_addr.h: net_he_t). */
static int connect_any(const cz_ipaddr_t *to, int n, u16 port, u64 deadline, int timeout_ms, cz_sock_t **out)
{
    cz_sock_t *s[2] = { NULL, NULL };
    u64 begun[2] = { 0, 0 };
    net_he_t he;
    cz_sem_t sem;
    int err = -CZ_EHOSTUNREACH, won = -1;
    cz_sem_init(&sem, 0);
    net_he_init(&he, n);
    for (;;) {
        for (int i = 0; i < he.started && won < 0; i++) {
            if (!s[i])
                continue;
            if (s[i]->connected && s[i]->pcb && !s[i]->err) {
                won = i;
            } else if (s[i]->err || !s[i]->pcb) {
                int e = s[i]->err ? s[i]->err : -CZ_ECLOSED;
                if (err == -CZ_EHOSTUNREACH || e == -CZ_ECONNREFUSED)
                    err = e;
                sk_drop(s[i]);
                s[i] = NULL;
                he.failed++;
            }
        }
        if (won >= 0)
            break;
        int wait, left = net_left(deadline, timeout_ms);
        int act = net_he_step(&he, cz_time_ms(), &wait);
        if (act == NET_HE_FAILED)
            break;
        if (act == NET_HE_START) {
            int i = he.started - 1, r = sk_start(&to[i], port, &sem, &s[i]);
            begun[i] = cz_time_ms();
            if (r < 0) {
                he.failed++;
                if (err == -CZ_EHOSTUNREACH)
                    err = r;
            }
            continue;
        }
        if (!left) {
            err = -CZ_ETIMEDOUT;
            break;
        }
        cz_sem_wait(&sem, wait < 0 ? left : left < 0 ? wait : CZ_MIN(wait, left));
    }
    /* remember whether IPv6 is any good here (only to compare: IPv4 worked) */
    for (int i = 0; i < n && won >= 0; i++)
        if (to[i].family == 6 && net_addr_class(&to[i]) == NET_C_GLOBAL6) {
            if (i == won)
                net_ip6_result(true);
            else if (to[won].family == 4 && s[i] && cz_time_ms() - begun[i] >= NET_HE_DELAY_MS)
                net_ip6_result(false);
        }
    for (int i = 0; i < n; i++)
        if (i != won && s[i])
            sk_drop(s[i]);
    if (won < 0)
        return err;
    s[won]->notify = NULL;
    *out = s[won];
    return 0;
}

int cz_tcp_connect(const char *host, u16 port, int timeout_ms, cz_sock_t **out)
{
    if (!host || !out || !port)
        return -CZ_EINVAL;
    *out = NULL;
    net_ensure();
    u64 deadline = cz_time_ms() + (u64)(timeout_ms < 0 ? 0 : timeout_ms);
    cz_ipaddr_t ip[2];
    int n = net_dns_lookup_all(host, 0, ip, timeout_ms);
    return n < 0 ? n : connect_any(ip, n, port, deadline, timeout_ms, out);
}

int cz_tcp_connect_ip(const cz_ipaddr_t *ip, u16 port, int timeout_ms, cz_sock_t **out)
{
    if (!ip || !out || !port)
        return -CZ_EINVAL;
    *out = NULL;
    net_ensure();
    return connect_any(ip, 1, port, cz_time_ms() + (u64)(timeout_ms < 0 ? 0 : timeout_ms), timeout_ms, out);
}

/* Connects without waiting: cz_tcp_status() tells how far it is. */
int cz_tcp_start(u32 address, u16 port, cz_sock_t **out)
{
    if (!out || !port) return -CZ_EINVAL;
    *out = NULL;
    net_ensure();
    cz_ipaddr_t ip = cz_ipaddr_v4(address);
    return sk_start(&ip, port, NULL, out);
}

int cz_tcp_status(cz_sock_t *s)
{
    if (!s || s->kind != SK_CONN) return -CZ_EINVAL;
    if (s->err) return s->err;
    if (!s->pcb || s->closed) return -CZ_ECLOSED;
    return s->connected ? 0 : -CZ_EAGAIN;
}

int cz_tcp_listen(u16 port, int backlog, cz_sock_t **out)
{
    if (!out || !port)
        return -CZ_EINVAL;
    return cz_tcp_bind_listen(0, port, backlog, out);
}

int cz_tcp_bind_listen(u32 address, u16 port, int backlog, cz_sock_t **out)
{
    if (!out) return -CZ_EINVAL;
    *out = NULL;
    net_ensure();
    cz_sock_t *s = sk_alloc(SK_LISTEN);
    if (!s)
        return -CZ_ENOMEM;
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);     /* address 0: both families */
    if (!pcb) {
        sk_free(s);
        return -CZ_ENOMEM;
    }
    ip_set_option(pcb, SOF_REUSEADDR);
    ip_addr_t ip = *IP_ANY_TYPE;
    if (address)
        ip_addr_set_ip4_u32_val(ip, address);
    err_t e = tcp_bind(pcb, &ip, port);
    if (e != ERR_OK) {
        tcp_close(pcb);
        sk_free(s);
        return net_err(e);
    }
    s->backlog = CZ_CLAMP(backlog, 1, BACKLOG_MAX);
    struct tcp_pcb *lpcb = tcp_listen_with_backlog_and_err(pcb, (u8_t)s->backlog, &e);
    if (!lpcb) {
        tcp_close(pcb);
        sk_free(s);
        return net_err(e);
    }
    s->pcb = lpcb;
    s->lip = cz_ipaddr_v4(address);
    s->lport = lpcb->local_port;
    tcp_arg(lpcb, s);
    tcp_accept(lpcb, sk_accept_cb);
    *out = s;
    return 0;
}

int cz_tcp_accept(cz_sock_t *l, cz_sock_t **out, int timeout_ms)
{
    if (!l || !out || l->kind != SK_LISTEN)
        return -CZ_EINVAL;
    *out = NULL;
    if (l->closed)
        return -CZ_ECLOSED;
    l->users++;
    cz_wait_event(&l->wq, !cz_list_empty(&l->accq) || l->closed, timeout_ms);
    int r;
    if (l->closed) {
        r = -CZ_ECLOSED;
    } else if (!cz_list_empty(&l->accq)) {
        cz_sock_t *s = CZ_CONTAINER_OF(l->accq.next, cz_sock_t, accnode);
        cz_list_del(&s->accnode);
        l->nacc--;
        s->parent = NULL;
        *out = s;
        r = 0;
    } else {
        r = -CZ_ETIMEDOUT;
    }
    sk_put(l);
    return r;
}

static void sk_close_conn(cz_sock_t *s, bool abort);

static bool sk_readable(cz_sock_t *s)
{
    return s->rx || s->fin || s->err || !s->pcb || s->closed;
}

void cz_sock_cancel(cz_sock_t *s)
{
    if (!s || s->kind != SK_CONN || s->closed)
        return;
    sk_close_conn(s, true);
    s->err = -CZ_ECANCELED;
    sk_wake(s);
    net_kick();
}

bool cz_sock_idle(cz_sock_t *s)
{
    return s && s->kind == SK_CONN && s->connected && !s->shut_wr && !sk_readable(s);
}

ssize_t cz_sock_read(cz_sock_t *s, void *buf, size_t n, int timeout_ms)
{
    if (!s || s->kind != SK_CONN || (!buf && n))
        return -CZ_EINVAL;
    if (s->closed)
        return -CZ_ECLOSED;
    if (!n)
        return 0;
    s->users++;
    cz_wait_event(&s->wq, sk_readable(s), timeout_ms);
    ssize_t r;
    if (s->closed) {
        r = -CZ_ECLOSED;
    } else if (s->rx) {
        size_t take = CZ_MIN(n, (size_t)s->rx_len);
        if (take > 0xFFFF)
            take = 0xFFFF;
        pbuf_copy_partial(s->rx, buf, (u16_t)take, 0);
        s->rx = pbuf_free_header(s->rx, (u16_t)take);
        s->rx_len -= (u32)take;
        s->rx_bufs = s->rx ? pbuf_clen(s->rx) : 0;
        s->rx_bytes += take;
        if (s->pcb) {
            tcp_recved(s->pcb, (u16_t)take);
            net_kick();
        }
        r = (ssize_t)take;
    } else if (s->err) {
        r = s->err;
    } else if (s->fin || !s->pcb) {
        r = -CZ_ECLOSED;
    } else {
        r = 0;                    /* timeout */
    }
    sk_put(s);
    return r;
}

ssize_t cz_sock_try_write(cz_sock_t *s, const void *buf, size_t n)
{
    int status = cz_tcp_status(s);
    if (status) return status;
    if (s->shut_wr) return -CZ_ECLOSED;
    if (!n) return 0;
    if (!buf) return -CZ_EINVAL;
    size_t room = tcp_sndbuf(s->pcb);
    if (!room || tcp_sndqueuelen(s->pcb) >= TCP_SND_QUEUELEN - 1) return -CZ_EAGAIN;
    size_t take = CZ_MIN(n, CZ_MIN(room, 65535u));
    err_t e = tcp_write(s->pcb, buf, (u16_t)take, TCP_WRITE_FLAG_COPY);
    if (e != ERR_OK) return net_err(e);
    s->tx_bytes += take;
    tcp_output(s->pcb);
    net_kick();
    return (ssize_t)take;
}

ssize_t cz_sock_write(cz_sock_t *s, const void *buf, size_t n)
{
    if (!s || s->kind != SK_CONN || (!buf && n))
        return -CZ_EINVAL;
    if (s->closed || s->shut_wr)
        return -CZ_ECLOSED;
    if (!n)
        return 0;
    const u8 *p = buf;
    size_t done = 0;
    ssize_t r = 0;
    s->users++;
    while (done < n) {
        if (s->closed || s->shut_wr) {
            r = -CZ_ECLOSED;
            break;
        }
        if (!s->pcb) {
            r = s->err ? s->err : -CZ_ECLOSED;
            break;
        }
        size_t room = tcp_sndbuf(s->pcb);
        if (tcp_sndqueuelen(s->pcb) >= TCP_SND_QUEUELEN - 1)
            room = 0;
        if (!room) {
            tcp_output(s->pcb);
            net_kick();
            cz_waitq_wait(&s->wq, 500);
            continue;
        }
        size_t chunk = CZ_MIN(n - done, room);
        if (chunk > 0xFFFF)
            chunk = 0xFFFF;
        u8 flags = TCP_WRITE_FLAG_COPY | (done + chunk < n ? TCP_WRITE_FLAG_MORE : 0);
        err_t e = tcp_write(s->pcb, p + done, (u16_t)chunk, flags);
        if (e == ERR_MEM) {
            /* out of segments / pbufs: push what we have, wait for ACKs */
            tcp_output(s->pcb);
            net_kick();
            cz_waitq_wait(&s->wq, 50);
            continue;
        }
        if (e != ERR_OK) {
            r = net_err(e);
            break;
        }
        done += chunk;
        s->tx_bytes += chunk;
    }
    if (s->pcb && !s->closed) {
        tcp_output(s->pcb);
        net_kick();
    }
    sk_put(s);
    return r < 0 ? r : (ssize_t)n;
}

static void sk_close_conn(cz_sock_t *s, bool abort)
{
    struct tcp_pcb *pcb = s->pcb;
    s->pcb = NULL;
    if (pcb) {
        sk_detach(pcb);
        if (abort) {
            tcp_abort(pcb);
        } else {
            if (s->rx_len)        /* unread data would otherwise cause a RST */
                tcp_recved(pcb, (u16_t)CZ_MIN(s->rx_len, 0xFFFFu));
            if (tcp_close(pcb) != ERR_OK)
                tcp_abort(pcb);
        }
    }
    if (s->rx)
        pbuf_free(s->rx);
    s->rx = NULL;
    s->rx_len = 0;
    s->rx_bufs = 0;
}

static int sk_close(cz_sock_t *s, bool abort)
{
    if (!s)
        return -CZ_EINVAL;
    if (s->closed)
        return -CZ_ECLOSED;
    s->closed = true;
    if (s->kind == SK_LISTEN) {
        if (s->pcb) {
            sk_detach(s->pcb);
            tcp_close(s->pcb);    /* never fails for listen pcbs */
            s->pcb = NULL;
        }
        while (!cz_list_empty(&s->accq)) {
            cz_sock_t *c = CZ_CONTAINER_OF(s->accq.next, cz_sock_t, accnode);
            cz_list_del(&c->accnode);
            c->parent = NULL;
            c->closed = true;
            sk_close_conn(c, true);
            sk_free(c);
        }
        s->nacc = 0;
    } else {
        sk_close_conn(s, abort);
    }
    net_kick();
    sk_wake(s);
    if (s->users == 0)
        sk_free(s);
    return 0;
}

int cz_sock_close(cz_sock_t *s) { return sk_close(s, false); }
int cz_sock_abort(cz_sock_t *s) { return sk_close(s, true); }

int cz_sock_shutdown(cz_sock_t *s)
{
    if (!s || s->kind != SK_CONN || s->closed)
        return -CZ_EINVAL;
    if (s->shut_wr)
        return 0;
    if (!s->pcb)
        return s->err ? s->err : -CZ_ECLOSED;
    err_t e = tcp_shutdown(s->pcb, 0, 1);
    if (e != ERR_OK)
        return net_err(e);
    s->shut_wr = true;
    net_kick();
    return 0;
}

int cz_sock_peer(cz_sock_t *s, u32 *ip_be, u16 *port)
{
    if (!s || s->closed)
        return -CZ_EINVAL;
    if (ip_be)
        *ip_be = s->rip.family == 4 ? s->rip.v4 : 0;
    if (port)
        *port = s->rport;
    return 0;
}

int cz_sock_peer_ip(cz_sock_t *s, cz_ipaddr_t *ip, u16 *port)
{
    if (!s || s->closed)
        return -CZ_EINVAL;
    if (ip)
        *ip = s->rip;
    if (port)
        *port = s->rport;
    return 0;
}

int cz_sock_local_ip(cz_sock_t *s, cz_ipaddr_t *ip, u16 *port)
{
    if (!s || s->closed)
        return -CZ_EINVAL;
    if (ip)
        *ip = s->lip;
    if (port)
        *port = s->lport;
    return 0;
}

int cz_sock_local(cz_sock_t *s, u32 *ip_be, u16 *port)
{
    if (!s || s->closed)
        return -CZ_EINVAL;
    if (ip_be)
        *ip_be = s->lip.family == 4 ? s->lip.v4 : 0;
    if (port)
        *port = s->lport;
    return 0;
}

size_t cz_sock_avail(cz_sock_t *s)
{
    return (s && !s->closed) ? s->rx_len : 0;
}

int cz_sock_set_nodelay(cz_sock_t *s, bool nodelay)
{
    if (!s || s->closed || s->kind != SK_CONN)
        return -CZ_EINVAL;
    if (!s->pcb)
        return s->err ? s->err : -CZ_ECLOSED;
    if (nodelay)
        tcp_nagle_disable(s->pcb);
    else
        tcp_nagle_enable(s->pcb);
    return 0;
}

int cz_sock_set_keepalive(cz_sock_t *s, int idle_s)
{
    if (!s || s->closed || s->kind != SK_CONN || idle_s < 0)
        return -CZ_EINVAL;
    if (!s->pcb)
        return s->err ? s->err : -CZ_ECLOSED;
    if (idle_s == 0) {
        ip_reset_option(s->pcb, SOF_KEEPALIVE);
        return 0;
    }
    s->pcb->keep_idle = (u32_t)idle_s * 1000;
    s->pcb->keep_intvl = 10000;
    s->pcb->keep_cnt = 6;
    ip_set_option(s->pcb, SOF_KEEPALIVE);
    return 0;
}

void cz_sock_set_notify(cz_sock_t *s, cz_sem_t *sem)
{
    cz_sock_set_notify_bits(s, sem, NULL, 0);
}

void cz_sock_set_notify_bits(cz_sock_t *s, cz_sem_t *sem, u32 *ready, u32 bits)
{
    if (!s) return;
    s->notify = sem;
    s->ready = ready;
    s->bits = bits;
}

/* ---- netstat ------------------------------------------------------------- */
static const char *const tcp_states[] = {
    "CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED", "FIN_WAIT_1",
    "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT",
};

/* "address:port", right-aligned as long as it fits the column */
static void ep_str(const ip_addr_t *ip, const char *port, char *out, size_t n)
{
    char a[CZ_IPADDR_STRLEN];
    if (IP_GET_TYPE(ip) == IPADDR_TYPE_ANY) {
        strcpy(a, "*");
    } else {
        cz_ipaddr_t x = net_from_ip(ip);
        cz_ipaddr_to_str(&x, a);
    }
    if (IP_IS_V6_VAL(*ip) && IP_GET_TYPE(ip) != IPADDR_TYPE_ANY)
        snprintf(out, n, "[%s]:%s", a, port);
    else
        snprintf(out, n, "%15s:%-5s", a, port);
}

static void pcb_line(cz_tty_t *tty, struct tcp_pcb *p, enum tcp_state st, const char *extra)
{
    char l[CZ_IPADDR_STRLEN + 10], r[CZ_IPADDR_STRLEN + 10], lp[8], rp[8];
    snprintf(lp, sizeof(lp), "%u", p->local_port);
    snprintf(rp, sizeof(rp), "%u", p->remote_port);
    ep_str(&p->local_ip, lp, l, sizeof(l));
    ep_str(&p->remote_ip, rp, r, sizeof(r));
    cz_tty_printf(tty, "tcp  %21s %21s %-11s %s\n", l, r, tcp_states[st < 11 ? st : 0], extra);
}

void net_sock_dump(cz_tty_t *tty)
{
    cz_tty_printf(tty, "proto local                 remote                state\n");
    for (struct tcp_pcb_listen *p = tcp_listen_pcbs.listen_pcbs; p; p = p->next) {
        char l[CZ_IPADDR_STRLEN + 10], lp[8];
        snprintf(lp, sizeof(lp), "%u", p->local_port);
        ep_str(&p->local_ip, lp, l, sizeof(l));
        cz_tty_printf(tty, "tcp  %21s %15s:%-5s %-11s\n", l, "*", "*", "LISTEN");
    }
    for (struct tcp_pcb *p = tcp_active_pcbs; p; p = p->next) {
        char extra[48] = "";
        cz_sock_t *s = p->callback_arg;
        if (s && s->pcb == p)
            snprintf(extra, sizeof(extra), "rx %llu tx %llu", (unsigned long long)s->rx_bytes,
                     (unsigned long long)s->tx_bytes);
        pcb_line(tty, p, p->state, extra);
    }
    for (struct tcp_pcb *p = tcp_tw_pcbs; p; p = p->next)
        pcb_line(tty, p, TIME_WAIT, "");
}
