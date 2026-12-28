/* lwIP hooks (LWIP_HOOK_FILENAME), implemented in net/core/net_ip6.c. */
#pragma once
#include "lwip/ip_addr.h"
#include "lwip/err.h"

struct netif;
struct tcp_pcb;

/* interface identifier of an autoconfigured address (our nd6.c patch) */
void cz_hook_nd6_iid(struct netif *nif, ip6_addr_t *addr);
#define LWIP_HOOK_ND6_AUTOCONFIG_IID(netif, addr) cz_hook_nd6_iid((netif), (addr))

/* DNS servers from router advertisements and DHCPv6 (our nd6.c, dhcp6.c patches) */
void cz_hook_dns6(struct netif *nif, const ip6_addr_t *addr, u32_t lifetime_s);
#define LWIP_HOOK_ND6_RDNSS(netif, addr, life) cz_hook_dns6((netif), (addr), (life))
#define LWIP_HOOK_DHCP6_DNS(netif, addr)       cz_hook_dns6((netif), (addr), 0xffffffffu)

/* a wired interface before WiFi, as for IPv4 */
struct netif *cz_hook_ip6_route(const ip6_addr_t *src, const ip6_addr_t *dest);
#define LWIP_HOOK_IP6_ROUTE(src, dest) cz_hook_ip6_route((src), (dest))

/* IPv6 connections from outside the local network (net.ipv6_inbound) */
err_t cz_hook_tcp_in(struct tcp_pcb *pcb);
#define LWIP_HOOK_TCP_INPACKET_PCB(pcb, hdr, optlen, opt1len, opt2, p) cz_hook_tcp_in(pcb)
