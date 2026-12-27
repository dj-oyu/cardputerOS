/* lwIP configuration for CardputerOS (net/core).
 *
 * NO_SYS=1: lwIP is driven by the "net" thread (RX, timers) and called
 * directly from other threads through the raw API. That is safe because the
 * scheduler is cooperative and lwIP is never entered from IRQ context (see
 * LWIP_ASSERT_CORE_LOCKED below) and nothing blocks inside lwIP (driver TX
 * goes through a queue drained by the net thread outside of lwIP).        */
#pragma once

/* ---- system ---------------------------------------------------------------- */
#define NO_SYS                          1
#define SYS_LIGHTWEIGHT_PROT            0
#define LWIP_SOCKET                     0
#define LWIP_NETCONN                    0
#define LWIP_TIMERS                     1
#define LWIP_IPV4                       1
#define LWIP_IPV6                       1       /* setting net.ipv6; see net_ip6.c */
#define LWIP_HOOK_FILENAME              "lwip_hooks.h"
#define CZ_LWIP_ONDEMAND_TIMERS         1       /* our patch: IGMP, ND6, MLD, reassembly and DHCPv6
                                                   timers are run by net_ip6.c, only when needed */

void cz_net_assert_thread(void);
#define LWIP_ASSERT_CORE_LOCKED()       cz_net_assert_thread()

/* ---- memory ------------------------------------------------------------------ */
/* lwIP heap (PBUF_RAM, loopback copies) comes from the kernel heap. */
#define MEM_LIBC_MALLOC                 1
void *cz_malloc(__SIZE_TYPE__ size);
void *cz_calloc(__SIZE_TYPE__ n, __SIZE_TYPE__ size);
void  cz_free(void *p);
#define mem_clib_malloc                 cz_malloc
#define mem_clib_calloc                 cz_calloc
#define mem_clib_free                   cz_free
#define MEM_SIZE                        (256 * 1024)   /* only selects a 32-bit mem_size_t */
#define MEM_ALIGNMENT                   8
#define MEMP_MEM_MALLOC                 0

#define MEMP_NUM_PBUF                   32
#define MEMP_NUM_RAW_PCB                4
#define MEMP_NUM_UDP_PCB                16
#define MEMP_NUM_TCP_PCB                32
#define MEMP_NUM_TCP_PCB_LISTEN         8
#define MEMP_NUM_TCP_SEG                256
#define MEMP_NUM_REASSDATA              4
#define MEMP_NUM_FRAG_PBUF              16
#define MEMP_NUM_ARP_QUEUE              32
#define MEMP_NUM_SYS_TIMEOUT            (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 6 + 40)   /* +40: mDNS (v4 + v6 per interface) */
#define PBUF_POOL_SIZE                  96             /* ~150 KB of RX frame buffers */
#define PBUF_POOL_BUFSIZE               1536

/* ---- link / ARP ---------------------------------------------------------- */
#define LWIP_ARP                        1
#define ARP_TABLE_SIZE                  16
#define ARP_QUEUEING                    1
#define ETHARP_SUPPORT_STATIC_ENTRIES   0
#define ETH_PAD_SIZE                    0
#define LWIP_ETHERNET                   1

/* ---- IP / ICMP / RAW ------------------------------------------------------- */
#define IP_FORWARD                      0
#define IP_REASSEMBLY                   1
#define IP_FRAG                         1
#define IP_DEFAULT_TTL                  64
#define LWIP_ICMP                       1
#define LWIP_BROADCAST_PING             0
#define LWIP_RAW                        1
#define LWIP_IGMP                       1       /* cz_udp_membership(), and mDNS joins 224.0.0.251; its 100 ms
                                                   timer only runs while the link is busy (net thread idling) */
#define LWIP_LOOPIF_MULTICAST           1
#define MEMP_NUM_IGMP_GROUP             16
#define LWIP_AUTOIP                     0
#define LWIP_ACD                        0       /* its 100 ms timer costs battery */

/* ---- IPv6 ------------------------------------------------------------------ */
#define LWIP_IPV6_NUM_ADDRESSES         6       /* link-local, then one per advertised prefix */
#define LWIP_IPV6_SCOPES                1
#define LWIP_IPV6_AUTOCONFIG            1       /* SLAAC; identifiers: LWIP_HOOK_ND6_AUTOCONFIG_IID */
#define LWIP_IPV6_DUP_DETECT_ATTEMPTS   1
#define LWIP_IPV6_FORWARD               0
#define LWIP_IPV6_FRAG                  1
#define LWIP_IPV6_REASS                 1
#define IPV6_FRAG_COPYHEADER            1       /* 64-bit pointers do not fit into the header */
#define LWIP_IPV6_MLD                   1
#define MEMP_NUM_MLD6_GROUP             40      /* 5 interfaces x (addresses + mDNS) */
#define LWIP_ND6_NUM_NEIGHBORS          16
#define LWIP_ND6_NUM_DESTINATIONS       16
#define LWIP_ND6_NUM_PREFIXES           8
#define LWIP_ND6_NUM_ROUTERS            4
#define LWIP_ND6_RDNSS_MAX_DNS_SERVERS  2       /* kept by net_ip6.c */
#define LWIP_IPV6_DHCP6                 1       /* stateless: DNS servers when the router asks for it */
#define LWIP_IPV6_DHCP6_STATELESS       1
#define LWIP_DHCP6_MAX_DNS_SERVERS      2

/* ---- DHCP ------------------------------------------------------------------ */
#define LWIP_DHCP                       1
#define LWIP_DHCP_DOES_ACD_CHECK        0
#define LWIP_DHCP_CHECK_LINK_UP         1
#define LWIP_DHCP_GET_NTP_SRV           0

