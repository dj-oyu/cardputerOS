#pragma once
#include <cz/net.h>
#include "quickjs.h"

#define NODE_HANDLES 32
typedef struct {
    cz_sock_t *sock;
    u32 ticket;
    u16 port;
    bool resolving;
} endpoint_t;

typedef struct {
    cz_sem_t ready;
    endpoint_t slots[NODE_HANDLES];
    unsigned active;
} node_io_t;

JSValue node_binding(JSContext *ctx, node_io_t *io);
void node_io_close(node_io_t *io);
