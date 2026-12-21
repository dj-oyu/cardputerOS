#pragma once
#include <cz/net.h>
#include <cz/tty.h>
#include "quickjs.h"

#define NODE_HANDLES 32
typedef struct node_tls node_tls_t;
typedef struct {
    cz_sock_t *sock;
    node_tls_t *tls;
    u32 ticket;
    u16 port;
    bool resolving;
} endpoint_t;

typedef struct {
    cz_sem_t ready;
    cz_tty_t *tty;
    struct node_fs *fs;
    endpoint_t slots[NODE_HANDLES];
    unsigned active;
    struct trust_store *roots;
    node_tls_t *first, *last;
    cz_waitq_t drained;
    bool loading;
} node_io_t;

void *node_buffer(node_io_t *io, void *ptr, size_t size);
JSValue node_fs_start(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args);
JSValue node_fs_complete(JSContext *ctx, node_io_t *io);
void node_fs_shutdown(JSContext *ctx, node_io_t *io);

int node_tls_start(node_io_t *io, endpoint_t *e, bool server, const char *name_or_cert,
                   const char *ca_or_key);
int node_tls_step(endpoint_t *e);
int node_tls_read(node_tls_t *tls, u8 *buf, size_t len);
int node_tls_write(node_tls_t *tls, const u8 *buf, size_t len);
int node_tls_end(node_tls_t *tls);
void node_tls_free(node_tls_t *tls);
void node_tls_roots_free(node_io_t *io);

JSValue node_binding(JSContext *ctx, node_io_t *io);
void node_io_close(node_io_t *io);
