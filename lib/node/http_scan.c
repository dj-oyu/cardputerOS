#ifdef CZ_NODE
#include "io.h"
#include <string.h>

typedef struct { u16 start, len; } span_t;
extern size_t cz_http_head(const u8 *src, size_t n, span_t *out, size_t cap);

/* Recognize a complete, non-empty plain chunk in a single socket read.
 * Return zero for extensions, boundaries and invalid input: the normal
 * parser remains responsible for those cases and for the final trailer. */
static size_t chunk(const u8 *src, size_t n, size_t *payload, size_t *length)
{
    size_t i = 0, len = 0;
    while (i < n) {
        unsigned c = src[i];
        if (c >= '0' && c <= '9') c -= '0';
        else if ((c | 32) >= 'a' && (c | 32) <= 'f') c = (c | 32) - 'a' + 10;
        else break;
        len = len * 16 + c;
        if (len > n) return 0;
        ++i;
    }
    if (!len || i + 4 + len > n || src[i] != '\r' || src[i+1] != '\n' ||
        src[i+2+len] != '\r' || src[i+3+len] != '\n') return 0;
    *payload = i + 2;
    *length = len;
    return i + 4 + len;
}

JSValue node_http_scan(JSContext *ctx, JSValueConst bytes, JSValueConst offset, bool chunks, bool head)
{
    size_t n;
    uint32_t at;
    if (JS_ToUint32(ctx, &at, offset)) return JS_EXCEPTION;
    const u8 *src = JS_GetUint8Array(ctx, &n, bytes);
    if (!src) return JS_EXCEPTION;
    if (at >= n) return JS_ThrowRangeError(ctx, "Invalid HTTP offset");
    n -= at;
    src += at;
    if (head) {
        span_t spans[66] = {0}; /* start line and up to 32 fields */
        size_t count = cz_http_head(src, n, spans, 66);
        if (count) {
            JSValue lines = JS_NewArray(ctx);
            if (JS_IsException(lines)) return lines;
            for (size_t j = 0; j < count; j++) {
                span_t s = spans[j];
                JSValue value = j ? JS_NewStringLen(ctx, (const char *)src + s.start, s.len)
                                  : JS_NewInt32(ctx, s.len);
                if (JS_IsException(value) ||
                    JS_DefinePropertyValueUint32(ctx, lines, j, value, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, lines);
                    return JS_EXCEPTION;
                }
            }
            return lines;
        }
    }
    if (chunks && n <= 4096) {
        size_t pos = 0, total = 0, start, len, used, count = 0;
        while ((used = chunk(src + pos, n - pos, &start, &len))) {
            pos += used;
            total += len;
            ++count;
        }
        if (count >= 2) {
            /* Do not overwrite the input. Earlier subarrays can still be
             * visible to consumers. Only compact complete chunks. */
            JSValue out = JS_NewUint8ArrayCopy(ctx, NULL, total);
            if (JS_IsException(out)) return out;
            size_t capacity;
            u8 *dst = JS_GetUint8Array(ctx, &capacity, out);
            if (!dst) { JS_FreeValue(ctx, out); return JS_EXCEPTION; }
            for (size_t i = 0; i < pos; i += used) {
                used = chunk(src+i, pos-i, &start, &len);
                if (!used || len > capacity) {
                    JS_FreeValue(ctx, out);
                    return JS_ThrowInternalError(ctx, "Invalid chunk run");
                }
                memcpy(dst, src+i+start, len);
                dst += len;
                capacity -= len;
            }
            if (JS_DefinePropertyValueStr(ctx, out, "consumed", JS_NewInt32(ctx, pos),
                                          JS_PROP_CONFIGURABLE) < 0) {
                JS_FreeValue(ctx, out);
                return JS_EXCEPTION;
            }
            return out;
        }
    }
    /* ASCII byte count equals JS string length. Include LF so the caller
     * can distinguish a partial line without allocating a second result. */
    size_t i = 0;
    while (i < n && i < 16384) {
        unsigned c = src[i++];
        if (c == '\n') break;
        if (c > 126 || (c < 32 && c != '\r' && c != '\t'))
            return JS_ThrowTypeError(ctx, "Invalid HTTP header byte");
    }
    return JS_NewStringLen(ctx, (const char *)src, i);
}
#endif
