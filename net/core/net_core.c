/* net/core: lwIP port, the "net" thread, netdev registry, link handling.
 *
 * Threading model
 *   lwIP runs with NO_SYS=1. Because the kernel is cooperative, any thread may
 *   call the raw API as long as nothing blocks *inside* lwIP. To guarantee
 *   that, driver TX never happens inside lwIP: the netif linkoutput copies the
 *   frame into the TX queue, which the net thread drains (dev->tx may block,
 *   e.g. on SDIO). RX frames are queued by cz_netdev_rx() and fed to lwIP by
 *   the net thread. The net thread sleeps until the next lwIP timeout or a
 *   kick (RX, TX, link change, socket API call); with no link up and no TCP
 *   connection pending it sleeps indefinitely (no periodic wakeups).        */
#include "net_priv.h"
#include <cz/board.h>
#include <cz/services.h>
#include <cz/soc.h>
#include <stdio.h>
#include <string.h>

#include "lwip/init.h"
#include "lwip/timeouts.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/igmp.h"
#include "lwip/dns.h"
#include "lwip/stats.h"
#include "lwip/memp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/prot/dhcp.h"
#include "lwip/apps/sntp.h"
#include "netif/ethernet.h"

#pragma weak cz_hwrng_read

#define RXQ_LEN        256
#define TXQ_LEN        128
#define IRQ_SLOTS      16
#define IRQ_FRAME_MAX  1536
#define RX_BATCH       64
#define DHCP_GRACE_MS  30000   /* keep the lease this long after a link loss */
#define IDLE_AFTER_MS  3000    /* no traffic / API calls for this long = idle */
#define IDLE_TIMER_MS  10000   /* lwIP timer period while idle (battery) */

typedef struct { net_if_t *ni; struct pbuf *p; } qent_t;

static bool         inited;
static cz_thread_t *net_thread;
static cz_waitq_t   net_wq;
static volatile bool kicked;
static u64          net_wakeups;
static volatile u64 last_activity_ms;
static net_if_t    *ifs;
static char         hostname[32];
cz_waitq_t          net_ip_wq;

static qent_t rxq[RXQ_LEN];
static u32    rxq_head, rxq_tail;
static qent_t txq[TXQ_LEN];
static u32    txq_head, txq_tail;

static struct {
    net_if_t *ni;
    u32       len;
    u8        data[IRQ_FRAME_MAX];
} irq_ring[IRQ_SLOTS];
static volatile u32 irq_head, irq_tail;
static u32 irq_drops;

/* ------------------------------------------------------------------------- */
/* port glue required by lwIP                                                */
/* ------------------------------------------------------------------------- */
u32_t sys_now(void) { return (u32_t)cz_time_ms(); }

void cz_net_diag(const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(buf) - 1)
        n = sizeof(buf) - 1;
    if (n > 0)
        cz_console_write(buf, (size_t)n);
}

void cz_net_assert(const char *msg, const char *file, int line)
{
    cz_panic("lwIP assertion \"%s\" failed at %s:%d", msg, file, line);
}

void cz_net_assert_thread(void)
{
    if (CZ_UNLIKELY(cz_in_irq()))
        cz_panic("lwIP called from IRQ context");
}

static u64 rnd_state;
u32 cz_net_rand(void)
{
    if (CZ_UNLIKELY(!rnd_state)) {
        u64 seed = 0;
        if (cz_hwrng_read)
            cz_hwrng_read(&seed, sizeof(seed));
        seed ^= cz_time_us() * 0x9E3779B97F4A7C15ULL;
        seed ^= (u64)(uintptr_t)&seed;
        rnd_state = seed ? seed : 0x2545F4914F6CDD1DULL;
    }
    /* xorshift64*, with a little timing jitter mixed in */
    u64 x = rnd_state ^ (cz_time_us() & 0xff);
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    if (!x)
        x = 0x2545F4914F6CDD1DULL;
    rnd_state = x;
    return (u32)((x * 0x2545F4914F6CDD1DULL) >> 32);
}

