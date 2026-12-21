#ifdef CZ_NODE
#include "io.h"
#include <string.h>

/* All handles belong to one VM. No JS values cross the network callbacks. */
static void drop(node_io_t *io, endpoint_t *e, bool abort)
{
    if (e->tls) node_tls_free(e->tls);
    if (e->resolving) cz_dns_finish(e->ticket, NULL);
    if (e->sock) {
        cz_sock_set_notify(e->sock, NULL);
        if (abort) cz_sock_abort(e->sock);
        else cz_sock_close(e->sock);
    }
    *e = (endpoint_t){0};
    io->active--;
}

void node_io_close(node_io_t *io)
{
    for (int i = 0; i < NODE_HANDLES; i++) {
        endpoint_t *e = &io->slots[i];
        if (e->resolving || e->sock) drop(io, e, true);
    }
    node_tls_roots_free(io);
}

static int open_endpoint(node_io_t *io, const char *host, int port, cz_sock_t *listener, bool listen)
{
    int i = 0;
    while (i < NODE_HANDLES && (io->slots[i].sock || io->slots[i].resolving)) i++;
    if (i == NODE_HANDLES) return listener ? 0 : -CZ_ENOMEM;
    endpoint_t *e = &io->slots[i];
    int rc;
    u32 ip;
    if (listener) {
        rc = cz_tcp_accept(listener, &e->sock, 0);
        if (rc == -CZ_ETIMEDOUT) return 0;
    } else if (listen) {
        if (cz_ip_from_str(host, &ip)) return -CZ_EINVAL;
        rc = cz_tcp_bind_listen(ip, port, 8, &e->sock);
    } else {
        e->port = port;
        rc = cz_dns_start(host, &io->ready, &e->ticket, &ip);
        if (rc == -CZ_EAGAIN) {
            e->resolving = true;
            rc = 0;
        } else if (!rc) {
            rc = cz_tcp_start(ip, port, &e->sock);
        }
    }
    if (rc) return rc;
    if (e->sock) cz_sock_set_notify(e->sock, &io->ready);
    io->active++;
    return i + 1;
}

static JSValue address(JSContext *ctx, u32 ip)
{
    char buf[16];
    cz_ip_to_str(ip, buf);
    return JS_NewString(ctx, buf);
}

static int connected(node_io_t *io, endpoint_t *e)
{
    if (e->resolving) {
        u32 ip;
        int rc = cz_dns_finish(e->ticket, &ip);
        if (rc == -CZ_EAGAIN) return 0;
        e->resolving = false;
        if (!rc) rc = cz_tcp_start(ip, e->port, &e->sock);
        if (rc) {
            io->active--;
            return rc;
        }
        cz_sock_set_notify(e->sock, &io->ready);
    }
    int rc = cz_tcp_status(e->sock);
    return rc == -CZ_EAGAIN ? 0 : rc ? rc : 1;
}

