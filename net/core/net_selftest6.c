/* IPv6 part of the network self test (CZ_SELFTEST_NET, see net_selftest.c): a
 * virtual interface whose other end is this file.  It plays the router (RA
 * with prefix, MTU, RDNSS), a node that already has our address, a node of the
 * local network and one on the internet, and sends damaged packets. */
#ifdef CZ_SELFTEST_NET
#include "net_priv.h"
#include <string.h>
#include "lwip/nd6.h"

#define T "nettest6"
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; CZ_LOGE(T, "FAIL %s:%d %s", __FILE__, __LINE__, #c); } } while (0)

static cz_netdev_t dev;
static struct netif *nif;
static u8 mcast[16][6];
static int nmcast, mcast_calls;

/* what the interface sent */
static volatile u32 n_rs, n_ns_dad, n_na, n_mld, n_synack, n_mdns, n_frag, n_echo;
static volatile u32 max_v6;
static bool claim_next;                 /* answer the next global DAD: "mine" */

static const u8 router_ll[16] = { 0xfe, 0x80, [15] = 1 };
static const u8 router_mac[6] = { 2, 0xcc, 0, 0, 6, 1 };
static const u8 all_nodes[16] = { 0xff, 2, [15] = 1 };

static u16 csum6(const u8 *ip, const u8 *l4, size_t n, u8 next)
{
    u32 s = (u32)n + next;
    for (int i = 8; i < 40; i += 2)
        s += (u32)(ip[i] << 8 | ip[i + 1]);
    for (size_t i = 0; i < n; i++)
        s += i & 1 ? l4[i] : (u32)l4[i] << 8;
    while (s >> 16)
        s = (s & 0xffff) + (s >> 16);
    return (u16)~s;
}

/* Send an IPv6 packet to the interface; csum: offset of the checksum. */
static void inject(const u8 src[16], const u8 dst[16], u8 next, u8 hops, u8 *l4, size_t n, size_t csum)
{
    static u8 f[1600];
    if (n + 54 > sizeof(f))
        return;
    memset(f, 0, 54);
    if (dst[0] == 0xff) {
        f[0] = f[1] = 0x33;
        memcpy(f + 2, dst + 12, 4);
    } else {
        memcpy(f, dev.mac, 6);
    }
    memcpy(f + 6, router_mac, 6);
    f[12] = 0x86;
    f[13] = 0xdd;
    u8 *ip = f + 14;
    ip[0] = 0x60;
    ip[4] = (u8)(n >> 8);
    ip[5] = (u8)n;
    ip[6] = next;
    ip[7] = hops;
    memcpy(ip + 8, src, 16);
    memcpy(ip + 24, dst, 16);
    memcpy(ip + 40, l4, n);
    if (csum + 2 <= n) {
        ip[40 + csum] = ip[41 + csum] = 0;
        u16 c = csum6(ip, ip + 40, n, next);
        ip[40 + csum] = (u8)(c >> 8);
        ip[41 + csum] = (u8)c;
    }
    cz_netdev_rx(&dev, f, 54 + n);
}

static size_t make_ra(u8 *b, const u8 prefix[8], u16 router_s, u32 valid_s, u32 dns_s)
{
    memset(b, 0, 120);
    b[0] = 134;
    b[4] = 64;
    b[6] = (u8)(router_s >> 8);
    b[7] = (u8)router_s;
    u8 *o = b + 16;
    o[0] = 1;                                   /* source link-layer address */
    o[1] = 1;
    memcpy(o + 2, router_mac, 6);
    o += 8;
    o[0] = 5;                                   /* MTU 1400 */
    o[1] = 1;
    o[6] = 1400 >> 8;
    o[7] = 1400 & 255;
    o += 8;
    o[0] = 3;                                   /* prefix, on-link + autonomous */
    o[1] = 4;
    o[2] = 64;
    o[3] = 0xc0;
    for (int i = 0; i < 4; i++)
        o[4 + i] = o[8 + i] = (u8)(valid_s >> (24 - 8 * i));
    memcpy(o + 16, prefix, 8);
    o += 32;
    o[0] = 25;                                  /* RDNSS: prefix::53 */
    o[1] = 3;
    for (int i = 0; i < 4; i++)
        o[4 + i] = (u8)(dns_s >> (24 - 8 * i));
    memcpy(o + 8, prefix, 8);
    o[23] = 0x53;
    o += 24;
    return (size_t)(o - b);
}

static void send_ra(const u8 prefix[8], u16 router_s, u32 valid_s, u32 dns_s)
{
    u8 b[128];
    inject(router_ll, all_nodes, 58, 255, b, make_ra(b, prefix, router_s, valid_s, dns_s), 2);
}

static int tx(cz_netdev_t *d, const void *frame, size_t len)
{
    const u8 *f = frame, *ip = f + 14, *l4 = ip + 40;
    if (len < 54 || f[12] != 0x86)
        return 0;
    max_v6 = CZ_MAX(max_v6, (u32)(len - 14));
    bool from_any = !(ip[8] | ip[9]);
    if (ip[6] == 0)
        n_mld++;
    else if (ip[6] == 44)
        n_frag++;
    else if (ip[6] == 6 && (l4[13] & 0x12) == 0x12)
        n_synack++;
    else if (ip[6] == 17 && l4[0] == (5353 >> 8) && l4[1] == (5353 & 255))
        n_mdns++;
    if (ip[6] != 58)
        return 0;
    if (l4[0] == 133)
        n_rs++;
    else if (l4[0] == 136)
        n_na++;
    else if (l4[0] == 129)
        n_echo++;
    else if (l4[0] == 135 && from_any) {
        n_ns_dad++;
        if (claim_next && l4[8] == 0x20) {
            claim_next = false;
            u8 na[32] = { 136, 0, 0, 0, 0x20, [24] = 2, [25] = 1 };
            memcpy(na + 8, l4 + 8, 16);
            memcpy(na + 26, router_mac, 6);
            inject(l4 + 8, all_nodes, 58, 255, na, sizeof(na), 2);
        }
    } else if (l4[0] == 135) {                  /* we are everybody */
        u8 na[32] = { 136, 0, 0, 0, 0x60, [24] = 2, [25] = 1 }, src[16], dst[16];
        memcpy(na + 8, l4 + 8, 16);
        memcpy(na + 26, router_mac, 6);
        memcpy(src, l4 + 8, 16);
        memcpy(dst, ip + 8, 16);
        inject(src, dst, 58, 255, na, sizeof(na), 2);
    }
    return 0;
}

static int set_mcast(cz_netdev_t *d, const u8 (*m)[6], int n)
{
    nmcast = CZ_MIN(n, 16);
    memcpy(mcast, m, 6u * (size_t)nmcast);
    mcast_calls++;
    return 0;
}

static bool has_mcast(const u8 a[6])
{
    for (int i = 0; i < nmcast; i++)
        if (!memcmp(mcast[i], a, 6))
            return true;
    return false;
}

/* the valid address with this prefix */
static bool addr_of(const u8 prefix[8], u8 out[16])
{
    for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++)
        if (ip6_addr_isvalid(netif_ip6_addr_state(nif, i)) && !memcmp(netif_ip6_addr(nif, i)->addr, prefix, 8)) {
            memcpy(out, netif_ip6_addr(nif, i)->addr, 16);
            return true;
        }
    return false;
}

