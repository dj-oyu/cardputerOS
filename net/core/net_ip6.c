/* IPv6: interface identifiers, link changes, DNS servers from the router,
 * on-demand protocol timers, multicast filter, inbound policy.
 *
 * lwIP does the protocol work (nd6, SLAAC, MLD, DHCPv6).  This file decides
 * when it runs and with which addresses:
 *  - setting net.ipv6 (1), read when a link comes up;
 *  - net.ipv6_id: "stable" (default, RFC 7217: a hash of the prefix, the MAC
 *    and a secret in /sd/system/ipv6.key, so another identifier in every
 *    network), "random" (new at every link up) or "mac" (EUI-64);
 *  - net.ipv6_inbound (0): TCP connections from outside the local network.
 *
 * Power: the 100 ms timers (IGMP, MLD), the 1 s ones (ND6, reassembly) and the
 * 500 ms one (DHCPv6) are not in lwIP's cyclic table (our patch); the net
 * thread asks net_ip6_timers() what is due.  When nothing is being resolved or
 * probed, ND6 only counts lifetimes: the ticks missed while the thread slept
 * are caught up at the next wakeup.                                         */
#include "net_priv.h"
#include <cz/crypto.h>
#include <cz/services.h>
#include <cz/vfs.h>
#include <string.h>

#include "lwip/dhcp6.h"
#include "lwip/dns.h"
#include "lwip/ethip6.h"
#include "lwip/igmp.h"
#include "lwip/ip6_frag.h"
#include "lwip/mld6.h"
#include "lwip/nd6.h"
#include "lwip/priv/nd6_priv.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/prot/nd6.h"

#define KEY_PATH        "/sd/system/ipv6.key"
#define RECONFIRM_S     20      /* after a reconnect: addresses not advertised again go away */
#define DAD_RETRIES     3
#define DHCP6_TRIES     5       /* then wait for the next router advertisement */
#define CATCHUP_MAX     600     /* s; the thread wakes at least every 10 s while a link is up */
#define V6_BAD_MS       (10 * 60 * 1000)
#define V6_BAD_STRIKES  2
#define DNS6_MAX        4
#define MCAST_MAX       16

static bool router_on(struct netif *n);

static u8   secret[16], salt[16];
static bool have_secret;
static u32  refused;            /* inbound connections turned away */

u32 net_ip6_refused(void) { return refused; }

/* ---- conversions ---------------------------------------------------------- */
cz_ipaddr_t net_from_ip(const ip_addr_t *ip)
{
    cz_ipaddr_t a;
    memset(&a, 0, sizeof(a));
    if (!ip)
        return a;
    if (IP_IS_V6(ip)) {
        const ip6_addr_t *s = ip_2_ip6(ip);
        a.family = 6;
        memcpy(a.v6, s->addr, 16);
        a.zone = ip6_addr_zone(s);
    } else {
        a.family = 4;
        a.v4 = ip4_addr_get_u32(ip_2_ip4(ip));
    }
    return a;
}

int net_to_ip(const cz_ipaddr_t *a, ip_addr_t *ip)
{
    static const u8 mapped[12] = { [10] = 0xff, [11] = 0xff };
    memset(ip, 0, sizeof(*ip));
    u32 v4 = a->v4;
    if (a->family == 6 && memcmp(a->v6, mapped, 12)) {
        IP_SET_TYPE_VAL(*ip, IPADDR_TYPE_V6);
        ip6_addr_t *d = ip_2_ip6(ip);
        memcpy(d->addr, a->v6, 16);
        ip6_addr_set_zone(d, a->zone);
        if (!a->zone && netif_default)
            ip6_addr_assign_zone(d, IP6_UNKNOWN, netif_default);   /* link-local only */
        return 0;
    }
    if (a->family == 6)
        memcpy(&v4, a->v6 + 12, 4);
    else if (a->family != 4)
        return -CZ_EINVAL;
    ip_addr_set_ip4_u32_val(*ip, v4);
    return 0;
}

int net_zone_index(const char *name)
{
    for (net_if_t *ni = net_if_first(); ni; ni = ni->next)
        if (ni->dev->name && !strcmp(ni->dev->name, name))
            return netif_get_index(&ni->nif);
    int v = 0;                          /* RFC 4007: the number is fine too */
    for (const char *p = name; *p; p++) {
        if (*p < '0' || *p > '9' || v > 255)
            return 0;
        v = v * 10 + (*p - '0');
    }
    return v;
}