static JSValue dispatch(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args,
                        int magic, void *opaque)
{
    node_io_t *io = opaque;
    if (argc < 2 || !JS_IsString(args[0])) return JS_ThrowTypeError(ctx, "invalid I/O operation");
    const char *op = JS_ToCString(ctx, args[0]);
    if (!op) return JS_EXCEPTION;
    JSValue result = JS_EXCEPTION;
    int rc = -CZ_EINVAL;
    if (!strcmp(op, "fs") || !strcmp(op, "fsComplete")) {
        bool submit = !strcmp(op, "fs");
        JS_FreeCString(ctx, op);
        return submit ? node_fs_start(ctx, io, argc, args) : node_fs_complete(ctx, io);
    }
    if (!strcmp(op, "encode") && JS_IsString(args[1])) {
        size_t n;
        const char *s = JS_ToCStringLen(ctx, &n, args[1]);
        if (s) {
            result = JS_NewUint8ArrayCopy(ctx, (const u8 *)s, n);
            JS_FreeCString(ctx, s);
        }
        goto out;
    }
    if (!strcmp(op, "decode")) {
        size_t n;
        u8 *p = JS_GetUint8Array(ctx, &n, args[1]);
        if (p) result = JS_NewStringLen(ctx, (const char *)p, n);
        goto out;
    }
    if (!JS_IsNumber(args[1])) goto number;
    int32_t id;
    if (JS_ToInt32(ctx, &id, args[1])) goto out;
    if (!strcmp(op, "connect") || !strcmp(op, "listen") || !strcmp(op, "lookup")) {
        if (argc < 3 || !JS_IsString(args[2]) || id < 0 || id > 65535) goto number;
        size_t n;
        const char *host = JS_ToCStringLen(ctx, &n, args[2]);
        if (!host) goto out;
        if (n == strlen(host) && !strcmp(op, "lookup")) {
            int i = 0;
            while (i < NODE_HANDLES && (io->slots[i].sock || io->slots[i].resolving)) i++;
            rc = -CZ_ENOMEM;
            if (i < NODE_HANDLES) {
                endpoint_t *slot = &io->slots[i];
                u32 ip;
                rc = cz_dns_start(host, &io->ready, &slot->ticket, &ip);
                if (!rc) {
                    result = address(ctx, ip);
                    JS_FreeCString(ctx, host);
                    goto out;
                }
                if (rc == -CZ_EAGAIN) {
                    slot->port = 0;
                    slot->resolving = true;
                    io->active++;
                    rc = i + 1;
                }
            }
        } else if (n == strlen(host)) rc = open_endpoint(io, host, id, NULL, !strcmp(op, "listen"));
        JS_FreeCString(ctx, host);
        goto number;
    }
    if (id < 1 || id > NODE_HANDLES) goto number;
    endpoint_t *e = &io->slots[id - 1];
    if (!e->sock && !e->resolving) goto number;
    if (!strcmp(op, "close") || !strcmp(op, "abort")) {
        drop(io, e, !strcmp(op, "abort"));
        rc = 0;
    } else if (!strcmp(op, "resolved") && e->resolving && !e->port) {
        u32 ip;
        rc = cz_dns_finish(e->ticket, &ip);
        if (rc == -CZ_EAGAIN) rc = 0;
        else {
            e->resolving = false;
            io->active--;
            if (!rc) {
                result = address(ctx, ip);
                goto out;
            }
        }
    } else if (!strcmp(op, "status")) rc = connected(io, e);
    else if (!e->sock) rc = -CZ_EAGAIN;
    else if ((!strcmp(op, "tlsClient") || !strcmp(op, "tlsServer")) && argc == 4 &&
             JS_IsString(args[2]) && (JS_IsString(args[3]) || JS_IsUndefined(args[3]))) {
        size_t alen, blen;
        const char *a = JS_ToCStringLen(ctx, &alen, args[2]);
        if (!a) goto out;
        const char *b = JS_IsUndefined(args[3]) ? NULL : JS_ToCStringLen(ctx, &blen, args[3]);
        if (!b && !JS_IsUndefined(args[3])) {
            JS_FreeCString(ctx, a);
            goto out;
        }
        if (alen == strlen(a) && (!b || blen == strlen(b)))
            rc = node_tls_start(io, e, !strcmp(op, "tlsServer"), a, b);
        JS_FreeCString(ctx, a);
        JS_FreeCString(ctx, b);
    } else if (!strcmp(op, "handshake") && e->tls) rc = node_tls_step(e);
    else if (!strcmp(op, "port")) {
        u16 port;
        rc = cz_sock_local(e->sock, NULL, &port);
        if (!rc) rc = port;
    } else if (!strcmp(op, "accept")) rc = open_endpoint(io, NULL, 0, e->sock, false);
    else if (!strcmp(op, "end")) rc = e->tls ? node_tls_end(e->tls) : cz_sock_shutdown(e->sock);
    else if (!strcmp(op, "read")) {
        u8 buf[4096];
        rc = e->tls ? node_tls_read(e->tls, buf, sizeof(buf)) : cz_sock_read(e->sock, buf, sizeof(buf), 0);
        if (rc > 0) {
            result = JS_NewUint8ArrayCopy(ctx, buf, rc);
            goto out;
        }
        if (rc == -CZ_ECLOSED) {
            result = JS_NULL;
            goto out;
        }
    } else if (!strcmp(op, "write") && argc == 4 && JS_IsNumber(args[3])) {
        uint32_t offset;
        size_t n;
        if (JS_ToUint32(ctx, &offset, args[3])) goto out;
        u8 *p = JS_GetUint8Array(ctx, &n, args[2]);
        if (!p) goto out;
        if (offset < n) rc = e->tls ? node_tls_write(e->tls, p + offset, n - offset)
                                    : cz_sock_try_write(e->sock, p + offset, n - offset);
        if (rc == -CZ_EAGAIN) rc = 0;
    }
number:
    result = JS_NewInt32(ctx, rc);
out:
    JS_FreeCString(ctx, op);
    return result;
}

JSValue node_binding(JSContext *ctx, node_io_t *io)
{
    return JS_NewCClosure(ctx, dispatch, "io", NULL, 2, 0, io);
}
#endif