int net_err(err_t e)
{
    switch (e) {
    case ERR_OK:         return 0;
    case ERR_MEM:        return -CZ_ENOMEM;
    case ERR_BUF:        return -CZ_ENOMEM;
    case ERR_TIMEOUT:    return -CZ_ETIMEDOUT;
    case ERR_RTE:        return -CZ_EHOSTUNREACH;
    case ERR_INPROGRESS: return -CZ_EAGAIN;
    case ERR_VAL:        return -CZ_EINVAL;
    case ERR_WOULDBLOCK: return -CZ_EAGAIN;
    case ERR_USE:        return -CZ_EBUSY;
    case ERR_ALREADY:    return -CZ_EBUSY;
    case ERR_ISCONN:     return -CZ_EEXIST;
    case ERR_CONN:       return -CZ_ENOTCONN;
    case ERR_IF:         return -CZ_EIO;
    case ERR_ABRT:       return -CZ_ETIMEDOUT;   /* lwIP aborts on RTO / keepalive */
    case ERR_RST:        return -CZ_ECONNRESET;
    case ERR_CLSD:       return -CZ_ECLOSED;
    case ERR_ARG:        return -CZ_EINVAL;
    default:             return -CZ_EIO;
    }
}

/* ------------------------------------------------------------------------- */
/* wakeups                                                                    */
/* ------------------------------------------------------------------------- */
void net_kick(void)
{
    kicked = true;
    last_activity_ms = cz_time_ms();
    if (net_thread)
        cz_waitq_wake_one(&net_wq);
}

/* ------------------------------------------------------------------------- */
/* netif glue                                                                 */
/* ------------------------------------------------------------------------- */
static err_t ni_linkoutput(struct netif *nif, struct pbuf *p)
{
    net_if_t *ni = nif->state;
    if (!ni->link) {
        ni->tx_dropped++;
        LINK_STATS_INC(link.drop);
        return ERR_IF;
    }
    if (txq_head - txq_tail >= TXQ_LEN) {
        ni->tx_dropped++;
        LINK_STATS_INC(link.drop);
        return ERR_MEM;
    }
    /* copy: the driver may block in dev->tx and lwIP must not wait for it */
    struct pbuf *q = pbuf_clone(PBUF_RAW, PBUF_RAM, p);
    if (!q) {
        ni->tx_dropped++;
        LINK_STATS_INC(link.memerr);
        return ERR_MEM;
    }
    txq[txq_head % TXQ_LEN] = (qent_t){ ni, q };
    txq_head++;
    LINK_STATS_INC(link.xmit);
    net_kick();
    return ERR_OK;
}

/* Default route: an interface with link and an address, a wired one before
 * WiFi (registration order otherwise), one with IPv4 before one with IPv6 only.
 * Without any, keep the current one. */
static void pick_default(void)
{
    net_if_t *best = NULL;
    int score = 0;
    for (net_if_t *ni = ifs; ni; ni = ni->next) {
        bool v4 = !ip4_addr_isany_val(*netif_ip4_addr(&ni->nif)), v6 = net_ip6_routable(&ni->nif);
        if (!ni->link || (!v4 && !v6))
            continue;
        int s = v4 * 4 + ni->dev->wired * 2 + v6 * 1;
        if (s > score) {
            best = ni;
            score = s;
        }
    }
    if (best && netif_default != &best->nif) {
        netif_set_default(&best->nif);
        CZ_LOGI(NET_TAG, "default route via %s", best->dev->name);
    }
}