const char *net_zone_name(int zone)
{
    for (net_if_t *ni = net_if_first(); ni; ni = ni->next)
        if (netif_get_index(&ni->nif) == zone)
            return ni->dev->name;
    return NULL;
}

/* ---- identifiers ------------------------------------------------------------ */
/* Net thread, outside of lwIP: may read the card. */
static void load_secret(void)
{
    if (have_secret)
        return;
    have_secret = true;
    char *data;
    size_t len;
    if (cz_read_file(KEY_PATH, &data, &len) == 0) {
        bool ok = len >= sizeof(secret);
        if (ok)
            memcpy(secret, data, sizeof(secret));
        cz_free(data);
        if (ok)
            return;
    }
    cz_random_bytes(secret, sizeof(secret));
    if (cz_write_file(KEY_PATH, secret, sizeof(secret)) < 0)
        CZ_LOGW(NET_TAG, "ipv6: no writable card, the addresses change at every boot");
}

void cz_hook_nd6_iid(struct netif *nif, ip6_addr_t *addr)
{
    net_if_t *ni = nif->state;
    u8 iid[8];
    if (ni->ip6_mode == NET_IID_MAC)
        net_iid_eui64(nif->hwaddr, iid);
    else
        net_iid_stable((const u8 *)addr->addr, nif->hwaddr, ni->ip6_dad,
                       ni->ip6_mode == NET_IID_RANDOM ? salt : secret, iid);
    memcpy(&addr->addr[2], iid, 8);
}

static void set_linklocal(net_if_t *ni)
{
    ip6_addr_t a;
    memset(&a, 0, sizeof(a));
    a.addr[0] = PP_HTONL(0xfe800000UL);
    cz_hook_nd6_iid(&ni->nif, &a);
    netif_ip6_addr_set_parts(&ni->nif, 0, a.addr[0], a.addr[1], a.addr[2], a.addr[3]);
    netif_ip6_addr_set_state(&ni->nif, 0, IP6_ADDR_TENTATIVE);
}

/* ---- DNS servers ------------------------------------------------------------ */
static struct {
    net_if_t  *ni;              /* NULL = free */
    ip6_addr_t addr;
    u64        until_ms;
} dns6[DNS6_MAX];

/* lwIP's table: the IPv4 servers, or the IPv6 ones when there are none.  Not
 * both: a name that does not exist is asked at every server in the table, and
 * a dead IPv6 server would hold that up for seconds. */
void net_dns_refresh(void)
{
    ip_addr_t v4[DNS_MAX_SERVERS];
    int n = 0;
    bool have_v4 = false;
    for (net_if_t *ni = net_if_first(); ni; ni = ni->next)
        have_v4 |= !ip4_addr_isany_val(*netif_ip4_addr(&ni->nif));
    for (int i = 0; have_v4 && i < DNS_MAX_SERVERS; i++) {
        const ip_addr_t *s = dns_getserver((u8_t)i);
        if (IP_IS_V4(s) && !ip_addr_isany(s))
            v4[n++] = *s;
    }
    u64 now = cz_time_ms();
    for (int i = 0; i < DNS6_MAX; i++)
        if (dns6[i].ni && dns6[i].until_ms <= now)
            dns6[i].ni = NULL;
    if (n) {
        for (int i = 0; i < DNS_MAX_SERVERS; i++)
            dns_setserver((u8_t)i, i < n ? &v4[i] : NULL);
        return;
    }
    for (int i = 0; i < DNS6_MAX && n < DNS_MAX_SERVERS; i++) {
        if (!dns6[i].ni || !dns6[i].ni->link)
            continue;
        ip_addr_t a;
        ip_addr_copy_from_ip6(a, dns6[i].addr);
        dns_setserver((u8_t)n++, &a);
    }
    for (; n < DNS_MAX_SERVERS; n++)
        dns_setserver((u8_t)n, NULL);
}

