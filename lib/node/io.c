#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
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

#ifdef CZ_NODE
static void *resize_bytes(JSRuntime *rt, void *opaque, void *ptr, size_t size)
{
    return node_buffer(opaque, ptr, size);
}

/* Only the VM thread transfers ownership. The runner (including io) outlives
 * JS_FreeRuntime. Keep the original allocation charged until the last view
 * is released, even if the ArrayBuffer is transferred to another view. */
JSValue node_take_bytes(JSContext *ctx, node_io_t *io, u8 **data, size_t size)
{
    if (!size) return JS_NewUint8ArrayCopy(ctx, NULL, 0);
    JSValue buf = JS_NewArrayBuffer(ctx, *data, size, 0, resize_bytes, io, false);
    if (JS_IsException(buf)) return buf;
    *data = NULL;
    JSValue result = JS_NewTypedArray(ctx, 1, &buf, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, buf);
    return result;
}

#endif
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

#ifdef CZ_NODE
static JSValue address(JSContext *ctx, u32 ip)
{
    char buf[16];
    cz_ip_to_str(ip, buf);
    return JS_NewString(ctx, buf);
}

/* Query the addresses captured by lwIP on bind/connect/accept. Never
 * expose a socket pointer or start another lookup for a JS getter. */
static JSValue socket_name(JSContext *ctx, cz_sock_t *sock, bool peer)
{
    u32 ip;
    u16 port;
    int rc = peer ? cz_sock_peer(sock, &ip, &port) : cz_sock_local(sock, &ip, &port);
    if (rc || !port) return JS_UNDEFINED;
    JSValue name = JS_NewObject(ctx);
    if (JS_IsException(name)) return name;
    JSValue host = address(ctx, ip);
    if (JS_IsException(host) ||
        JS_DefinePropertyValueStr(ctx, name, "address", host, JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(ctx, name, "port", JS_NewInt32(ctx, port), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, name);
        return JS_EXCEPTION;
    }
    return name;
}

static JSValue datagram(JSContext *ctx, node_io_t *io, cz_udp_t *udp)
{
    u8 *data = NULL;
    u32 ip;
    u16 port;
    int got = recv_udp(io, udp, &data, &ip, &port);
    if (got < 0) {
        node_buffer(io, data, 0);
        if (got == -CZ_EAGAIN) return JS_NULL;
        if (got == -CZ_ENOMEM) return JS_ThrowOutOfMemory(ctx);
        return JS_NewInt32(ctx, got);
    }
    JSValue bytes = got < 0 ? JS_NewInt32(ctx, got) : node_take_bytes(ctx, io, &data, got);
    node_buffer(io, data, 0);
    if (got < 0 || JS_IsException(bytes)) return bytes;
    JSValue packet = JS_NewArray(ctx);
    if (JS_IsException(packet)) { JS_FreeValue(ctx, bytes); return packet; }
    if (JS_SetPropertyUint32(ctx, packet, 0, bytes) < 0 ||
        JS_SetPropertyUint32(ctx, packet, 1, address(ctx, ip)) < 0 ||
        JS_SetPropertyUint32(ctx, packet, 2, JS_NewInt32(ctx, port)) < 0) {
        JS_FreeValue(ctx, packet);
        return JS_EXCEPTION;
    }
    return packet;
}

#endif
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

#ifdef CZ_OXIDE_SHELL
#include "../oxide/net.inc"
#else
static JSValue dispatch(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args,
                        int magic, void *opaque)
{
    node_io_t *io = opaque;
    if (argc < 2 || !JS_IsString(args[0])) return JS_ThrowTypeError(ctx, "invalid I/O operation");
    const char *op = JS_ToCString(ctx, args[0]);
    if (!op) return JS_EXCEPTION;
    JSValue result = JS_EXCEPTION;
    int rc = -CZ_EINVAL;
    if (!strcmp(op, "pathNormalize") && argc == 3 && JS_IsString(args[2])) {
        size_t n;
        const char *path = JS_ToCStringLen(ctx, &n, args[2]);
        if (!path) goto out;
        char buf[CZ_PATH_MAX];
        /* The JS caller restores the leading and trailing separators. */
        result = n < sizeof(buf) && n == strlen(path) && path[0] == '/' &&
                 !cz_path_join(buf, sizeof(buf), "/", path)
                 ? JS_NewString(ctx, buf + 1) : JS_UNDEFINED;
        JS_FreeCString(ctx, path);
        goto out;
    }
    if (!strcmp(op, "tcpReady")) {
        /* No yield between snapshot and clear. DNS still signals only the
         * shared semaphore, so include connecting DNS tickets until resolved. */
        result = JS_NewUint32(ctx, tcp_ready(io));
        goto out;
    }
    if (!strcmp(op, "fsPack") && argc == 4) {
        result = node_fs_pack(ctx, io, args);
        goto out;
    }
    if (!strcmp(op, "httpScan") && argc == 4) {
        result = node_http_scan(ctx, args[1], args[2], JS_ToBool(ctx, args[3]), JS_IsNull(args[3]));
        goto out;
    }
    if (!strcmp(op, "ws") && argc == 3) {
        result = node_ws(ctx, args[1], args[2]);
        goto out;
    }
    if (!strcmp(op, "zlib")) {
        JS_FreeCString(ctx, op);
        return node_codec(ctx, io, argc, args);
    }
    if (!strcmp(op, "crypto")) {
        JS_FreeCString(ctx, op);
        return node_crypto(ctx, io, argc, args);
    }
    if (!strcmp(op, "webStreams")) {
        result = node_web_streams(ctx);
        goto out;
    }
    if (!strcmp(op, "perfHooks")) {
        result = node_perf_hooks(ctx);
        goto out;
    }
    if (!strcmp(op, "memoryUsage")) {
        result = node_memory_usage(ctx, argc > 1 && JS_ToBool(ctx, args[1]));
        goto out;
    }
    if (!strcmp(op, "heap")) {
        cz_heap_stats_t stats;
        cz_heap_stats(&stats);
        result = JS_NewInt64(ctx, JS_ToBool(ctx, args[1]) ? stats.total : stats.free);
        goto out;
    }
    if (!strcmp(op, "fs") || !strcmp(op, "fsSync") || !strcmp(op, "fsComplete")) {
        bool sync = !strcmp(op, "fsSync");
        bool submit = sync || !strcmp(op, "fs");
        JS_FreeCString(ctx, op);
        return submit ? node_fs_start(ctx, io, argc, args, sync) : node_fs_complete(ctx, io);
    }
    if (!strcmp(op, "numbers")) {
        result = node_buffer_numbers(ctx);
        goto out;
    }
    if (!strcmp(op, "search") && argc == 7) {
        extern size_t cz_node_search(const u8 *, size_t, const u8 *, size_t, bool, bool);
        size_t n, m;
        int64_t start, end;
        u8 byte;
        const u8 *b;
        if (JS_ToInt64(ctx, &start, args[3]) || JS_ToInt64(ctx, &end, args[4])) goto out;
        if (JS_IsNumber(args[2])) {
            u32 number;
            if (JS_ToUint32(ctx, &number, args[2])) goto out;
            byte = (u8)number;
            b = &byte;
            m = 1;
        } else {
            b = JS_GetUint8Array(ctx, &m, args[2]);
            if (!b) goto out;
        }
        const u8 *a = JS_GetUint8Array(ctx, &n, args[1]);
        if (!a) goto out;
        bool wide = JS_ToBool(ctx, args[6]);
        if (wide) m &= ~(size_t)1;
        if (start < 0 || end < start || (size_t)end > n || !m || m > (size_t)(end - start))
            result = JS_NewInt32(ctx, -1);
        else {
            size_t pos = cz_node_search(a + start, end - start, b, m, JS_ToBool(ctx, args[5]), wide);
            result = JS_NewInt64(ctx, pos == SIZE_MAX ? -1 : start + (int64_t)pos);
        }
        goto out;
    }
    if (!strcmp(op, "compare") && argc == 3) {
        size_t n, m;
        const u8 *a = JS_GetUint8Array(ctx, &n, args[1]);
        if (!a) goto out;
        const u8 *b = JS_GetUint8Array(ctx, &m, args[2]);
        if (!b) goto out;
        int d = 0;
        size_t common = n < m ? n : m;
        for (size_t i = 0; i < common; i += 65536) {
            if (i) cz_yield();
            size_t len = common - i;
            d = memcmp(a+i, b+i, len < 65536 ? len : 65536);
            if (d) break;
        }
        result = JS_NewInt32(ctx, d ? (d > 0 ? 1 : -1) : (n > m) - (n < m));
        goto out;
    }
    if (!strcmp(op, "extraKeys") && argc == 3) {
        JSPropertyEnum *keys;
        u32 n;
        int flags = JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK | (1 << 6); /* tools/quickjs.py */
        if (JS_ToBool(ctx, args[2])) flags |= JS_GPN_SYMBOL_MASK;
        if (JS_GetOwnPropertyNames(ctx, &keys, &n, args[1], flags) < 0) goto out;
        result = JS_NewArray(ctx);
        if (!JS_IsException(result)) {
            for (u32 i = 0; i < n; ++i) {
                JSValue key = JS_AtomToValue(ctx, keys[i].atom);
                if (JS_IsException(key) ||
                    JS_DefinePropertyValueUint32(ctx, result, i, key, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, result);
                    result = JS_EXCEPTION;
                    break;
                }
            }
        }
        JS_FreePropertyEnum(ctx, keys, n);
        goto out;
    }
    if (!strcmp(op, "writeText") && argc == 7) {
        result = node_write_text(ctx, args, false);
        goto out;
    }
    if (!strcmp(op, "fill") && argc == 6) {
        result = node_write_text(ctx, args, true);
        goto out;
    }
    if (!strcmp(op, "swap") && argc == 3) {
        result = node_swap(ctx, args[1], args[2]);
        goto out;
    }
    if (!strcmp(op, "base64") && JS_IsString(args[1])) {
        result = node_base64(ctx, args[1]);
        goto out;
    }
    if (!strcmp(op, "encode") && JS_IsString(args[1])) {
        result = node_utf8(ctx, args[1], argc > 2 && JS_ToBool(ctx, args[2]));
        goto out;
    }
    if (!strcmp(op, "parseJSON")) {
        /* Borrow only for the synchronous parse. JS_ParseJSON requires a
         * sentinel within the allocation, even for an empty document. */
        size_t n;
        const u8 *p = JS_GetUint8Array(ctx, &n, args[1]);
        if (!p) goto out;
        if (!n || p[n - 1]) {
            result = JS_ThrowTypeError(ctx, "Missing JSON terminator");
            goto out;
        }
        --n;
        if (n >= 3 && !memcmp(p, "\xef\xbb\xbf", 3)) { p += 3; n -= 3; }
        /* Malformed UTF-8 needs replacement decoding before JSON parsing. */
        result = cz_utf8_validate((const char *)p, n)
            ? JS_ParseJSON(ctx, (const char *)p, n, "<response>") : JS_UNDEFINED;
        goto out;
    }
    if (!strcmp(op, "validText") && argc == 3) {
        size_t n;
        const u8 *p = JS_GetUint8Array(ctx, &n, args[1]);
        if (p) result = JS_NewBool(ctx, !n || cz_node_valid_text(p,n,JS_ToBool(ctx,args[2])));
        goto out;
    }
    if (!strcmp(op, "decode")) {
        int32_t mode = 0;
        if (argc > 2 && JS_ToInt32(ctx,&mode,args[2])) goto out;
        size_t n;
        u8 *p = JS_GetUint8Array(ctx, &n, args[1]);
        if (p) result = mode ? cz_node_byte_string(ctx,p,n,mode) : cz_node_decode(ctx,(const char *)p,n);
        goto out;
    }
    if (!JS_IsNumber(args[1])) goto number;
    int32_t id;
    if (JS_ToInt32(ctx, &id, args[1])) goto out;
    if (!strcmp(op, "dnsServer")) {
        u32 ip;
        if (cz_dns_server(id, &ip)) result = JS_UNDEFINED;
        else result = ip ? address(ctx, ip) : JS_NULL;
        goto out;
    }
    if (!strcmp(op, "connect") || !strcmp(op, "listen") || !strcmp(op, "lookup") || !strcmp(op, "udpBind")) {
        if (argc < 3 || !JS_IsString(args[2]) || id < 0 || id > 65535) goto number;
        size_t n;
        const char *host = JS_ToCStringLen(ctx, &n, args[2]);
        if (!host) goto out;
        if (n == strlen(host) && !strcmp(op, "udpBind")) {
            rc = bind_udp(io, host, id, argc > 3 && JS_ToBool(ctx, args[3]));
        } else if (n == strlen(host) && !strcmp(op, "lookup")) {
            u32 ip;
            rc = lookup_start(io, host, &ip);
            if (!rc) {
                result = address(ctx, ip);
                JS_FreeCString(ctx, host);
                goto out;
            }
        } else if (n == strlen(host)) rc = open_endpoint(io, host, id, NULL, !strcmp(op, "listen"));
        JS_FreeCString(ctx, host);
        goto number;
    }
    if (id < 1 || id > NODE_HANDLES) goto number;
    endpoint_t *e = &io->slots[id - 1];
    if (!e->sock && !e->udp && !e->resolving) goto number;
    if (!strcmp(op, "close") || !strcmp(op, "abort")) {
        drop(io, e, !strcmp(op, "abort"));
        rc = 0;
    } else if (!strcmp(op, "ref") || !strcmp(op, "unref")) {
        bool unref = op[0] == 'u';
        if (unref != e->unref) {
            e->unref = unref;
            if (unref) io->unreferenced++;
            else io->unreferenced--;
        }
        rc = 0;
    } else if (e->udp) {
        if (!strcmp(op, "port")) rc = cz_udp_port(e->udp);
        else if (!strcmp(op, "udpRead")) {
            result = datagram(ctx, io, e->udp);
            goto out;
        } else if (argc == 3 && JS_IsNumber(args[2])) {
            int32_t value;
            if (JS_ToInt32(ctx, &value, args[2])) goto out;
            if (!strcmp(op, "udpLoop")) rc = cz_udp_multicast_loop(e->udp, value != 0);
            else if (!strcmp(op, "udpTTL") || !strcmp(op, "udpMulticastTTL"))
                rc = cz_udp_ttl(e->udp, value, !strcmp(op, "udpMulticastTTL"));
        } else if (argc == 4 && JS_IsString(args[2]) && JS_IsString(args[3])) {
            u32 ips[2];
            for (int i = 0; i < 2; ++i) {
                size_t n;
                const char *s = JS_ToCStringLen(ctx, &n, args[i+2]);
                if (!s) goto out;
                bool valid = n == strlen(s) && !cz_ip_from_str(s, &ips[i]);
                JS_FreeCString(ctx, s);
                if (!valid) goto number;
            }
            if (!strcmp(op, "udpInterface")) rc = cz_udp_multicast_if(e->udp, ips[0]);
            else if (!strcmp(op, "udpJoin") || !strcmp(op, "udpLeave"))
                rc = cz_udp_membership(e->udp, ips[0], ips[1], !strcmp(op, "udpJoin"));
        } else if (argc >= 4 && JS_IsString(args[2]) && JS_IsNumber(args[3])) {
            int32_t port;
            if (JS_ToInt32(ctx, &port, args[3])) goto out;
            size_t n;
            const char *host = JS_ToCStringLen(ctx, &n, args[2]);
            if (!host) goto out;
            u32 ip;
            bool valid = port >= 0 && port <= 65535 && strlen(host) == n && !cz_ip_from_str(host, &ip);
            JS_FreeCString(ctx, host);
            if (valid && !strcmp(op, "udpPeer")) rc = cz_udp_peer(e->udp, ip, port);
            else if (valid && !strcmp(op, "udpSend") && argc == 5) {
                u8 *data = JS_GetUint8Array(ctx, &n, args[4]);
                if (!data && JS_HasException(ctx)) goto out;
                rc = cz_udp_sendto(e->udp, ip, port, data, n);
            }
        }
    } else if (!strcmp(op, "resolved") && e->resolving && !e->port) {
        u32 ip;
        rc = lookup_finish(io, e, &ip);
        if (rc == -CZ_EAGAIN) rc = 0;
        else if (!rc) {
            result = address(ctx, ip);
            goto out;
        }
    } else if (!strcmp(op, "status")) rc = connected(io, e);
    else if (!e->sock) rc = -CZ_EAGAIN;
    else if (!strcmp(op, "pool") || !strcmp(op, "reuse")) {
        /* Fully drained TLS clients also check the SD trust snapshot. */
        bool idle = !strcmp(op, "pool");
        rc = 0;
        if (e->idle != idle && cz_sock_idle(e->sock) &&
            (!e->tls || (idle ? node_tls_idle(e->tls) : node_tls_checkout(io, e->tls)))) {
            e->idle = idle;
            rc = 1;
        }
    }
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
    } else if (!strcmp(op, "checked") && e->tls) rc = node_tls_checked(e);
    else if (!strcmp(op, "handshake") && e->tls) rc = node_tls_step(e);
    else if (!strcmp(op, "local") || !strcmp(op, "peer")) {
        result = socket_name(ctx, e->sock, op[0] == 'p');
        goto out;
    } else if (!strcmp(op, "port")) {
        /* Older SD runtime modules ask only for the listener port. */
        u16 port;
        rc = cz_sock_local(e->sock, NULL, &port);
        if (!rc) rc = port;
    } else if (!strcmp(op, "accept")) rc = open_endpoint(io, NULL, 0, e, false);
    else if (!strcmp(op, "end")) rc = e->tls ? node_tls_end(e->tls) : cz_sock_shutdown(e->sock);
    else if (!strcmp(op, "read")) {
        /* Reuse scratch on EAGAIN and tiny reads. Retaining 4 KiB per
         * one-byte message costs more than copying small payloads. */
        rc = tcp_read(io, e);
        if (rc > 0) {
            result = rc >= 2048 ? node_take_bytes(ctx, io, &io->rx, rc)
                                : JS_NewUint8ArrayCopy(ctx, io->rx, rc);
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
        if (offset < n) rc = tcp_write(e, p + offset, n - offset);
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
#endif