static void ni_status_cb(struct netif *nif)
{
    net_if_t *ni = nif->state;
    if (net_ip6_status(ni)) {
        if (net_ip6_routable(nif) && ip4_addr_isany_val(*netif_ip4_addr(nif)))
            net_sntp_auto_start();
        pick_default();
        cz_waitq_wake_all(&net_ip_wq);
    }
    u32 ipnow = ip4_addr_get_u32(netif_ip4_addr(nif));
    if (ipnow == ni->last_ip)
        return;
    ni->last_ip = ipnow;
    if (ipnow) {
        char ip[16], gw[16], mask[16];
        cz_ip_to_str(ip4_addr_get_u32(netif_ip4_addr(nif)), ip);
        cz_ip_to_str(ip4_addr_get_u32(netif_ip4_netmask(nif)), mask);
        cz_ip_to_str(ip4_addr_get_u32(netif_ip4_gw(nif)), gw);
        CZ_LOGI(NET_TAG, "%s: ip %s mask %s gw %s", ni->dev->name, ip, mask, gw);
        if (ni->dhcp_on)
            net_sntp_auto_start();
    } else {
        CZ_LOGI(NET_TAG, "%s: address released", ni->dev->name);
    }
    pick_default();
    net_dns_refresh();
    cz_waitq_wake_all(&net_ip_wq);
}

static err_t ni_init(struct netif *nif)
{
    net_if_t *ni = nif->state;
    cz_netdev_t *dev = ni->dev;
    nif->hwaddr_len = ETH_HWADDR_LEN;
    memcpy(nif->hwaddr, dev->mac, ETH_HWADDR_LEN);
    nif->mtu = dev->mtu ? dev->mtu : 1500;
    nif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    nif->output = etharp_output;
    nif->linkoutput = ni_linkoutput;
    const char *n = dev->name ? dev->name : "en";
    nif->name[0] = n[0] ? n[0] : 'e';
    nif->name[1] = (n[0] && n[1]) ? n[1] : 'n';
    netif_set_hostname(nif, hostname);
    net_ip6_ifinit(ni);
    net_mcast_ifinit(ni);
    return ERR_OK;
}

net_if_t *net_if_first(void) { return ifs; }

net_if_t *net_if_default(void)
{
    for (net_if_t *ni = ifs; ni; ni = ni->next)
        if (netif_default == &ni->nif)
            return ni;
    return ifs;
}

int cz_netdev_register(cz_netdev_t *dev)
{
    if (!dev || !dev->tx)
        return -CZ_EINVAL;
    net_ensure();
    if (dev->stack_priv)
        return -CZ_EEXIST;
    net_if_t *ni = cz_calloc(1, sizeof(*ni));
    if (!ni)
        return -CZ_ENOMEM;
    ni->dev = dev;
    ni->link_req = -1;
    if (!netif_add(&ni->nif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, ni, ni_init, ethernet_input)) {
        cz_free(ni);
        return -CZ_ENOMEM;
    }
    netif_set_status_callback(&ni->nif, ni_status_cb);
    netif_set_up(&ni->nif);
    net_mdns_add_netif(&ni->nif, hostname);
    if (!ifs)
        netif_set_default(&ni->nif);
    net_if_t **pp = &ifs;
    while (*pp)
        pp = &(*pp)->next;
    *pp = ni;
    dev->stack_priv = ni;
    if (ni == ifs) {
        /* optional static configuration from the settings store */
        u32 sip, smask = 0x00ffffff, sgw = 0, sdns = 0;
        const char *v = cz_setting_get("net.ip", NULL);
        if (v && cz_ip_from_str(v, &sip) == 0 && sip) {
            cz_ip_from_str(cz_setting_get("net.netmask", "255.255.255.0"), &smask);
            cz_ip_from_str(cz_setting_get("net.gateway", ""), &sgw);
            cz_ip_from_str(cz_setting_get("net.dns", ""), &sdns);
            cz_net_set_static(dev->name, sip, smask, sgw, sdns);
        }
    }
    CZ_LOGI(NET_TAG, "%s registered, mac %02x:%02x:%02x:%02x:%02x:%02x mtu %u", dev->name,
            dev->mac[0], dev->mac[1], dev->mac[2], dev->mac[3], dev->mac[4], dev->mac[5],
            ni->nif.mtu);
    return 0;
}

void cz_netdev_link(cz_netdev_t *dev, bool up)
{
    if (!dev || !dev->stack_priv)
        return;
    net_if_t *ni = dev->stack_priv;
    ni->link_req = up ? 1 : 0;
    net_kick();
}