void cz_hook_dns6(struct netif *nif, const ip6_addr_t *addr, u32_t life)
{
    int slot = -1;
    for (int i = DNS6_MAX - 1; i >= 0; i--) {
        if (dns6[i].ni == nif->state && ip6_addr_eq(&dns6[i].addr, addr)) {
            slot = i;
            break;
        }
        if (!dns6[i].ni)
            slot = i;
    }
    if (slot < 0 || ip6_addr_isany(addr) || ip6_addr_ismulticast(addr))
        return;
    if (life) {
        dns6[slot].ni = nif->state;
        dns6[slot].addr = *addr;
        dns6[slot].until_ms = life == 0xffffffffu ? ~0ULL : cz_time_ms() + (u64)life * 1000;
    } else {
        dns6[slot].ni = NULL;
    }
    net_dns_refresh();
}

/* ---- link changes (net thread) -------------------------------------------------- */
static err_t output_ip6(struct netif *nif, struct pbuf *p, const ip6_addr_t *to)
{
    /* off: lwIP's groups and mDNS would still send reports from "::" */
    return ((net_if_t *)nif->state)->ip6_on ? ethip6_output(nif, p, to) : ERR_OK;
}

void net_ip6_ifinit(net_if_t *ni)
{
    ni->nif.output_ip6 = output_ip6;
    ni->nif.flags |= NETIF_FLAG_MLD6;
}

static bool has_dynamic(struct netif *n, int i)
{
    return !ip6_addr_isinvalid(netif_ip6_addr_state(n, i)) && !netif_ip6_addr_isstatic(n, i);
}

/* Before netif_set_link_up; outside of lwIP (may block on the card). */
void net_ip6_link_prepare(net_if_t *ni)
{
    ni->ip6_on = cz_setting_get_int("net.ipv6", 1) != 0;
    if (!ni->ip6_on) {
        net_ip6_release(ni);
        return;
    }
    load_secret();
    const char *m = cz_setting_get("net.ipv6_id", "stable");
    u8 mode = m && !strcmp(m, "mac") ? NET_IID_MAC : m && !strcmp(m, "random") ? NET_IID_RANDOM : NET_IID_STABLE;
    if (mode != ni->ip6_mode || mode == NET_IID_RANDOM)
        net_ip6_release(ni);
    if (mode == NET_IID_RANDOM)
        cz_random_bytes(salt, sizeof(salt));
    ni->ip6_mode = mode;
    ni->ip6_dad = 0;
}

static u64 nd_last;             /* the time ND6 has counted up to */

/* After netif_set_link_up. */
void net_ip6_link_up(net_if_t *ni)
{
    net_dns_refresh();
    ni->mcast_dirty = true;
    if (!ni->ip6_on)
        return;
    struct netif *n = &ni->nif;
    /* Perhaps another network: what the router does not advertise again within
     * RECONFIRM_S expires (an advertisement restores the lifetimes). */
    for (int i = 1; i < LWIP_IPV6_NUM_ADDRESSES; i++) {
        if (!has_dynamic(n, i))
            continue;
        netif_ip6_addr_set_valid_life(n, i, LWIP_MIN(netif_ip6_addr_valid_life(n, i), RECONFIRM_S));
        netif_ip6_addr_set_pref_life(n, i, LWIP_MIN(netif_ip6_addr_pref_life(n, i), RECONFIRM_S));
    }
    for (int i = 0; i < LWIP_ND6_NUM_ROUTERS; i++)
        if (default_router_list[i].neighbor_entry && default_router_list[i].neighbor_entry->netif == n)
            default_router_list[i].invalidation_timer =
                LWIP_MIN(default_router_list[i].invalidation_timer, RECONFIRM_S);
    for (int i = 0; i < LWIP_ND6_NUM_PREFIXES; i++)
        if (prefix_list[i].netif == n)
            prefix_list[i].invalidation_timer = LWIP_MIN(prefix_list[i].invalidation_timer, RECONFIRM_S);
    nd6_clear_destination_cache();
    if (ip6_addr_isinvalid(netif_ip6_addr_state(n, 0)))
        set_linklocal(ni);
    dhcp6_enable_stateless(n);
    net_ip6_result(true);
    nd6_tmr();                          /* duplicate check and router solicitation right away */
    nd_last = cz_time_ms();
}

