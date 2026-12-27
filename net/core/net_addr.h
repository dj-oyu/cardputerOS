/* Portable IP address helpers of net/core (no lwIP / kernel dependencies),
 * also built by the host unit tests in tests/host/net: parsing and RFC 5952
 * formatting, address order, connection attempts, interface identifiers.  */
#pragma once
#include <cz/types.h>
#include <cz/net.h>

/* provided by net_ip6.c (tests: by the test) */
int         net_zone_index(const char *ifname);     /* 0 = unknown */
const char *net_zone_name(int zone);                /* NULL = unknown */

int  net_ip6_parse(const char *s, size_t len, u8 out[16]);
void net_ip6_format(const u8 a[16], char out[46]);

typedef enum {
    NET_C_NONE, NET_C_V4, NET_C_LOOP6, NET_C_LINK6, NET_C_ULA6, NET_C_GLOBAL6,
    NET_C_LEGACY6,        /* site-local, 6to4, Teredo, v4-mapped...: only after IPv4 */
    NET_C_MCAST6,
} net_class_t;
net_class_t net_addr_class(const cz_ipaddr_t *a);

/* What the default interface can send from. */
typedef struct {
    bool v4, link6, ula6, global6;      /* source addresses (ula6 / global6: with a router) */
    bool v6_bad;                        /* IPv6 lost against IPv4 lately */
} net_srcs_t;
/* Stable sort: the address to try first comes first. */
void net_addr_order(cz_ipaddr_t *a, int n, const net_srcs_t *src);

/* Connection attempts to the addresses of a host, one after the other but
 * overlapping (RFC 8305): the next one starts NET_HE_DELAY_MS after the last,
 * or as soon as all the running ones have failed. */
#define NET_HE_DELAY_MS 250
typedef struct {
    int n, started, failed;
    u64 next_ms;
} net_he_t;
enum { NET_HE_START, NET_HE_WAIT, NET_HE_FAILED };
/* NET_HE_START: start attempt number he->started - 1 now.  NET_HE_WAIT: wait
 * for an event or *wait_ms (-1 = no more starts).  NET_HE_FAILED: all failed. */
void net_he_init(net_he_t *he, int n);
int  net_he_step(net_he_t *he, u64 now_ms, int *wait_ms);

/* Interface identifiers.  stable: RFC 7217, SHA-256 of the prefix, the MAC, a
 * counter (duplicate addresses) and a secret; eui64: the MAC. */
void net_iid_stable(const u8 prefix[8], const u8 mac[6], u32 dad, const u8 secret[16], u8 iid[8]);
void net_iid_eui64(const u8 mac[6], u8 iid[8]);
