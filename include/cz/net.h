/* Networking (owner: net/core). lwIP (NO_SYS=1) runs in the "net" thread.
 * Because threads are cooperative, the blocking socket API below may be
 * called from any thread (never from IRQ context).                         */
#pragma once
#include <cz/types.h>
#include <cz/kernel.h>   /* cz_sem_t */

/* ---- link layer: drivers (CYW43 WiFi, PV net) register a netif ---------- */
typedef struct cz_netdev {
    const char *name;                 /* "wlan0" */
    u8   mac[6];
    u16  mtu;                         /* 1500 */
    /* Transmit one Ethernet frame (driver copies it). */
    int  (*tx)(struct cz_netdev *dev, const void *frame, size_t len);
    void *priv;
    void *stack_priv;                 /* owned by the network stack */
    /* Addition: wired Ethernet (USB).  The default route prefers a wired
     * interface with an address over WiFi (see cz_net_info). */
    bool wired;
    /* Addition (optional): the multicast MAC addresses the interface should
     * receive, the complete list on every change (IPv4 groups, IPv6 all-nodes,
     * solicited-node and mDNS).  Called by the net thread, may block.  A driver
     * without it must pass all multicast frames. */
    int  (*set_mcast)(struct cz_netdev *dev, const u8 (*macs)[6], int n);
} cz_netdev_t;
int  cz_netdev_register(cz_netdev_t *dev);
/* Drivers call these (thread context, or from IRQ via a deferred queue). */
void cz_netdev_rx(cz_netdev_t *dev, const void *frame, size_t len);
void cz_netdev_link(cz_netdev_t *dev, bool up);   /* starts DHCP on up */

typedef struct {
    bool up;              /* link up */
    bool has_ip;
    u32  ip, netmask, gw, dns;   /* network byte order */
    u8   mac[6];
    u64  rx_packets, tx_packets;
    bool wired;           /* addition: the default interface is wired (USB Ethernet) */
} cz_netinfo_t;
int  cz_net_info(cz_netinfo_t *info);
void cz_ip_to_str(u32 ip_be, char out[16]);

/* ---- name resolution ----------------------------------------------------- */
int  cz_dns_resolve(const char *host, u32 *ip_be, int timeout_ms);
/* Query configured resolvers without issuing a lookup. Zero means unset. */
int  cz_dns_server(unsigned index, u32 *ip_be);

/* ---- blocking TCP sockets -------------------------------------------------- */
typedef struct cz_sock cz_sock_t;
int  cz_tcp_connect(const char *host, u16 port, int timeout_ms, cz_sock_t **out);
int  cz_tcp_listen(u16 port, int backlog, cz_sock_t **out);
int  cz_tcp_accept(cz_sock_t *listener, cz_sock_t **out, int timeout_ms);
/* Returns bytes read (>0), 0 on timeout, -CZ_ECLOSED when peer closed, <0 error. */
ssize_t cz_sock_read(cz_sock_t *s, void *buf, size_t n, int timeout_ms);
/* Writes everything (blocks while the send buffer is full). Returns n or <0. */
ssize_t cz_sock_write(cz_sock_t *s, const void *buf, size_t n);
int  cz_sock_close(cz_sock_t *s);
int  cz_sock_peer(cz_sock_t *s, u32 *ip_be, u16 *port);

/* ---- UDP (for NTP etc.) ---------------------------------------------------- */
typedef struct cz_udp cz_udp_t;
int  cz_udp_open(u16 local_port, cz_udp_t **out);
/* Single consumer. The optional semaphore must outlive the socket.
 * next_size returns -CZ_EAGAIN for an empty queue, 0 for an empty packet. */