/* The link has been down for long (or IPv6 was switched off): forget all. */
void net_ip6_release(net_if_t *ni)
{
    struct netif *n = &ni->nif;
    for (int i = LWIP_IPV6_NUM_ADDRESSES - 1; i >= 0; i--) {
        netif_ip6_addr_set_state(n, (s8_t)i, IP6_ADDR_INVALID);
        netif_ip6_addr_set_valid_life(n, i, IP6_ADDR_LIFE_STATIC);
        netif_ip6_addr_set_pref_life(n, i, IP6_ADDR_LIFE_STATIC);
    }
    nd6_cleanup_netif(n);
    dhcp6_disable(n);
    for (int i = 0; i < DNS6_MAX; i++)
        if (dns6[i].ni == ni)
            dns6[i].ni = NULL;
    net_dns_refresh();
}

/* netif status callback: log new addresses, note duplicates (inside lwIP).
 * Returns true when the set of usable addresses changed. */
bool net_ip6_status(net_if_t *ni)
{
    u8 valid = 0;
    for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++) {
        u8 st = netif_ip6_addr_state(&ni->nif, i);
        if (ip6_addr_isduplicated(st))
            ni->ip6_dup = true;
        if (ip6_addr_isvalid(st))
            valid |= (u8)(1u << i);
    }
    u8 fresh = valid & (u8)~ni->ip6_valid;
    bool changed = valid != ni->ip6_valid;
    ni->ip6_valid = valid;
    if ((fresh & 1) && !router_on(&ni->nif))
        nd6_restart_netif(&ni->nif);    /* ask for a router again, now with a source address */
    for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++) {
        if (!(fresh >> i & 1))
            continue;
        char s[CZ_IPADDR_STRLEN];
        cz_ipaddr_t a = net_from_ip(netif_ip_addr6(&ni->nif, i));
        a.zone = 0;
        CZ_LOGI(NET_TAG, "%s: ipv6 %s", ni->dev->name, cz_ipaddr_to_str(&a, s));
    }
    return changed;
}

/* Another node has our address: take the next identifier (RFC 7217). */
static void fix_duplicates(net_if_t *ni)
{
    ni->ip6_dup = false;
    if (ni->ip6_mode == NET_IID_MAC || ni->ip6_dad >= DAD_RETRIES) {
        CZ_LOGW(NET_TAG, "%s: ipv6 address in use on the network, giving up", ni->dev->name);
        return;
    }
    ni->ip6_dad++;
    CZ_LOGW(NET_TAG, "%s: ipv6 address in use on the network, trying another", ni->dev->name);
    for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++)
        if (ip6_addr_isduplicated(netif_ip6_addr_state(&ni->nif, i))) {
            ip6_addr_t a = *netif_ip6_addr(&ni->nif, i);    /* prefix and lifetimes stay */
            cz_hook_nd6_iid(&ni->nif, &a);
            netif_ip6_addr_set_parts(&ni->nif, (s8_t)i, a.addr[0], a.addr[1], a.addr[2], a.addr[3]);
            netif_ip6_addr_set_state(&ni->nif, (s8_t)i, IP6_ADDR_TENTATIVE);
        }
    ni->ip6_dup = false;
}

/* ---- timers (net thread) ---------------------------------------------------- */
static bool nd_busy(void)
{
    for (int i = 0; i < LWIP_ND6_NUM_NEIGHBORS; i++) {
        const struct nd6_neighbor_cache_entry *e = &neighbor_cache[i];
        if (e->state == ND6_DELAY || e->state == ND6_PROBE)
            return true;
        if (e->state == ND6_INCOMPLETE &&
            (!e->isrouter || e->q || e->counter.probes_sent < LWIP_ND6_MAX_MULTICAST_SOLICIT))
            return true;
    }
    for (net_if_t *ni = net_if_first(); ni; ni = ni->next) {
        if (!ni->ip6_on || !ni->link)
            continue;
        for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++)
            if (ip6_addr_istentative(netif_ip6_addr_state(&ni->nif, i)))
                return true;
        if (ni->nif.rs_count && !ip6_addr_isduplicated(netif_ip6_addr_state(&ni->nif, 0)))
            return true;
    }
    return false;
}

static bool groups_busy(void)
{
    struct netif *n;
    NETIF_FOREACH(n) {
        for (struct igmp_group *g = netif_igmp_data(n); g; g = g->next)
            if (g->timer)
                return true;
        for (struct mld_group *g = netif_mld6_data(n); g; g = g->next)
            if (g->timer)
                return true;
    }
    return false;
}