void cz_netdev_rx(cz_netdev_t *dev, const void *frame, size_t len)
{
    if (!dev || !dev->stack_priv || !frame)
        return;
    if (cz_in_irq()) {
        cz_netdev_rx_irq(dev, frame, len);
        return;
    }
    net_if_t *ni = dev->stack_priv;
    if (len < 14 || len > 0xFFFF || rxq_head - rxq_tail >= RXQ_LEN) {
        ni->rx_dropped++;
        LINK_STATS_INC(link.drop);
        return;
    }
    struct pbuf *p = NULL;
    if (len <= PBUF_POOL_BUFSIZE)
        p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
    if (!p)
        p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_RAM);
    if (!p) {
        ni->rx_dropped++;
        LINK_STATS_INC(link.memerr);
        return;
    }
    pbuf_take(p, frame, (u16_t)len);
    rxq[rxq_head % RXQ_LEN] = (qent_t){ ni, p };
    rxq_head++;
    net_kick();
}

void cz_netdev_rx_irq(cz_netdev_t *dev, const void *frame, size_t len)
{
    if (!dev || !dev->stack_priv || !frame)
        return;
    cz_irqflags_t f = cz_irq_save();
    u32 h = irq_head;
    if (len < 14 || len > IRQ_FRAME_MAX || h - irq_tail >= IRQ_SLOTS) {
        irq_drops++;
        cz_irq_restore(f);
        return;
    }
    irq_ring[h % IRQ_SLOTS].ni = dev->stack_priv;
    irq_ring[h % IRQ_SLOTS].len = (u32)len;
    memcpy(irq_ring[h % IRQ_SLOTS].data, frame, len);
    __asm__ volatile("" ::: "memory");
    irq_head = h + 1;
    cz_irq_restore(f);
    net_kick();
}

/* ------------------------------------------------------------------------- */
/* the net thread                                                             */
/* ------------------------------------------------------------------------- */
static void apply_link(net_if_t *ni)
{
    i8 req = ni->link_req;
    if (req < 0)
        return;
    ni->link_req = -1;
    bool up = req > 0;
    if (up == ni->link)
        return;
    ni->link = up;
    if (up) {
        CZ_LOGI(NET_TAG, "%s: link up", ni->dev->name);
        ni->link_down_ms = 0;
        net_ip6_link_prepare(ni);
        netif_set_link_up(&ni->nif);       /* re-requests an existing lease */
        net_ip6_link_up(ni);
        if (!ni->dhcp_on && !ni->static_ip) {
            ni->dhcp_on = dhcp_start(&ni->nif) == ERR_OK;
            if (!ni->dhcp_on)
                CZ_LOGE(NET_TAG, "%s: dhcp_start failed", ni->dev->name);
        }
    } else {
        CZ_LOGI(NET_TAG, "%s: link down", ni->dev->name);
        netif_set_link_down(&ni->nif);
        pick_default();
        ni->link_down_ms = cz_time_ms();
        if (!ni->link_down_ms)
            ni->link_down_ms = 1;
    }
}

static bool loop_pending(void)
{
    struct netif *n;
    NETIF_FOREACH(n) {
        if (n->loop_first)
            return true;
    }
    return false;
}

static bool any_link_up(void)
{
    for (net_if_t *ni = ifs; ni; ni = ni->next)
        if (ni->link)
            return true;
    return false;
}

/* Run lwIP timers only when they can matter: an interface is up, or TCP
 * connections (e.g. over loopback) need retransmission / TIME_WAIT. */
static bool timers_needed(void)
{
    return any_link_up() || tcp_active_pcbs || tcp_tw_pcbs;
}

/* Idle link: no TCP state, address settled, no DNS/SNTP in flight and no
 * activity for a while. Coalesce housekeeping into IDLE_TIMER_MS unless
 * IGMP is counting down to a membership report in 100 ms ticks. */