/* ---- DNS ---------------------------------------------------------------------- */
#define LWIP_DNS                        1
#define DNS_TABLE_SIZE                  8
#define DNS_MAX_NAME_LENGTH             256
#define DNS_MAX_SERVERS                 2       /* IPv4 ones, or IPv6 ones when there are none */
#define LWIP_DHCP_MAX_DNS_SERVERS       2
unsigned char cz_net_dns_addrtype(void);        /* SNTP: AAAA first without IPv4 */
#define LWIP_DNS_ADDRTYPE_DEFAULT       cz_net_dns_addrtype()
#define DNS_MAX_RETRIES                 4
#define DNS_LOCAL_HOSTLIST              1
#define DNS_LOCAL_HOSTLIST_IS_DYNAMIC   0
#define DNS_LOCAL_HOSTLIST_INIT         { DNS_LOCAL_HOSTLIST_ELEM("localhost", IPADDR4_INIT_BYTES(127, 0, 0, 1)) }
#define LWIP_DNS_SUPPORT_MDNS_QUERIES   1       /* NAME.local is asked on 224.0.0.251:5353 */
#define LWIP_DNS_SECURE                 (LWIP_DNS_SECURE_RAND_XID | LWIP_DNS_SECURE_NO_MULTIPLE_OUTSTANDING | LWIP_DNS_SECURE_RAND_SRC_PORT)

/* ---- UDP --------------------------------------------------------------------- */
#define LWIP_UDP                        1
#define LWIP_UDPLITE                    0
#define SO_REUSE                        1
#define SO_REUSE_RXTOALL                1

/* ---- TCP ---------------------------------------------------------------------- */
#define LWIP_TCP                        1
#define TCP_MSS                         1460
#define TCP_WND                         (16 * 1024)
#define TCP_SND_BUF                     (16 * 1024)
#define TCP_SND_QUEUELEN                ((4 * TCP_SND_BUF + (TCP_MSS - 1)) / TCP_MSS)
#define TCP_SNDLOWAT                    (TCP_SND_BUF / 2)
#define TCP_QUEUE_OOSEQ                 1
#define TCP_OOSEQ_MAX_PBUFS             8
#define TCP_LISTEN_BACKLOG              1
#define TCP_DEFAULT_LISTEN_BACKLOG      8
#define LWIP_TCP_KEEPALIVE              1
#define LWIP_TCP_TIMESTAMPS             0
#define LWIP_TCP_SACK_OUT               1
#define LWIP_WND_SCALE                  0
#define TCP_OVERSIZE                    TCP_MSS
#define LWIP_ALTCP                      0
#define LWIP_CALLBACK_API               1
#define LWIP_EVENT_API                  0

/* ---- mDNS responder (apps/mdns): HOSTNAME.local and _ssh._tcp ---------------- */
#define LWIP_MDNS_RESPONDER             1
#define MDNS_MAX_SERVICES               2       /* _ssh._tcp, _sftp-ssh._tcp */
#define LWIP_MDNS_SEARCH                0
#define LWIP_NUM_NETIF_CLIENT_DATA      1

/* ---- netif -------------------------------------------------------------------- */
#define LWIP_SINGLE_NETIF               0
#define LWIP_NETIF_HOSTNAME             1
#define LWIP_NETIF_STATUS_CALLBACK      1
#define LWIP_NETIF_LINK_CALLBACK        1
#define LWIP_NETIF_EXT_STATUS_CALLBACK  1       /* mDNS re-announces on address changes */
#define LWIP_NETIF_TX_SINGLE_PBUF       1
#define LWIP_HAVE_LOOPIF                1
#define LWIP_NETIF_LOOPBACK             1
#define LWIP_LOOPBACK_MAX_PBUFS         0
#define LWIP_NETIF_LOOPBACK_MULTITHREADING 0

/* ---- checksums: always generate and verify in software ---------------------- */
#define CHECKSUM_GEN_IP                 1
#define CHECKSUM_GEN_UDP                1
#define CHECKSUM_GEN_TCP                1
#define CHECKSUM_GEN_ICMP               1
#define CHECKSUM_CHECK_IP               1
#define CHECKSUM_CHECK_UDP              1
#define CHECKSUM_CHECK_TCP              1
#define CHECKSUM_CHECK_ICMP             1
#define LWIP_CHECKSUM_ON_COPY           1

/* ---- statistics ------------------------------------------------------------ */
#define LWIP_STATS                      1
#define LWIP_STATS_LARGE                1
#define LWIP_STATS_DISPLAY              0
#define LINK_STATS                      1
#define ETHARP_STATS                    1
#define IP_STATS                        1
#define IPFRAG_STATS                    1
#define ICMP_STATS                      1
#define IP6_STATS                       1
#define ICMP6_STATS                     1
#define ND6_STATS                       1
#define MLD6_STATS                      1
#define IP6_FRAG_STATS                  1
#define UDP_STATS                       1
#define TCP_STATS                       1
#define MEM_STATS                       1
#define MEMP_STATS                      1
#define SYS_STATS                       0
#define MIB2_STATS                      0

/* ---- SNTP app (apps/sntp) ------------------------------------------------- */
void cz_net_sntp_set_time(unsigned int sec, unsigned int us);
#define SNTP_SET_SYSTEM_TIME_US(sec, us) cz_net_sntp_set_time((sec), (us))
#define SNTP_SERVER_DNS                 1
#define SNTP_MAX_SERVERS                1
#define SNTP_STARTUP_DELAY              0
#define SNTP_CHECK_RESPONSE             1
#define SNTP_RECV_TIMEOUT               3000
#define SNTP_RETRY_TIMEOUT              3000
#define SNTP_RETRY_TIMEOUT_EXP          0
#define SNTP_UPDATE_DELAY               3600000