static u16 dhcp6_ticks(void)            /* ticks until the next request, 0 = none */
{
    u16 best = 0;
    for (net_if_t *ni = net_if_first(); ni; ni = ni->next) {
        struct dhcp6 *d = netif_dhcp6_data(&ni->nif);
        if (!d || !d->request_timeout)
            continue;
        if (d->tries > DHCP6_TRIES) {   /* no server: until the next advertisement */
            dhcp6_disable(&ni->nif);
            dhcp6_enable_stateless(&ni->nif);
            continue;
        }
        if (!best || d->request_timeout < best)
            best = d->request_timeout;
    }
    return best;
}

/* Run what is due.  Returns the milliseconds until something is, -1 = never. */
int net_ip6_timers(void)
{
    static bool nd_was_busy;
    static u64 nd_lag, mc_last, d6_last, re_last;
    u64 now = cz_time_ms();
    int next = -1;

    for (net_if_t *ni = net_if_first(); ni; ni = ni->next)
        if (ni->ip6_dup)
            fix_duplicates(ni);

    /* reassembly: only ages; fragments are complete within milliseconds */
    u64 k = (now - re_last) / IP6_REASS_TMR_INTERVAL;
    re_last += k * IP6_REASS_TMR_INTERVAL;
    for (k = CZ_MIN(k, (u64)IPV6_REASS_MAXAGE + 1); k; k--)
        ip6_reass_tmr();

    if (nd_busy()) {
        if (!nd_was_busy) {
            /* the seconds slept through are counted when it is quiet again:
             * several ticks at once would be several probes at once */
            nd_lag += (now - nd_last) / ND6_TMR_INTERVAL;
            nd_last = now;
        } else if (now - nd_last >= ND6_TMR_INTERVAL) {
            nd6_tmr();
            nd_last = now;
        }
        nd_was_busy = true;
        next = (int)(ND6_TMR_INTERVAL - (now - nd_last));
    } else {
        nd_was_busy = false;
        u64 n = (now - nd_last) / ND6_TMR_INTERVAL;
        nd_last += n * ND6_TMR_INTERVAL;
        for (n = CZ_MIN(n + nd_lag, (u64)CATCHUP_MAX); n; n--)
            nd6_tmr();
        nd_lag = 0;
        /* a server of an expired lifetime must go */
        for (int i = 0; i < DNS6_MAX; i++)
            if (dns6[i].ni && dns6[i].until_ms <= now) {
                net_dns_refresh();
                break;
            }
    }

    if (groups_busy()) {
        if (now - mc_last >= MLD6_TMR_INTERVAL) {
            igmp_tmr();
            mld6_tmr();
            mc_last = now;
        }
        int left = (int)(MLD6_TMR_INTERVAL - (now - mc_last));
        next = next < 0 ? left : CZ_MIN(next, left);
    }

    u16 t = dhcp6_ticks();
    static bool d6_was_busy;
    if (t) {
        if (!d6_was_busy)
            d6_last = now;
        for (u64 n = CZ_MIN((now - d6_last) / DHCP6_TIMER_MSECS, (u64)t); n; n--) {
            dhcp6_tmr();
            d6_last += DHCP6_TIMER_MSECS;
        }
        t = dhcp6_ticks();
        if (t) {
            i64 left = (i64)t * DHCP6_TIMER_MSECS - (i64)(now - d6_last);
            left = left < 1 ? 1 : left;
            next = next < 0 ? (int)left : CZ_MIN(next, (int)left);
        }
    }
    d6_was_busy = t != 0;
    return next;
}

/* ---- multicast filter of the interfaces ------------------------------------------ */
static int add_mac(u8 (*m)[6], int n, u8 a, u8 b, u32 low)
{
    u8 x[6] = { a, b, a == 0x33 ? (u8)(low >> 24) : 0x5e, (u8)(low >> 16), (u8)(low >> 8), (u8)low };
    for (int i = 0; i < n; i++)
        if (!memcmp(m[i], x, 6))
            return n;
    if (n < MCAST_MAX)
        memcpy(m[n++], x, 6);
    return n;
}

static err_t mcast4_changed(struct netif *nif, const ip4_addr_t *g, enum netif_mac_filter_action act)
{
    (void)g;
    (void)act;
    ((net_if_t *)nif->state)->mcast_dirty = true;
    return ERR_OK;
}

