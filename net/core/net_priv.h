/* net/core internals shared between the files of the module. */
#pragma once
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/net.h>
#include "net_util.h"
#include "net_addr.h"

#include "lwip/opt.h"
#include "lwip/err.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"

#define NET_TAG "net"

enum { NET_IID_STABLE = 0, NET_IID_RANDOM, NET_IID_MAC };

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
    /* IPv6 (net_ip6.c) */
    bool           ip6_on;        /* net.ipv6 when the link came up */
    bool           ip6_dup;       /* a duplicate address to replace */
    u8             ip6_mode;      /* NET_IID_* */
    u8             ip6_dad;       /* duplicates so far: part of the identifier */
    u8             ip6_valid;     /* bit per usable address slot */
    volatile bool  mcast_dirty;   /* the driver's multicast filter is out of date */
} net_if_t;

/* net_core.c */
void      net_ensure(void);              /* lazily init lwIP + net thread */
void      net_kick(void);                /* wake the net thread [IRQ-safe] */
int       net_err(err_t e);              /* lwIP err_t -> -CZ_E* */
net_if_t *net_if_first(void);
net_if_t *net_if_default(void);
extern cz_waitq_t net_ip_wq;             /* woken on any address change */

/* net_dns.c */
/* family 0 = both, 4, 6; at most 2 results, in the order to try them */
int  net_dns_lookup_all(const char *host, int family, cz_ipaddr_t out[2], int timeout_ms);
bool net_dns_busy(void);                 /* lookups in flight */
void net_sntp_poll(void);                /* net thread: deferred SNTP work */
void net_sntp_auto_start(void);          /* first lease: background sync */

/* net_ip6.c */
cz_ipaddr_t net_from_ip(const ip_addr_t *ip);
int  net_to_ip(const cz_ipaddr_t *a, ip_addr_t *ip);
void net_ip6_ifinit(net_if_t *ni);
void net_ip6_link_prepare(net_if_t *ni);
void net_ip6_link_up(net_if_t *ni);
void net_ip6_release(net_if_t *ni);
bool net_ip6_status(net_if_t *ni);
int  net_ip6_timers(void);
void net_ip6_result(bool good);          /* a connection over IPv6 worked / did not */
bool net_ip6_routable(struct netif *n);  /* has more than a link-local address */
bool net_ip6_is_local(const ip6_addr_t *a);
u32  net_ip6_refused(void);
void net_get_srcs(net_srcs_t *s);
void net_dns_refresh(void);
void net_mcast_ifinit(net_if_t *ni);
void net_mcast_sync(net_if_t *ni);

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