static bool link_idle(void)
{
    if (tcp_active_pcbs || tcp_tw_pcbs || sntp_enabled() || net_dns_busy())
        return false;
    if (cz_time_ms() - last_activity_ms < IDLE_AFTER_MS)
        return false;
    for (net_if_t *ni = ifs; ni; ni = ni->next) {
        if (ni->link) {
            for (struct igmp_group *g = netif_igmp_data(&ni->nif); g; g = g->next)
                if (g->timer) return false;
        }
        if (!ni->link || ni->static_ip)
            continue;
        struct dhcp *d = netif_dhcp_data(&ni->nif);
        if (!d || d->state != DHCP_STATE_BOUND)
            return false;
    }
    return true;
}

static bool irq_drain(void)
{
    bool did = false;
    while (irq_tail != irq_head) {
        u32 t = irq_tail;
        net_if_t *ni = irq_ring[t % IRQ_SLOTS].ni;
        u32 len = irq_ring[t % IRQ_SLOTS].len;
        struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
        if (!p)
            p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_RAM);
        if (p && rxq_head - rxq_tail < RXQ_LEN) {
            pbuf_take(p, irq_ring[t % IRQ_SLOTS].data, (u16_t)len);
            rxq[rxq_head % RXQ_LEN] = (qent_t){ ni, p };
            rxq_head++;
        } else {
            if (p)
                pbuf_free(p);
            ni->rx_dropped++;
        }
        __asm__ volatile("" ::: "memory");
        irq_tail = t + 1;
        did = true;
    }
    return did;
}

static void tx_drain(void)
{
    while (txq_tail != txq_head) {
        qent_t e = txq[txq_tail % TXQ_LEN];
        txq_tail++;
        int r = e.ni->link ? e.ni->dev->tx(e.ni->dev, e.p->payload, e.p->tot_len) : -CZ_EIO;
        if (r < 0)
            e.ni->tx_dropped++;
        else
            e.ni->tx_frames++;
        pbuf_free(e.p);
    }
}

static int dhcp_grace(void)
{
    int next = -1;
    u64 now = cz_time_ms();
    for (net_if_t *ni = ifs; ni; ni = ni->next) {
        if (ni->link || !ni->link_down_ms)
            continue;
        u64 due = ni->link_down_ms + DHCP_GRACE_MS;
        if (now >= due) {
            ni->link_down_ms = 0;
            net_ip6_release(ni);
            if (!ni->dhcp_on)
                continue;
            CZ_LOGI(NET_TAG, "%s: link down for %ds, releasing address", ni->dev->name,
                    DHCP_GRACE_MS / 1000);
            dhcp_release_and_stop(&ni->nif);
            etharp_cleanup_netif(&ni->nif);
            ni->dhcp_on = false;
        } else {
            int left = (int)(due - now);
            if (next < 0 || left < next)
                next = left;
        }
    }
    return next;
}

static void net_thread_fn(void *arg)
{
    (void)arg;
    for (;;) {
        kicked = false;
        irq_drain();
        int due = any_link_up() ? net_ip6_timers() : -1;   /* first: before anything new starts */
        for (net_if_t *ni = ifs; ni; ni = ni->next)
            apply_link(ni);
        for (int n = 0; n < RX_BATCH && rxq_tail != rxq_head; n++) {
            qent_t e = rxq[rxq_tail % RXQ_LEN];
            rxq_tail++;
            e.ni->rx_frames++;
            LINK_STATS_INC(link.recv);
            const u8 *et = (const u8 *)e.p->payload + 12;
            if (et[0] == 0x86 && et[1] == 0xdd && !e.ni->ip6_on)
                pbuf_free(e.p);              /* net.ipv6=0 */
            else if (e.ni->nif.input(e.p, &e.ni->nif) != ERR_OK)
                pbuf_free(e.p);
        }
        for (int n = 0; n < 16 && loop_pending(); n++)
            netif_poll_all();
        if (timers_needed())
            sys_check_timeouts();
        for (net_if_t *ni = ifs; ni; ni = ni->next)
            net_mcast_sync(ni);
        tx_drain();          /* may block in the driver: outside of lwIP */
        net_sntp_poll();     /* may block (RTC on I2C): outside of lwIP */
        int grace = dhcp_grace();

        if (rxq_tail != rxq_head || irq_tail != irq_head || loop_pending() || txq_tail != txq_head) {
            cz_yield();
            continue;
        }
        if (any_link_up())
            due = net_ip6_timers();          /* what the packets above started */
        int wait = -1;
        if (timers_needed()) {
            u32 t = sys_timeouts_sleeptime();
            if (t != SYS_TIMEOUTS_SLEEPTIME_INFINITE)
                wait = t > 0x7fffffff ? 0x7fffffff : (int)t;
        }
        if (wait >= 0 && wait < IDLE_TIMER_MS && link_idle())
            wait = IDLE_TIMER_MS;
        if (due >= 0 && (wait < 0 || due < wait))
            wait = due;
        if (grace >= 0 && (wait < 0 || grace < wait))
            wait = grace;
        if (wait == 0)
            wait = 1;
        /* sleep unless kicked since the top of the loop (IRQs masked so a
         * kick from an interrupt cannot slip in between check and wait) */
        cz_irqflags_t f = cz_irq_save();
        if (!kicked)
            cz_waitq_wait(&net_wq, wait);
        cz_irq_restore(f);
        net_wakeups++;
    }
}