static err_t mcast6_changed(struct netif *nif, const ip6_addr_t *g, enum netif_mac_filter_action act)
{
    (void)g;
    (void)act;
    ((net_if_t *)nif->state)->mcast_dirty = true;
    return ERR_OK;
}

void net_mcast_ifinit(net_if_t *ni)
{
    ni->nif.igmp_mac_filter = mcast4_changed;
    ni->nif.mld_mac_filter = mcast6_changed;
}

/* Net thread, outside of lwIP: the driver may block. */
void net_mcast_sync(net_if_t *ni)
{
    if (!ni->mcast_dirty || !ni->link)
        return;
    ni->mcast_dirty = false;
    if (!ni->dev->set_mcast)
        return;
    u8 m[MCAST_MAX][6];
    int n = 0;
    for (struct igmp_group *g = netif_igmp_data(&ni->nif); g; g = g->next) {
        u32 a = lwip_ntohl(ip4_addr_get_u32(&g->group_address));
        if (a != 0xe0000001u)           /* all-systems: only IGMP queries, for groups routers do not forward */
            n = add_mac(m, n, 0x01, 0x00, a & 0x7fffff);
    }
    if (ni->ip6_on) {
        n = add_mac(m, n, 0x33, 0x33, 1);       /* all nodes: router advertisements */
        for (struct mld_group *g = netif_mld6_data(&ni->nif); g; g = g->next)
            n = add_mac(m, n, 0x33, 0x33, lwip_ntohl(g->group_address.addr[3]));
    }
    int r = ni->dev->set_mcast(ni->dev, (const u8 (*)[6])m, n);
    if (r < 0)
        CZ_LOGW(NET_TAG, "%s: multicast filter not set (%d)", ni->dev->name, r);
}

/* ---- routing and policy ------------------------------------------------------- */
static bool router_on(struct netif *n)
{
    for (int i = 0; i < LWIP_ND6_NUM_ROUTERS; i++)
        if (default_router_list[i].neighbor_entry && default_router_list[i].invalidation_timer &&
            default_router_list[i].neighbor_entry->netif == n)
            return true;
    return false;
}

static bool prefix_on(struct netif *n, const ip6_addr_t *a)
{
    for (int i = 0; i < LWIP_ND6_NUM_PREFIXES; i++)
        if (prefix_list[i].netif == n && prefix_list[i].invalidation_timer &&
            ip6_addr_net_eq(&prefix_list[i].prefix, a))
            return true;
    return false;
}

struct netif *cz_hook_ip6_route(const ip6_addr_t *src, const ip6_addr_t *dest)
{
    struct netif *d = netif_default;
    if (!d || !netif_is_up(d) || !netif_is_link_up(d) || ip6_addr_isloopback(dest))
        return NULL;
    if (!ip6_addr_isany(src) && netif_get_ip6_addr_match(d, src) < 0)
        return NULL;                    /* bound to an address of another interface */
    if (prefix_on(d, dest))
        return d;
    struct netif *n;
    NETIF_FOREACH(n) {
        if (n != d && netif_is_link_up(n) && (prefix_on(n, dest) || netif_get_ip6_addr_match(n, dest) >= 0))
            return NULL;                /* on the link of the other one */
    }
    return router_on(d) ? d : NULL;
}

/* The local network: what NAT would let in with IPv4. */
bool net_ip6_is_local(const ip6_addr_t *a)
{
    if (ip6_addr_islinklocal(a) || ip6_addr_isloopback(a) || ip6_addr_isuniquelocal(a))
        return true;
    for (net_if_t *ni = net_if_first(); ni; ni = ni->next) {
        if (prefix_on(&ni->nif, a))
            return true;
        for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++)
            if (ip6_addr_isvalid(netif_ip6_addr_state(&ni->nif, i)) &&
                ip6_addr_net_eq(a, netif_ip6_addr(&ni->nif, i)))
                return true;
    }
    return false;
}

err_t cz_hook_tcp_in(struct tcp_pcb *pcb)
{
    if (pcb->state != LISTEN || !ip_current_is_v6() || net_ip6_is_local(ip6_current_src_addr()) ||
        cz_setting_get_int("net.ipv6_inbound", 0))
        return ERR_OK;
    refused++;
    return ERR_ABRT;                    /* dropped without an answer */
}

