#ifdef CZ_OXIDE_SHELL
#include "io.h"
#include <cz/mem.h>
#include <cz/utf8.h>
#include <cz/vfs.h>
#include <string.h>

/* All handles belong to one VM. No JS values cross the network callbacks. */
_Static_assert(NODE_HANDLES <= 32, "one bit per handle");

static u32 slot_bit(node_io_t *io, endpoint_t *e)
{
    return 1u << (e - io->slots);
}

static void watch_tcp(node_io_t *io, endpoint_t *e)
{
    cz_sock_set_notify_bits(e->sock, &io->ready, &io->pending, slot_bit(io, e));
}

static void drop(node_io_t *io, endpoint_t *e, bool abort)
{
    if (e->tls) node_tls_free(e->tls);
    if (e->resolving) cz_dns_finish(e->ticket, NULL);
    if (e->udp) cz_udp_close(e->udp);
    if (e->sock) {
        cz_sock_set_notify(e->sock, NULL);
        if (abort) cz_sock_abort(e->sock);
        else cz_sock_close(e->sock);
    }
    /* A full table can leave an accepted connection queued with no further
     * network edge. Retry those listeners when a slot actually becomes free. */
    u32 bit = slot_bit(io, e);
    io->pending = (io->pending | io->stalled_accept) & ~bit;
    io->stalled_accept = 0;
    io->resolving_tcp &= ~bit;
    if (e->unref) io->unreferenced--;
    *e = (endpoint_t){0};
    io->active--;
}

void node_io_close(node_io_t *io)
{
    node_buffer(io, io->rx, 0);
    io->rx = NULL;
    for (int i = 0; i < NODE_HANDLES; i++) {
        endpoint_t *e = &io->slots[i];
        if (e->resolving || e->sock || e->udp) drop(io, e, true);
    }
    node_tls_roots_free(io);
}

static int free_slot(node_io_t *io)
{
    int i = 0;
    while (i < NODE_HANDLES && (io->slots[i].sock || io->slots[i].udp || io->slots[i].resolving)) i++;
    return i;
}

static int open_endpoint(node_io_t *io, const char *host, int port, endpoint_t *listener, bool listen)
{
    int i = free_slot(io);
    if (i == NODE_HANDLES) {
        if (!listener) return -CZ_ENOMEM;
        io->stalled_accept |= slot_bit(io, listener);
        return 0;
    }
    endpoint_t *e = &io->slots[i];
    int rc;
    u32 ip;
    if (listener) {
        rc = cz_tcp_accept(listener->sock, &e->sock, 0);
        if (rc == -CZ_ETIMEDOUT) return 0;
    } else if (listen) {
        if (cz_ip_from_str(host, &ip)) return -CZ_EINVAL;
        rc = cz_tcp_bind_listen(ip, port, 8, &e->sock);
    } else {
        e->port = port;
        rc = cz_dns_start(host, &io->ready, &e->ticket, &ip);
        if (rc == -CZ_EAGAIN) {
            e->resolving = true;
            io->resolving_tcp |= slot_bit(io, e);
            rc = 0;
        } else if (!rc) {
            rc = cz_tcp_start(ip, port, &e->sock);
        }
    }
    if (rc) return rc;
    if (e->sock) watch_tcp(io, e);
    io->active++;
    return i + 1;
}

static int bind_udp(node_io_t *io, const char *host, int port, bool reuse)
{
    int i = free_slot(io);
    u32 ip;
    if (i == NODE_HANDLES) return -CZ_ENOMEM;
    if (cz_ip_from_str(host, &ip)) return -CZ_EINVAL;
    int rc = cz_udp_bind_ex(ip, port, reuse, &io->ready, &io->slots[i].udp);
    if (rc) return rc;
    io->active++;
    return i + 1;
}

/* Zero means an immediate address, a positive number is a pending slot. */
static int lookup_start(node_io_t *io, const char *host, u32 *ip)
{
    int i = free_slot(io);
    if (i == NODE_HANDLES) return -CZ_ENOMEM;
    endpoint_t *slot = &io->slots[i];
    int rc = cz_dns_start(host, &io->ready, &slot->ticket, ip);
    if (rc != -CZ_EAGAIN) return rc;
    slot->port = 0;
    slot->resolving = true;
    io->active++;
    return i + 1;
}

static int lookup_finish(node_io_t *io, endpoint_t *e, u32 *ip)
{
    int rc = cz_dns_finish(e->ticket, ip);
    if (rc != -CZ_EAGAIN) {
        e->resolving = false;
        drop(io, e, false);
    }
    return rc;
}

static int recv_udp(node_io_t *io, cz_udp_t *udp, u8 **data, u32 *ip, u16 *port)
{
    int n = cz_udp_next_size(udp);
    if (n < 0) return n;
    *data = n ? node_buffer(io, NULL, n) : NULL;
    if (n && !*data) return -CZ_ENOMEM;
    return cz_udp_recvfrom(udp, *data, n, ip, port, 0);
}

static int connected(node_io_t *io, endpoint_t *e)
{
    if (e->resolving) {
        u32 ip;
        int rc = cz_dns_finish(e->ticket, &ip);
        if (rc == -CZ_EAGAIN) return 0;
        e->resolving = false;
        io->resolving_tcp &= ~slot_bit(io, e);
        if (!rc) rc = cz_tcp_start(ip, e->port, &e->sock);
        if (rc) {
            drop(io, e, true);
            return rc;
        }
        watch_tcp(io, e);
    }
    int rc = cz_tcp_status(e->sock);
    return rc == -CZ_EAGAIN ? 0 : rc ? rc : 1;
}

static u32 tcp_ready(node_io_t *io)
{
    u32 pending = io->pending | io->resolving_tcp;
    io->pending = 0;
    return pending;
}

static int tcp_read(node_io_t *io, endpoint_t *e)
{
    if (!io->rx) io->rx = node_buffer(io, NULL, 4096);
    if (!io->rx) return -CZ_ENOMEM;
    return e->tls ? node_tls_read(e->tls, io->rx, 4096) : cz_sock_read(e->sock, io->rx, 4096, 0);
}

static int tcp_write(endpoint_t *e, const u8 *bytes, size_t n)
{
    int rc = e->tls ? node_tls_write(e->tls, bytes, n) : cz_sock_try_write(e->sock, bytes, n);
    return rc == -CZ_EAGAIN ? 0 : rc;
}

#include "../oxide/net.inc"
#endif