static bool wait_addr(const u8 prefix[8], u8 out[16], int ms)
{
    for (; ms > 0; ms -= 50) {
        if (addr_of(prefix, out))
            return true;
        cz_sleep_ms(50);
    }
    return false;
}

static void send_syn(const u8 src[16], const u8 dst[16], u16 port)
{
    static u16 sport = 40000;
    sport++;
    u8 t[20] = { (u8)(sport >> 8), (u8)sport, (u8)(port >> 8), (u8)port, 1, 2, 3, 4, [12] = 0x50, 2, 0x20 };
    inject(src, dst, 6, 64, t, sizeof(t), 16);
}

/* mDNS query for the AAAA records of cardputer.local */
static void send_mdns(const u8 src[16])
{
    static const u8 group[16] = { 0xff, 2, [15] = 0xfb };
    static const u8 q[] = "\x14\xe9\x14\xe9\0\0\0\0" "\0\0\0\0\0\1\0\0\0\0\0\0" "\x9" "cardputer" "\5" "local\0" "\0\x1c\0\1";
    u8 b[sizeof(q) - 1];
    memcpy(b, q, sizeof(b));
    b[5] = (u8)sizeof(b);
    inject(src, group, 17, 255, b, sizeof(b), 6);
}

int net_selftest6(void)
{
    static const u8 p1[8] = { 0x20, 1, 0xd, 0xb8, 0, 1 }, p2[8] = { 0x20, 1, 0xd, 0xb8, 0, 2 }, ll[8] = { 0xfe, 0x80 };
    static const u8 far[16] = { 0x20, 1, 0xd, 0xb8, 0xff, 0xff, [15] = 9 };
    u8 a[16], a2[16], near[16] = { 0x20, 1, 0xd, 0xb8, 0, 1, [15] = 9 };
    dev = (cz_netdev_t){ .name = "veth6", .mac = { 2, 0xcc, 0, 0, 6, 2 }, .mtu = 1500, .tx = tx, .set_mcast = set_mcast };
    CHECK(cz_netdev_register(&dev) == 0);
    net_if_t *ni = net_if_first();
    while (ni && ni->dev != &dev)
        ni = ni->next;
    if (!ni)
        return ++fails;
    nif = &ni->nif;

    cz_netdev_link(&dev, true);
    CHECK(wait_addr(ll, a, 3000));                      /* duplicate check, then valid */
    CHECK(n_ns_dad >= 1 && n_mld >= 1);
    cz_sleep_ms(1500);
    CHECK(n_rs >= 1 && n_rs <= 3);
    CHECK(a[11] != 0xff || a[12] != 0xfe);              /* not the MAC */
    static const u8 all[6] = { 0x33, 0x33, 0, 0, 0, 1 };
    u8 sn[6] = { 0x33, 0x33, 0xff, a[13], a[14], a[15] };
    CHECK(has_mcast(all) && has_mcast(sn));

    /* the first address is taken: another one */
    claim_next = true;
    send_ra(p1, 1800, 3600, 3600);
    CHECK(wait_addr(p1, a, 6000));
    CHECK(!claim_next && ni->ip6_dad == 1);
    CHECK(netif_mtu6(nif) == 1400);
    send_ra(p1, 1800, 3600, 3600);                      /* the same again changes nothing */
    cz_sleep_ms(200);
    CHECK(addr_of(p1, a2) && !memcmp(a, a2, 16));

    /* neighbour solicitation for it, echo */
    u8 snm[16] = { 0xff, 2, [11] = 1, 0xff, a[13], a[14], a[15] };
    u8 ns[32] = { 135, [24] = 1, [25] = 1 };
    memcpy(ns + 8, a, 16);
    memcpy(ns + 26, router_mac, 6);
    u32 na = n_na;
    inject(near, snm, 58, 255, ns, sizeof(ns), 2);
    cz_sleep_ms(100);
    CHECK(n_na == na + 1);
    inject(near, snm, 58, 64, ns, sizeof(ns), 2);       /* hop limit not 255: from elsewhere */
    cz_sleep_ms(100);
    CHECK(n_na == na + 1);
    u8 echo[16] = { 128, [5] = 1, [7] = 1 };
    inject(near, a, 58, 64, echo, sizeof(echo), 2);
    cz_sleep_ms(100);
    CHECK(n_echo == 1);

    /* who may connect */
    cz_sock_t *l = NULL;
    CHECK(cz_tcp_listen(7777, 4, &l) == 0);
    u32 refused = net_ip6_refused();
    send_syn(near, a, 7777);
    cz_sleep_ms(200);
    CHECK(n_synack >= 1 && net_ip6_refused() == refused);
    u32 sa = n_synack;
    send_syn(far, a, 7777);
    cz_sleep_ms(200);
    CHECK(n_synack == sa && net_ip6_refused() == refused + 1);
    if (l)
        cz_sock_close(l);

    /* mDNS: after the announcements */
    cz_sleep_ms(6000);
    u32 m = n_mdns;
    send_mdns(far);
    cz_sleep_ms(500);
    CHECK(n_mdns == m);
    send_mdns(router_ll);
    cz_sleep_ms(500);
    CHECK(n_mdns > m);

    /* a big datagram: fragments, with a path MTU that was "too big: 100" */
    cz_udp_t *u;
    struct netif *def = netif_default;                  /* another interface may have a router too */
    netif_set_default(nif);
    CHECK(cz_udp_open(0, &u) == 0);
    cz_ipaddr_t to = { .family = 6 };
    memcpy(to.v6, far, 16);
    static u8 big[3000];
    max_v6 = 0;
    CHECK(cz_udp_sendto_ip(u, &to, 9, big, sizeof(big)) >= 0);
    cz_sleep_ms(200);
    CHECK(n_frag == 3 && max_v6 <= 1400);
    u8 ptb[8 + 48] = { 2, [7] = 100 };
    ptb[8] = 0x60;
    ptb[8 + 6] = 17;
    memcpy(ptb + 8 + 8, a, 16);
    memcpy(ptb + 8 + 24, far, 16);
    inject(router_ll, a, 58, 64, ptb, sizeof(ptb), 2);
    cz_sleep_ms(100);
    max_v6 = 0;
    CHECK(cz_udp_sendto_ip(u, &to, 9, big, sizeof(big)) >= 0);
    cz_sleep_ms(200);
    CHECK(n_frag == 6 && max_v6 <= 1280 && max_v6 > 1000);
    cz_udp_close(u);
    netif_set_default(def);

    /* another network: the old address goes, the new one comes */
    cz_netdev_link(&dev, false);
    cz_sleep_ms(200);
    cz_netdev_link(&dev, true);
    cz_sleep_ms(200);
    send_ra(p2, 1800, 3600, 3600);
    CHECK(wait_addr(p2, a2, 6000));
    CHECK(memcmp(a + 8, a2 + 8, 8));                    /* not recognizable by its identifier */
    cz_sleep_ms(23000);
    CHECK(!addr_of(p1, a));
    CHECK(addr_of(p2, a2));

    /* damaged packets with a right checksum: nothing may crash or stay stuck */
    u32 seed = 12345;
    for (int i = 0; i < 20000; i++) {
        u8 b[128];
        size_t n = make_ra(b, p1, 1800, 3600, 3600);
        if (i % 4 == 1) {
            memcpy(b, ns, n = sizeof(ns));
        } else if (i % 4 == 2) {
            memcpy(b, ptb, n = sizeof(ptb));
        } else if (i % 4 == 3) {
            b[0] = (u8)(i & 4 ? 137 : i & 8 ? 136 : 130);      /* redirect, NA, MLD query */
        }
        for (int k = 0; k < 1 + i % 3; k++) {
            seed = seed * 1103515245u + 12345u;
            b[(seed >> 8) % n] = (u8)(seed >> 20);
        }
        seed = seed * 1103515245u + 12345u;
        if (i & 16)
            n = 1 + (seed >> 8) % n;
        inject(i & 32 ? router_ll : near, i & 64 ? a2 : all_nodes, i % 97 ? 58 : (u8)(seed >> 16), 255, b, n, 2);
        if (i % 16 == 15)
            cz_sleep_ms(1);
    }
    CZ_LOGI(T, "damaged packets done");

    cz_netdev_link(&dev, false);
    CZ_LOGI(T, "%d failures (%d filter updates)", fails, mcast_calls);
    return fails;
}
#endif