/* ---- for the socket layer ---------------------------------------------------------- */
static u64 v6_bad_until;
static int v6_strikes;

void net_ip6_result(bool good)
{
    if (good) {
        v6_strikes = 0;
        v6_bad_until = 0;
    } else if (++v6_strikes >= V6_BAD_STRIKES && !v6_bad_until) {
        v6_bad_until = cz_time_ms() + V6_BAD_MS;
        CZ_LOGW(NET_TAG, "ipv6 does not answer: IPv4 first for %d minutes", V6_BAD_MS / 60000);
    }
}

void net_get_srcs(net_srcs_t *s)
{
    memset(s, 0, sizeof(*s));
    if (v6_bad_until && cz_time_ms() >= v6_bad_until)
        net_ip6_result(true);
    s->v6_bad = v6_bad_until != 0;
    for (net_if_t *ni = net_if_first(); ni; ni = ni->next) {
        if (!ni->link)
            continue;
        if (!ip4_addr_isany_val(*netif_ip4_addr(&ni->nif)))
            s->v4 = true;
        for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++) {
            if (!ip6_addr_isvalid(netif_ip6_addr_state(&ni->nif, i)))
                continue;
            cz_ipaddr_t a = net_from_ip(netif_ip_addr6(&ni->nif, i));
            net_class_t c = net_addr_class(&a);
            if (c == NET_C_LINK6)
                s->link6 = true;
            else if (c == NET_C_GLOBAL6)
                s->global6 |= router_on(&ni->nif);
            else
                s->ula6 = true;
        }
    }
}

/* dns.c: names looked up by lwIP itself (SNTP). */
u8 cz_net_dns_addrtype(void)
{
    net_srcs_t s;
    net_get_srcs(&s);
    return !s.v4 && (s.global6 || s.ula6) ? LWIP_DNS_ADDRTYPE_IPV6_IPV4 : LWIP_DNS_ADDRTYPE_IPV4_IPV6;
}

bool net_ip6_routable(struct netif *n)
{
    for (int i = 1; i < LWIP_IPV6_NUM_ADDRESSES; i++)
        if (ip6_addr_isvalid(netif_ip6_addr_state(n, i)))
            return true;
    return false;
}

int cz_net_info6(cz_netinfo6_t *info)
{
    if (!info)
        return -CZ_EINVAL;
    memset(info, 0, sizeof(*info));
    net_ensure();
    net_if_t *ni = net_if_default();
    if (!ni)
        return -CZ_ENODEV;
    struct netif *n = &ni->nif;
    info->enabled = ni->link ? ni->ip6_on : cz_setting_get_int("net.ipv6", 1) != 0;
    info->mtu = netif_mtu6(n);
    static const net_class_t order[] = { NET_C_GLOBAL6, NET_C_LEGACY6, NET_C_ULA6, NET_C_LINK6 };
    for (unsigned c = 0; c < CZ_ARRAY_SIZE(order); c++)
        for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES && info->naddr < CZ_NET6_ADDRS; i++) {
            if (!ip6_addr_isvalid(netif_ip6_addr_state(n, i)))
                continue;
            cz_ipaddr_t a = net_from_ip(netif_ip_addr6(n, i));
            if (net_addr_class(&a) == order[c])
                info->addr[info->naddr++] = a;
        }
    info->has_ip6 = net_ip6_routable(n);
    for (int i = 0; i < LWIP_ND6_NUM_ROUTERS && !info->has_router; i++) {
        const struct nd6_router_list_entry *r = &default_router_list[i];
        if (r->neighbor_entry && r->invalidation_timer && r->neighbor_entry->netif == n) {
            ip_addr_t g;
            ip_addr_copy_from_ip6(g, r->neighbor_entry->next_hop_address);
            info->gw = net_from_ip(&g);
            info->has_router = true;
        }
    }
    for (int i = 0; i < DNS6_MAX && info->ndns < (int)CZ_ARRAY_SIZE(info->dns); i++)
        if (dns6[i].ni == ni && dns6[i].until_ms > cz_time_ms()) {
            ip_addr_t g;
            ip_addr_copy_from_ip6(g, dns6[i].addr);
            info->dns[info->ndns++] = net_from_ip(&g);
        }
    return 0;
}
