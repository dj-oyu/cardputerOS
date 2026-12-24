#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
#include "io.h"
#include <cz/crypto.h>
#include <string.h>

/* RFC 6455 upgrade only. Do not enable SHA-1 in the TLS configuration. */
#define PPP_SUPPORT 1
#define LWIP_INCLUDED_POLARSSL_SHA1 1
#include "../../third_party/lwip/src/netif/ppp/polarssl/sha1.c"

extern size_t node_ws_header(u8 *header, u8 opcode, size_t len, u32 key);
extern void node_ws_mask(u8 *data, size_t len, u32 key);
extern int node_ws_decode(const u8 *header, size_t got);

void node_ws_accept(const char *key, char *result)
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    u8 challenge[24 + sizeof(guid)-1], digest[20];
    memcpy(challenge, key, 24);
    memcpy(challenge + 24, guid, sizeof(guid)-1);
    sha1(challenge, sizeof(challenge), digest);
    cz_base64_encode(result, 29, digest, sizeof(digest));
}

#ifdef CZ_NODE
JSValue node_ws(JSContext *ctx, JSValueConst input, JSValueConst mode)
{
    int32_t op;
    size_t n;
    if (JS_ToInt32(ctx, &op, mode)) return JS_EXCEPTION;
    if (op == 0 && JS_IsString(input)) {
        const char *key = JS_ToCStringLen(ctx, &n, input);
        if (!key) return JS_EXCEPTION;
        char result[29];
        if (n == 24) node_ws_accept(key, result);
        JS_FreeCString(ctx, key);
        if (n != 24) return JS_ThrowTypeError(ctx, "Invalid WebSocket key");
        size_t len = 28;
        return JS_NewStringLen(ctx, result, len);
    }
    const u8 *p = JS_GetUint8Array(ctx, &n, input);
    if (!p && JS_HasException(ctx)) return JS_EXCEPTION;
    if (op < 0 && n == 14 && (op == -2 || op == -4 || op == -10))
        return JS_NewInt32(ctx, node_ws_decode(p, (size_t)-op));
    if (op < 1 || op > 10 || n > 16 * 1024 * 1024)
        return JS_ThrowRangeError(ctx, "Invalid WebSocket frame");
    u32 key;
    u8 header[14];
    cz_random_bytes(&key, sizeof(key));
    size_t h = node_ws_header(header, op, n, key);
    JSValue frame = JS_NewUint8ArrayCopy(ctx, NULL, h + n);
    if (JS_IsException(frame)) return frame;
    size_t size;
    u8 *dst = JS_GetUint8Array(ctx, &size, frame);
    if (!dst) { JS_FreeValue(ctx, frame); return JS_EXCEPTION; }
    memcpy(dst, header, h);
    if (n) {
        memcpy(dst + h, p, n);
        node_ws_mask(dst + h, n, key);
    }
    return frame;
}
#endif
#endif
