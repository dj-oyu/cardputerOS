#pragma once
#include <cz/net.h>
#include <cz/tty.h>
#ifdef CZ_NODE
#include "quickjs.h"

JSValue cz_node_decode(JSContext *ctx, const char *buf, size_t len);
JSValue cz_node_byte_string(JSContext *ctx, const uint8_t *src, size_t len, int mode);
bool cz_node_valid_text(const uint8_t *src, size_t len, bool ascii);
JSValue node_buffer_numbers(JSContext *ctx);
JSValue node_memory_usage(JSContext *ctx, bool rss_only);
JSValue node_web_streams(JSContext *ctx);
JSValue node_perf_hooks(JSContext *ctx);
JSValue node_util_types(JSContext *ctx);

#endif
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
#ifdef CZ_OXIDE_SHELL
    size_t budget, used;
#else
    JSClassID hash_class;
    JSClassID codec_class;
#endif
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
#ifdef CZ_NODE
JSValue node_take_bytes(JSContext *ctx, node_io_t *io, u8 **data, size_t size);
JSValue node_fs_pack(JSContext *ctx, node_io_t *io, JSValueConst *args);
JSValue node_fs_start(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args, bool sync);
JSValue node_fs_complete(JSContext *ctx, node_io_t *io);
void node_fs_shutdown(JSContext *ctx, node_io_t *io);

#endif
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

#ifdef CZ_NODE
JSValue node_binding(JSContext *ctx, node_io_t *io);
JSValue node_crypto(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args);
JSValue node_codec(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args);
JSValue node_ws(JSContext *ctx, JSValueConst input, JSValueConst mode);
JSValue node_base64(JSContext *ctx, JSValueConst input);
JSValue node_utf8(JSContext *ctx, JSValueConst input, bool measure);
JSValue node_write_text(JSContext *ctx, JSValueConst *args, bool fill);
JSValue node_swap(JSContext *ctx, JSValueConst view, JSValueConst width);
JSValue node_http_scan(JSContext *ctx, JSValueConst bytes, JSValueConst offset, bool chunks, bool head);
#endif
void node_io_close(node_io_t *io);