void net_ensure(void)
{
    if (inited)
        return;
    inited = true;
    cz_waitq_init(&net_wq);
    cz_waitq_init(&net_ip_wq);
    const char *hn = cz_setting_get("net.hostname", "cardputer");
    strlcpy(hostname, hn && *hn ? hn : "cardputer", sizeof(hostname));
    lwip_init();
    struct netif *lo;
    NETIF_FOREACH(lo)
        lo->rs_count = 0;                    /* no router on the loopback interface */
    net_thread = cz_thread_create("net", net_thread_fn, NULL, 32 * 1024, CZ_PRIO_NORMAL);
    if (!net_thread)
        cz_panic("net: cannot create thread");
    CZ_LOGI(NET_TAG, "lwIP %s ready (loopback 127.0.0.1)", LWIP_VERSION_STRING);
}

static int net_init(void)
{
    net_ensure();
    return 0;
}
CZ_INIT(net_init, CZ_INIT_NET);

/* ------------------------------------------------------------------------- */
/* information                                                                */
/* ------------------------------------------------------------------------- */
int cz_net_info(cz_netinfo_t *info)
{
    if (!info)
        return -CZ_EINVAL;
    memset(info, 0, sizeof(*info));
    net_ensure();
    net_if_t *ni = net_if_default();
    if (!ni)
        return -CZ_ENODEV;
    info->up = ni->link;
    info->ip = ip4_addr_get_u32(netif_ip4_addr(&ni->nif));
    info->netmask = ip4_addr_get_u32(netif_ip4_netmask(&ni->nif));
    info->gw = ip4_addr_get_u32(netif_ip4_gw(&ni->nif));
    info->has_ip = info->ip != 0;
    const ip_addr_t *d = dns_getserver(0);
    info->dns = d && IP_IS_V4(d) ? ip4_addr_get_u32(ip_2_ip4(d)) : 0;
    memcpy(info->mac, ni->dev->mac, 6);
    info->rx_packets = ni->rx_frames;
    info->tx_packets = ni->tx_frames;
    info->wired = ni->dev->wired;
    return 0;
}

static net_if_t *find_if(const char *name)
{
    if (!name)
        return net_if_default();
    for (net_if_t *ni = ifs; ni; ni = ni->next)
        if (ni->dev->name && !strcmp(ni->dev->name, name))
            return ni;
    return NULL;
}