int  cz_udp_bind(u32 ip_be, u16 port, cz_sem_t *notify, cz_udp_t **out);
int  cz_udp_bind_ex(u32 ip_be, u16 port, bool reuse, cz_sem_t *notify, cz_udp_t **out);
/* IPv4 addresses in network byte order. Interface 0 selects the default. */
int  cz_udp_membership(cz_udp_t *u, u32 group, u32 iface, bool join);
int  cz_udp_multicast_if(cz_udp_t *u, u32 iface);
int  cz_udp_multicast_loop(cz_udp_t *u, bool loop);
int  cz_udp_ttl(cz_udp_t *u, int ttl, bool multicast);
u16  cz_udp_port(cz_udp_t *u);
int  cz_udp_next_size(cz_udp_t *u);
int  cz_udp_peer(cz_udp_t *u, u32 ip_be, u16 port); /* port 0 disconnects */
int  cz_udp_sendto(cz_udp_t *u, u32 ip_be, u16 port, const void *buf, size_t n);
ssize_t cz_udp_recvfrom(cz_udp_t *u, void *buf, size_t n, u32 *ip_be, u16 *port, int timeout_ms);
int  cz_udp_close(cz_udp_t *u);

/* ---- misc ------------------------------------------------------------------ */
int  cz_ping(u32 ip_be, int timeout_ms, u32 *rtt_us);
int  cz_sntp_sync(const char *server, int timeout_ms);   /* sets wall clock */

/* ===================== additions (net/core) ================================= *
 * Semantics of the API above, as implemented by net/core:
 *  - timeout_ms: -1 = wait forever, 0 = poll (do not block), >0 = milliseconds.
 *  - All functions may be called from any thread (never from IRQ context).
 *  - cz_tcp_connect: host is a dotted quad or a DNS name. Errors:
 *    -CZ_ECONNREFUSED (RST), -CZ_ETIMEDOUT, -CZ_EHOSTUNREACH (no route / no DNS
 *    server), -CZ_ENOENT (name not found), -CZ_ENOMEM.
 *  - cz_tcp_accept returns 0 and *out, -CZ_ETIMEDOUT, or -CZ_ECLOSED when the
 *    listener was closed by another thread.
 *  - cz_sock_read returns queued data first, then -CZ_ECLOSED after the peer's
 *    FIN, or the connection error (-CZ_ECONNRESET, -CZ_ETIMEDOUT...).
 *  - cz_sock_close is graceful (pending data is still sent, then FIN). It may
 *    be called while another thread is blocked on the socket: that thread
 *    returns -CZ_ECLOSED and the memory is released afterwards.
 *  - New sockets have Nagle disabled (TCP_NODELAY), good for SSH.
 *  - cz_udp_recvfrom returns the datagram length (truncated to n) or
 *    -CZ_ETIMEDOUT. Broadcast (255.255.255.255) is allowed in cz_udp_sendto.
 *  - cz_ping returns 0 and the round trip time, -CZ_ETIMEDOUT or
 *    -CZ_EHOSTUNREACH (no route).
 *  - cz_netdev_link(up) starts DHCP (unless cz_net_set_static); after a link
 *    loss the lease is kept for 30 s (short WiFi drops keep TCP sessions),
 *    then released. cz_net_info returns -CZ_ENODEV without a netdev.
 *  - cz_sntp_sync(NULL, ...) uses settings "net.ntp_server" (pool.ntp.org);
 *    it sets the wall clock and the RTC (cz_rtc_set).
 *  - IPs are u32 in network byte order (first octet in the lowest byte). */

/* Driver helper callable from IRQ handlers: the frame is copied into a small
 * ring and handed to the stack by the net thread. [IRQ-safe] */
void cz_netdev_rx_irq(cz_netdev_t *dev, const void *frame, size_t len);

/* Block until the default interface has an IPv4 address (DHCP lease).
 * Returns 0 or -CZ_ETIMEDOUT. */
int  cz_net_wait_ip(int timeout_ms);
/* Static IPv4 configuration of interface `ifname` (NULL = default netdev).
 * ip = 0 switches back to DHCP. dns != 0 also sets DNS server 0. */
int  cz_net_set_static(const char *ifname, u32 ip_be, u32 netmask_be, u32 gw_be, u32 dns_be);
/* Parse a dotted quad. Returns 0 and *ip_be, or -CZ_EINVAL. */
int  cz_ip_from_str(const char *s, u32 *ip_be);

