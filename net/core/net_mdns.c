/* mDNS (RFC 6762) and DNS-SD (RFC 6763) through lwIP's responder
 * (third_party/lwip/src/apps/mdns): every interface answers for
 * HOSTNAME.local (setting net.hostname) and announces the SSH server as
 * _ssh._tcp and _sftp-ssh._tcp, so `ssh user@cardputer.local` works and file
 * managers find the device.  Setting net.mdns (1; 0 = off).
 *
 * The other direction, NAME.local lookups, is dns.c's
 * LWIP_DNS_SUPPORT_MDNS_QUERIES: such names are asked on 224.0.0.251:5353 and
 * the answer comes back by unicast (legacy unicast, RFC 6762 6.7).
 *
 * Both families answer with the A and AAAA records of the interface.  IPv6
 * queries from outside the local network are dropped (RFC 6762 11): with a
 * global address, anybody could ask port 5353 for our services.
 *
 * Power: lwIP joins 224.0.0.251 and ff02::fb; the WiFi chip only passes the
 * groups in use (net_ip6.c: net_mcast_sync, drivers/wifi/cyw43: mcast_list).  Probing and the
 * announcements run for a few seconds after an address change; after that
 * the responder only works when a query arrives. */
#include "net_priv.h"
#include <cz/services.h>
#include <cz/tty.h>
#include <stdio.h>
#include <string.h>
#include "lwip/apps/mdns.h"
#include "lwip/igmp.h"
#include "lwip/prot/iana.h"
#include "lwip/udp.h"

static struct {
    bool inited, on;
    u32  conflicts;
    char name[40];          /* the name in use (after a conflict: NAME-2, ...) */
} M;

static udp_recv_fn mdns_input;

static void local_only(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port)
{
    if (IP_IS_V6(addr) && !net_ip6_is_local(ip_2_ip6(addr)))
        pbuf_free(p);
    else
        mdns_input(arg, pcb, p, addr, port);
}

static void guard_input(void)
{
    for (struct udp_pcb *u = udp_pcbs; u; u = u->next)
        if (u->local_port == LWIP_IANA_PORT_MDNS && u->recv) {
            mdns_input = u->recv;
            udp_recv(u, local_only, u->recv_arg);
        }
}

static void no_txt(struct mdns_service *service, void *ctx)
{
    (void)service;
    (void)ctx;
}

static void add_services(struct netif *nif)
{
    if (!cz_setting_get_int("ssh.enabled", 1))
        return;
    u16 port = (u16)cz_setting_get_int("ssh.port", 22);
    mdns_resp_add_service(nif, M.name, "_ssh", DNSSD_PROTO_TCP, port, no_txt, NULL);
    if (cz_setting_get_int("ssh.sftp", 1))
        mdns_resp_add_service(nif, M.name, "_sftp-ssh", DNSSD_PROTO_TCP, port, no_txt, NULL);
}

/* Another device on the network has our name: take NAME-2, NAME-3, ... */
/* slot: 0 = the host name, n = service n-1.  Renaming restarts the probing. */
static void name_result(struct netif *nif, u8_t result, s8_t slot)
{
    if (result == MDNS_PROBING_SUCCESSFUL) {
        CZ_LOGI(NET_TAG, "mdns: %s.local on %c%c", M.name, nif->name[0], nif->name[1]);
        return;
    }
    M.conflicts++;
    const char *base = cz_setting_get("net.hostname", "cardputer");
    snprintf(M.name, sizeof(M.name), "%.30s-%u", base && *base ? base : "cardputer", (unsigned)M.conflicts + 1);
    CZ_LOGW(NET_TAG, "mdns: name taken on the network, now %s.local", M.name);
    if (slot <= 0)
        mdns_resp_rename_netif(nif, M.name);
    else
        mdns_resp_rename_service(nif, (u8_t)(slot - 1), M.name);
}

/* net_core.c: a new interface (thread context; nothing blocks in lwIP). */
void net_mdns_add_netif(struct netif *nif, const char *hostname)
{
    if (!M.inited) {
        M.inited = true;
        M.on = cz_setting_get_int("net.mdns", 1) != 0;
        if (!M.on)
            return;
        snprintf(M.name, sizeof(M.name), "%s", hostname);
        mdns_resp_register_name_result_cb(name_result);
        mdns_resp_init();
        guard_input();
    }
    if (!M.on || !(nif->flags & NETIF_FLAG_IGMP))
        return;
    err_t e = mdns_resp_add_netif(nif, M.name);
    if (e != ERR_OK) {
        CZ_LOGW(NET_TAG, "mdns: cannot add %c%c (%d)", nif->name[0], nif->name[1], e);
        return;
    }
    add_services(nif);
}

static int cmd_mdns(cz_tty_t *t, int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "announce")) {
        for (net_if_t *ni = net_if_first(); ni; ni = ni->next)
            if (mdns_resp_netif_active(&ni->nif))
                mdns_resp_announce(&ni->nif);
        net_kick();
        return 0;
    }
    if (argc > 1) {
        cz_tty_puts(t, "usage: mdns [announce]\n");
        return 2;
    }
    if (!M.on) {
        cz_tty_printf(t, "mDNS is off (net.mdns=0)\n");
        return 0;
    }
    cz_tty_printf(t, "name     %s.local%s\n", M.name, M.conflicts ? " (renamed after a conflict)" : "");
    for (net_if_t *ni = net_if_first(); ni; ni = ni->next) {
        char ip[16];
        cz_ip_to_str(ip4_addr_get_u32(netif_ip4_addr(&ni->nif)), ip);
        bool on = mdns_resp_netif_active(&ni->nif) != 0;
        cz_tty_printf(t, "%-8s %-15s %s\n", ni->dev->name ? ni->dev->name : "?",
                      !ni->link ? "no link" : ip4_addr_isany_val(*netif_ip4_addr(&ni->nif)) ? "no address" : ip,
                      on ? "answering" : "off");
        for (int i = 0; ni->link && i < LWIP_IPV6_NUM_ADDRESSES; i++) {
            char s[CZ_IPADDR_STRLEN];
            cz_ipaddr_t a = net_from_ip(netif_ip_addr6(&ni->nif, i));
            a.zone = 0;
            if (ip6_addr_isvalid(netif_ip6_addr_state(&ni->nif, i)))
                cz_tty_printf(t, "%-8s %s\n", "", cz_ipaddr_to_str(&a, s));
        }
    }
    if (cz_setting_get_int("ssh.enabled", 1))
        cz_tty_printf(t, "services _ssh._tcp%s port %d\n", cz_setting_get_int("ssh.sftp", 1) ? ", _sftp-ssh._tcp" : "",
                      cz_setting_get_int("ssh.port", 22));
    return 0;
}
CZ_SHELL_CMD(mdns, "mdns [announce] - mDNS name (HOSTNAME.local) and services", cmd_mdns);
