/* net/core internals shared between the files of the module. */
#pragma once
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/net.h>
#include "net_util.h"

#include "lwip/opt.h"
#include "lwip/err.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"

#define NET_TAG "net"

/* One registered link-layer device (WiFi / PV). */
typedef struct net_if {
    struct netif   nif;
    cz_netdev_t   *dev;
    struct net_if *next;
    volatile i8    link_req;      /* -1 nothing pending, else wanted state */
    bool           link;          /* state applied to lwIP */
    bool           dhcp_on;
    bool           static_ip;     /* cz_net_set_static: no DHCP */
    u64            link_down_ms;  /* when the link went down (DHCP grace) */
    u32            last_ip;
    u64            rx_frames, tx_frames, rx_dropped, tx_dropped;
} net_if_t;

/* net_core.c */
void      net_ensure(void);              /* lazily init lwIP + net thread */
void      net_kick(void);                /* wake the net thread [IRQ-safe] */
int       net_err(err_t e);              /* lwIP err_t -> -CZ_E* */
net_if_t *net_if_first(void);
net_if_t *net_if_default(void);
extern cz_waitq_t net_ip_wq;             /* woken on any address change */

/* net_dns.c */
int  net_dns_lookup(const char *host, ip_addr_t *out, int timeout_ms);
bool net_dns_busy(void);                 /* lookups in flight */
void net_sntp_poll(void);                /* net thread: deferred SNTP work */
void net_sntp_auto_start(void);          /* first lease: background sync */

/* net_mdns.c */
void net_mdns_add_netif(struct netif *nif, const char *hostname);

/* net_sock.c / net_udp.c: counters */
int  net_sock_count(void);
int  net_udp_count(void);
struct cz_tty;
void net_sock_dump(struct cz_tty *tty);

/* milliseconds left until deadline (u64 ms), -1 when timeout_ms < 0 */
static inline int net_left(u64 deadline, int timeout_ms)
{
    if (timeout_ms < 0)
        return -1;
    u64 now = cz_time_ms();
    return now >= deadline ? 0 : (int)(deadline - now);
}