/* Abortive close: sends RST, discards pending data, frees the socket. */
int  cz_sock_abort(cz_sock_t *s);
/* Half close: send FIN after pending data; reading stays possible. */
int  cz_sock_shutdown(cz_sock_t *s);
/* Bytes that cz_sock_read can return without blocking. */
size_t cz_sock_avail(cz_sock_t *s);
/* A connected TCP stream with no queued data, FIN, local shutdown or error. */
bool cz_sock_idle(cz_sock_t *s);
/* From another thread than the one that uses it: the connection is reset, and what waits on it or uses it later gets
 * -CZ_ECANCELED.  Its owner still closes it. */
void cz_sock_cancel(cz_sock_t *s);
/* Nagle on/off (default: nodelay = true). */
int  cz_sock_set_nodelay(cz_sock_t *s, bool nodelay);
/* TCP keepalive: probe after idle_s seconds of silence (0 = off). */
int  cz_sock_set_keepalive(cz_sock_t *s, int idle_s);
/* Optional: semaphore posted whenever the socket becomes readable, gets an
 * incoming connection (listener), gets send buffer space back, is closed by
 * the peer or fails. Lets one thread wait for several event sources (e.g.
 * keyboard + socket). NULL to remove. */
void cz_sock_set_notify(cz_sock_t *s, cz_sem_t *sem);
/* Also OR bits into a shared ready mask before posting. Cooperative network
 * core only. Keep the mask alive until detached with cz_sock_set_notify. */
void cz_sock_set_notify_bits(cz_sock_t *s, cz_sem_t *sem, u32 *ready, u32 bits);
/* Event-driven IPv4. DNS returns 0 for immediate success, -CZ_EAGAIN
 * with a ticket otherwise. Finish or cancel before freeing the semaphore.
 * A successful start owns a socket even while status returns -CZ_EAGAIN. */
int cz_dns_start(const char *host, cz_sem_t *notify, u32 *ticket, u32 *ip_be);
int cz_dns_finish(u32 ticket, u32 *ip_be); /* NULL cancels */
int cz_tcp_start(u32 ip_be, u16 port, cz_sock_t **out);
int cz_tcp_status(cz_sock_t *s);
int cz_tcp_bind_listen(u32 ip_be, u16 port, int backlog, cz_sock_t **out);
/* Positive progress, -CZ_EAGAIN until send space returns, or another error. */
ssize_t cz_sock_try_write(cz_sock_t *s, const void *buf, size_t n);
int  cz_sock_local(cz_sock_t *s, u32 *ip_be, u16 *port);

/* Counters for status displays / leak checks. */
typedef struct {
    int  tcp_socks, udp_socks;       /* open cz_sock_t / cz_udp_t handles */
    int  tcp_pcbs_active, tcp_pcbs_listen, tcp_pcbs_timewait;
    u32  pbuf_pool_used, pbuf_pool_avail;
    u32  mem_used;                    /* lwIP heap bytes in use */
    u64  rx_frames, tx_frames, rx_dropped, tx_dropped;
    u64  net_wakeups;                 /* net thread wakeups (power debugging) */
} cz_net_stats_t;
int  cz_net_stats(cz_net_stats_t *st);

/* ===================== IPv6 (additions, net/core) ============================ *
 * The stack is dual: names are resolved to both families, cz_tcp_connect tries
 * IPv6 first when the network has it and falls back to IPv4 after 250 ms (or at
 * once on an error), and cz_tcp_listen accepts both.  Literals: "fe80::1%wlan0",
 * "[2001:db8::1]", "::1".  Setting net.ipv6 (1; 0 = off).
 *
 * The calls above with u32 addresses are IPv4 only:
 *  - cz_sock_peer / cz_sock_local return 0 and *ip_be = 0 for an IPv6
 *    connection (the port is right): use cz_sock_peer_ip / cz_sock_local_ip.
 *  - cz_udp_recvfrom returns the datagram of an IPv6 sender with *ip_be = 0.
 *  - cz_dns_resolve asks for A records only; an IPv6 literal is -CZ_ENOENT.
 *  - cz_net_info, cz_net_wait_ip: the IPv4 address (cz_net_info6, cz_net_wait_any).
 *
 * Incoming TCP connections over IPv6 are accepted from the local network only
 * (link-local, unique local, or the /64 of one of our addresses) unless
 * net.ipv6_inbound=1: with IPv6 there is no NAT between us and the internet. */