int cz_net_set_static(const char *ifname, u32 ip_be, u32 netmask_be, u32 gw_be, u32 dns_be)
{
    net_ensure();
    net_if_t *ni = find_if(ifname);
    if (!ni)
        return -CZ_ENODEV;
    if (ni->dhcp_on) {
        dhcp_release_and_stop(&ni->nif);
        ni->dhcp_on = false;
    }
    ip4_addr_t ip, mask, gw;
    ip4_addr_set_u32(&ip, ip_be);
    ip4_addr_set_u32(&mask, ip_be ? netmask_be : 0);
    ip4_addr_set_u32(&gw, ip_be ? gw_be : 0);
    netif_set_addr(&ni->nif, &ip, &mask, &gw);
    ni->static_ip = ip_be != 0;
    if (dns_be) {
        ip_addr_t d;
        ip_addr_set_ip4_u32_val(d, dns_be);
        dns_setserver(0, &d);
        net_dns_refresh();
    }
    if (!ni->static_ip && ni->link)
        ni->dhcp_on = dhcp_start(&ni->nif) == ERR_OK;
    net_kick();
    return 0;
}

int cz_net_wait_ip(int timeout_ms)
{
    net_ensure();
    return cz_wait_event(&net_ip_wq,
                         net_if_default() && !ip4_addr_isany_val(*netif_ip4_addr(&net_if_default()->nif)),
                         timeout_ms);
}

int cz_net_wait_any(int timeout_ms)
{
    net_ensure();
    return cz_wait_event(&net_ip_wq,
                         net_if_default() && (!ip4_addr_isany_val(*netif_ip4_addr(&net_if_default()->nif)) ||
                                              net_ip6_routable(&net_if_default()->nif)),
                         timeout_ms);
}

int cz_net_stats(cz_net_stats_t *st)
{
    if (!st)
        return -CZ_EINVAL;
    memset(st, 0, sizeof(*st));
    net_ensure();
    st->tcp_socks = net_sock_count();
    st->udp_socks = net_udp_count();
    for (struct tcp_pcb *p = tcp_active_pcbs; p; p = p->next)
        st->tcp_pcbs_active++;
    for (struct tcp_pcb_listen *p = tcp_listen_pcbs.listen_pcbs; p; p = p->next)
        st->tcp_pcbs_listen++;
    for (struct tcp_pcb *p = tcp_tw_pcbs; p; p = p->next)
        st->tcp_pcbs_timewait++;
#if MEMP_STATS
    st->pbuf_pool_used = lwip_stats.memp[MEMP_PBUF_POOL]->used;
    st->pbuf_pool_avail = lwip_stats.memp[MEMP_PBUF_POOL]->avail;
#endif
#if MEM_STATS
    st->mem_used = (u32)lwip_stats.mem.used;
#endif
    for (net_if_t *ni = ifs; ni; ni = ni->next) {
        st->rx_frames += ni->rx_frames;
        st->tx_frames += ni->tx_frames;
        st->rx_dropped += ni->rx_dropped;
        st->tx_dropped += ni->tx_dropped;
    }
    st->rx_dropped += irq_drops;
    st->net_wakeups = net_wakeups;
    return 0;
}

/* Would a packet to ip come back to this device?  (loopback, "any", an address
 * of any interface, also spelt as an IPv4-mapped IPv6 address) */
bool cz_net_is_own(const cz_ipaddr_t *ip)
{
    static const u8 zero[16], mapped[12] = { [10] = 0xff, [11] = 0xff };
    u32 v4 = ip->v4;
    if (ip->family == 6) {
        if (memcmp(ip->v6, mapped, 12) && memcmp(ip->v6, zero, 12)) {
            struct netif *n;
            NETIF_FOREACH(n)
                for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++)
                    if (!ip6_addr_isinvalid(netif_ip6_addr_state(n, i)) &&
                        !memcmp(netif_ip6_addr(n, i)->addr, ip->v6, 16))
                        return true;
            return false;
        }
        memcpy(&v4, ip->v6 + 12, 4);         /* mapped, compatible, :: and ::1 */
        if (!memcmp(ip->v6, zero, 12) && lwip_ntohl(v4) <= 1)
            return true;
    } else if (ip->family != 4) {
        return true;
    }
    u8 top = (u8)v4;                         /* network byte order */
    if (top == 127 || top == 0)
        return true;
    struct netif *n;
    NETIF_FOREACH(n)
        if (ip4_addr_get_u32(netif_ip4_addr(n)) == v4)
            return true;
    return false;
}
