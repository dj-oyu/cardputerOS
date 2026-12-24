#pragma once
#include <cz/net.h>
#include <cz/tty.h>
#define NODE_HANDLES 32
typedef struct node_tls node_tls_t;
typedef struct {
    cz_sock_t *sock;
    cz_udp_t *udp;
    node_tls_t *tls;
    u32 ticket;
    u16 port;
    bool resolving, idle, unref;
} endpoint_t;

typedef struct {
    cz_sem_t ready;
    u32 pending, resolving_tcp, stalled_accept;
    size_t budget, used;
    cz_tty_t *tty;
    struct node_fs *fs;
    u8 *rx;
    endpoint_t slots[NODE_HANDLES];
    unsigned active, unreferenced;
    struct trust_store *roots;
    node_tls_t *first, *last;
    cz_waitq_t drained;
    bool loading;
} node_io_t;

void *node_buffer(node_io_t *io, void *ptr, size_t size);
int node_tls_start(node_io_t *io, endpoint_t *e, bool server, const char *name_or_cert,
                   const char *ca_or_key);
int node_tls_step(endpoint_t *e);
bool node_tls_idle(node_tls_t *tls);
bool node_tls_checkout(node_io_t *io, node_tls_t *tls);
int node_tls_checked(endpoint_t *e);
int node_tls_read(node_tls_t *tls, u8 *buf, size_t len);
int node_tls_write(node_tls_t *tls, const u8 *buf, size_t len);
int node_tls_end(node_tls_t *tls);
void node_tls_free(node_tls_t *tls);
void node_tls_roots_free(node_io_t *io);

void node_io_close(node_io_t *io);
