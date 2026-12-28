/* Included by node/io.c. Operation order matches events.js. */
#include "io.h"
enum { READY, CONNECT, LISTEN, ACCEPT, STATUS, READ_TCP, WRITE_TCP, END_TCP,
       CLOSE_TCP, ABORT_TCP, REF_TCP, UNREF_TCP, LOCAL, PEER, TLS_CLIENT,
       TLS_SERVER, HANDSHAKE, CHECKED, POOL, REUSE };

enum { DNS_SERVER = 20, LOOKUP, RESOLVED, UDP_BIND, UDP_PORT, UDP_READ, UDP_PEER, UDP_SEND,
       UDP_LOOP, UDP_TTL, UDP_MCAST_TTL, UDP_IFACE, UDP_JOIN, UDP_LEAVE };



int oxide_socket(int op, int id, const char *a, const char *b, const u8 *data,
              size_t n, const u8 **rx, char *addr, int value)
{
    node_io_t *io = oxide_io();
    if (op == READY) return (int)tcp_ready(io);
    if (op == CONNECT || op == LISTEN)
        return a && id >= 0 && id <= 65535 ? open_endpoint(io, a, id, NULL, op == LISTEN) : -CZ_EINVAL;
    u32 ip, iface;
    if (op == DNS_SERVER) {
        if (id < 0 || cz_dns_server(id, &ip)) return -CZ_EINVAL;
        if (ip) cz_ip_to_str(ip, addr);
        return 0;
    }
    if (op == LOOKUP) {
        if (!a) return -CZ_EINVAL;
        int rc = lookup_start(io, a, &ip);
        if (!rc) cz_ip_to_str(ip, addr);
        return rc;
    }
    if (op == UDP_BIND)
        return a && id >= 0 && id <= 65535 ? bind_udp(io, a, id, value != 0) : -CZ_EINVAL;
    if (id < 1 || id > NODE_HANDLES) return -CZ_EINVAL;
    endpoint_t *e = &io->slots[id - 1];
    if (!e->sock && !e->resolving && !e->udp) return -CZ_EINVAL;
    if (op == CLOSE_TCP || op == ABORT_TCP) {
        drop(io, e, op == ABORT_TCP);
        return 0;
    }
    if (op == REF_TCP || op == UNREF_TCP) {
        if (e->unref != (op == UNREF_TCP)) {
            e->unref = op == UNREF_TCP;
            if (e->unref) io->unreferenced++;
            else io->unreferenced--;
        }
        return 0;
    }
    if (op == RESOLVED && e->resolving && !e->port) {
        int rc = lookup_finish(io, e, &ip);
        if (!rc) cz_ip_to_str(ip, addr);
        return rc == -CZ_EAGAIN ? 0 : rc;
    }
    if (e->udp) {
        switch (op) {
        case UDP_PORT: return cz_udp_port(e->udp);
        case UDP_READ: {
            u8 *packet = NULL;
            u16 port;
            int got = recv_udp(io, e->udp, &packet, &ip, &port);
            if (got < 0) {
                node_buffer(io, packet, 0);
                return got == -CZ_EAGAIN ? 0 : got;
            }
            memcpy(addr, &ip, 4);
            memcpy(addr + 4, &port, 2);
            *rx = packet;
            return got + 1; /* Distinguish an empty packet from no packet. */
        }
        case UDP_LOOP: return cz_udp_multicast_loop(e->udp, value != 0);
        case UDP_TTL: case UDP_MCAST_TTL: return cz_udp_ttl(e->udp, value, op == UDP_MCAST_TTL);
        case UDP_PEER: case UDP_SEND:
            if (!a || cz_ip_from_str(a, &ip) || value < 0 || value > 65535) return -CZ_EINVAL;
            return op == UDP_PEER ? cz_udp_peer(e->udp, ip, value) : cz_udp_sendto(e->udp, ip, value, data, n);
        case UDP_IFACE: case UDP_JOIN: case UDP_LEAVE:
            if (!a || !b || cz_ip_from_str(a, &ip) || cz_ip_from_str(b, &iface)) return -CZ_EINVAL;
            if (op == UDP_IFACE) return cz_udp_multicast_if(e->udp, ip);
            return cz_udp_membership(e->udp, ip, iface, op == UDP_JOIN);
        default: return -CZ_EINVAL;
        }
    }
    if (op == STATUS) return connected(io, e);
    if (!e->sock) return -CZ_EAGAIN;
    switch (op) {
    case ACCEPT: return open_endpoint(io, NULL, 0, e, false);
    case READ_TCP: {
        int rc = tcp_read(io, e);
        *rx = io->rx;
        return rc == -CZ_ECLOSED ? 0x10000 : rc;
    }
    case WRITE_TCP: return n ? tcp_write(e, data, n) : 0;
    case END_TCP: return e->tls ? node_tls_end(e->tls) : cz_sock_shutdown(e->sock);
    case LOCAL: case PEER: {
        u32 ip;
        u16 port;
        int rc = op == PEER ? cz_sock_peer(e->sock, &ip, &port) : cz_sock_local(e->sock, &ip, &port);
        if (rc || !port) return 0;
        cz_ip_to_str(ip, addr);
        return port;
    }
    case TLS_SERVER: case TLS_CLIENT:
        return a ? node_tls_start(io, e, op == TLS_SERVER, a, b) : -CZ_EINVAL;
    case HANDSHAKE: return e->tls ? node_tls_step(e) : -CZ_EINVAL;
    case CHECKED: return e->tls ? node_tls_checked(e) : -CZ_EINVAL;
    case POOL: case REUSE: {
        bool idle = op == POOL;
        if (e->idle == idle || !cz_sock_idle(e->sock) ||
            (e->tls && !(idle ? node_tls_idle(e->tls) : node_tls_checkout(io, e->tls)))) return 0;
        e->idle = idle;
        return 1;
    }
    default: return -CZ_EINVAL;
    }
}