typedef struct {
    u8 family;            /* 0 = none, 4, 6 */
    u8 zone;              /* link-local addresses: interface index, 0 = default */
    u8 rsv[2];
    union {
        u32 v4;           /* network byte order, as above */
        u8  v6[16];
    };
} cz_ipaddr_t;

#define CZ_IPADDR_STRLEN 64
/* RFC 5952 text ("2001:db8::1", "fe80::1%wlan0", "192.0.2.1"); returns out. */
char *cz_ipaddr_to_str(const cz_ipaddr_t *a, char out[CZ_IPADDR_STRLEN]);
/* Either family, brackets and %zone allowed. 0 or -CZ_EINVAL. */
int  cz_ipaddr_from_str(const char *s, cz_ipaddr_t *out);
bool cz_ipaddr_eq(const cz_ipaddr_t *a, const cz_ipaddr_t *b);
cz_ipaddr_t cz_ipaddr_v4(u32 ip_be);
/* Split "host", "host:port", "[v6]", "[v6]:port" or a bare IPv6 literal; the
 * host comes without brackets.  *port is left alone when none is given.
 * 0 or -CZ_EINVAL. */
int  cz_split_hostport(const char *s, char *host, size_t hostlen, u16 *port);

/* All addresses of a name in the order to try them (one per family, literals
 * as they are).  family: 0 = both, 4, 6.  Returns the count (> 0) or < 0 as
 * cz_dns_resolve. */
int  cz_dns_resolve_all(const char *host, int family, cz_ipaddr_t *out, int max, int timeout_ms);
int  cz_tcp_connect_ip(const cz_ipaddr_t *ip, u16 port, int timeout_ms, cz_sock_t **out);
int  cz_sock_peer_ip(cz_sock_t *s, cz_ipaddr_t *ip, u16 *port);
int  cz_sock_local_ip(cz_sock_t *s, cz_ipaddr_t *ip, u16 *port);
int  cz_udp_sendto_ip(cz_udp_t *u, const cz_ipaddr_t *ip, u16 port, const void *buf, size_t n);
ssize_t cz_udp_recvfrom_ip(cz_udp_t *u, void *buf, size_t n, cz_ipaddr_t *ip, u16 *port, int timeout_ms);
/* True when packets to ip stay on this device: loopback, "any", the address of an interface. */
bool cz_net_is_own(const cz_ipaddr_t *ip);
int  cz_ping_ip(const cz_ipaddr_t *ip, int timeout_ms, u32 *rtt_us);

/* IPv6 state of the default interface (a struct of its own: cz_netinfo_t keeps
 * its size for ELF apps already built). */
#define CZ_NET6_ADDRS 6
typedef struct {
    bool enabled;                     /* net.ipv6 */
    bool has_ip6;                     /* a global or unique local address */
    bool has_router;                  /* a default router */
    int  naddr;
    cz_ipaddr_t addr[CZ_NET6_ADDRS];  /* usable addresses: global, unique local, link-local */
    cz_ipaddr_t gw;                   /* family 0 = none */
    int  ndns;
    cz_ipaddr_t dns[2];               /* from the router or DHCPv6; asked when IPv4 gave none */
    u16  mtu;
} cz_netinfo6_t;
int  cz_net_info6(cz_netinfo6_t *info);
/* Block until the default interface has an IPv4 or a routable IPv6 address. */
int  cz_net_wait_any(int timeout_ms);
