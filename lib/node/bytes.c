#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
#include "io.h"
#include <string.h>

/* Buffer accepts both alphabets, ignores non-alphabet bytes and stops at
 * the first '='. Keep this policy local to Buffer, away from strict codecs. */
static const signed char symbols[256] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, 62, -1, 63,
    52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -1, -1, -1,
    -1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, 63,
    -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1,
    [128 ... 255] = -1,
};

/* Both runtimes share Buffer's forgiving decoder. The caller must provide
 * at least floor(count * 3 / 4) bytes from the matching scan. */
static size_t scan64(const u8 *src, size_t len, size_t *consumed)
{
    size_t count = 0, end = 0;
    /* Validate complete quartets together on the common compact path. */
    while (end + 4 <= len) {
        const u8 *p = src + end;
        if ((symbols[p[0]] | symbols[p[1]] | symbols[p[2]] | symbols[p[3]]) < 0) break;
        end += 4;
        if (!(end & 65535)) cz_yield();
    }
    count = end;
    while (end < len && src[end] != '=') {
        unsigned c = src[end++];
        count += symbols[c] >= 0;
        if (!(end & 65535)) cz_yield();
    }
    *consumed = end;
    return count;
}

static void decode64(const u8 *src, size_t end, size_t count, u8 *dst)
{
    size_t i = 0;
    if (end == count) {
        for (; i + 4 <= end; i += 4) {
            unsigned v = (symbols[src[i]] << 18) | (symbols[src[i+1]] << 12) |
                         (symbols[src[i+2]] << 6) | symbols[src[i+3]];
            *dst++ = v >> 16;
            *dst++ = v >> 8;
            *dst++ = v;
            if (i && !(i & 65535)) cz_yield();
        }
    }
    unsigned acc = 0, bits = 0;
    for (; i < end; i++) {
        unsigned c = src[i];
        if (i && !(i & 65535)) cz_yield();
        if (symbols[c] < 0) continue;
        acc = (acc << 6) | symbols[c];
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            *dst++ = acc >> bits;
        }
    }
}

#ifdef CZ_OXIDE_SHELL
size_t oxide_base64(const u8 *src, size_t len, u8 *dst)
{
    size_t end;
    size_t count = scan64(src, len, &end);
    if (count >= 2) decode64(src, end, count, dst);
    return count * 3 / 4;
}
#else
extern size_t cz_node_write_text(JSValueConst input, u8 *dst, size_t capacity,
                                 int mode, const signed char *alphabet, int *read, bool partial);

// The pattern can alias any part of the destination. Preserve memmove's
// direction across scheduler checkpoints before repeating the copied prefix.
static void copy_pattern(u8 *dst, const u8 *src, size_t len)
{
    if (dst == src) return;
    bool reverse = (uintptr_t)dst > (uintptr_t)src;
    for (size_t i = 0; i < len; i += 65536) {
        if (i) cz_yield();
        size_t n = len - i;
        if (n > 65536) n = 65536;
        size_t at = reverse ? len - i - n : i;
        memmove(dst + at, src + at, n);
    }
}

static void repeat_prefix(u8 *dst, size_t n, size_t length)
{
    // Double whole periods until the prefix spans a chunk. Then advance
    // both pointers with a fixed, period-aligned distance between them.
    size_t distance = 0;
    while (n < length) {
        if (!distance && n >= 65536) distance = n;
        if (distance) {
            cz_yield();
        }
        size_t count = length - n;
        if (count > n) count = n;
        if (count > 65536) count = 65536;
        memcpy(dst + n, distance ? dst + n - distance : dst, count);
        n += count;
    }
}

JSValue node_write_text(JSContext *ctx, JSValueConst *args, bool fill)
{
    uint32_t offset, length, mode;
    if (JS_ToUint32(ctx, &offset, args[3]) || JS_ToUint32(ctx, &length, args[4]) ||
        JS_ToUint32(ctx, &mode, args[5])) return JS_EXCEPTION;
    size_t size;
    u8 *dst = JS_GetUint8Array(ctx, &size, args[1]);
    if (!dst) return JS_EXCEPTION;
    if (offset > size || length > size - offset || mode > 4)
        return JS_ThrowRangeError(ctx, "invalid write range");
    dst += offset;
    if (fill && !JS_IsString(args[2])) {
        size_t n;
        const u8 *src = JS_GetUint8Array(ctx, &n, args[2]);
        if (!src) return JS_EXCEPTION;
        if (!n || !length) return JS_NewInt32(ctx, 0);
        if (n > length) n = length;
        copy_pattern(dst, src, n);
        repeat_prefix(dst, n, length);
        return JS_NewInt64(ctx, length);
    }
    if (!JS_IsString(args[2])) return JS_ThrowTypeError(ctx, "expected string");
    // JS_IsString also accepts JS_TAG_STRING_ROPE. Pin its linear form
    // before passing it to the engine's flat string accessors.
    JSValue text = JS_ToString(ctx, args[2]);
    if (JS_IsException(text)) return text;
    int read;
    size_t n = cz_node_write_text(text, dst, length, mode, symbols, &read, fill);
    JS_FreeValue(ctx, text);
    if (fill) {
        if (n) repeat_prefix(dst, n, length);
        return JS_NewInt64(ctx, n ? length : 0);
    }
    if (!JS_ToBool(ctx, args[6])) return JS_NewInt64(ctx, n);
    JSValue result = JS_NewObject(ctx);
    if (JS_IsException(result)) return result;
    if (JS_DefinePropertyValueStr(ctx, result, "read", JS_NewInt32(ctx, read), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(ctx, result, "written", JS_NewInt64(ctx, n), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }
    return result;
}

JSValue node_swap(JSContext *ctx, JSValueConst view, JSValueConst width)
{
    uint32_t step;
    if (JS_ToUint32(ctx, &step, width)) return JS_EXCEPTION;
    size_t n;
    u8 *p = JS_GetUint8Array(ctx, &n, view);
    if (!p) return JS_EXCEPTION;
    if ((step != 2 && step != 4 && step != 8) || n % step)
        return JS_ThrowRangeError(ctx, "invalid swap size");
    // Subarrays can start on any byte boundary.
    for (size_t i = 0; i < n; i += step) {
        if (i && !(i & 65535)) cz_yield();
        if (step == 2) {
            u16 v;
            __builtin_memcpy(&v, p+i, 2);
            v = __builtin_bswap16(v);
            __builtin_memcpy(p+i, &v, 2);
        } else if (step == 4) {
            u32 v;
            __builtin_memcpy(&v, p+i, 4);
            v = __builtin_bswap32(v);
            __builtin_memcpy(p+i, &v, 4);
        } else {
            u64 v;
            __builtin_memcpy(&v, p+i, 8);
            v = __builtin_bswap64(v);
            __builtin_memcpy(p+i, &v, 8);
        }
    }
    return JS_UNDEFINED;
}

static JSValue encode_flat(JSContext *ctx, JSValueConst input, bool measure)
{
    extern size_t cz_node_utf8_length(JSValueConst input, const u8 **ascii);
    const u8 *ascii = NULL;
    size_t n = cz_node_utf8_length(input, &ascii);
    if (measure) return JS_NewInt64(ctx, n);
    if (!n || (ascii && n <= 65536)) return JS_NewUint8ArrayCopy(ctx, ascii, n);
    JSValue result = JS_NewUint8ArrayCopy(ctx, NULL, n);
    if (JS_IsException(result)) return result;
    size_t size;
    u8 *dst = JS_GetUint8Array(ctx, &size, result);
    int read;
    if (!dst || size != n || cz_node_write_text(input, dst, n, 0, symbols, &read, false) != n) {
        JS_FreeValue(ctx, result);
        return JS_ThrowInternalError(ctx, "invalid UTF-8 destination");
    }
    return result;
}

JSValue node_utf8(JSContext *ctx, JSValueConst input, bool measure)
{
    JSValue text = JS_ToString(ctx, input);
    if (JS_IsException(text)) return text;
    JSValue result = encode_flat(ctx, text, measure);
    JS_FreeValue(ctx, text);
    return result;
}

JSValue node_base64(JSContext *ctx, JSValueConst input)
{
    size_t len;
    const u8 *src = (const u8 *)JS_ToCStringLen(ctx, &len, input);
    if (!src) return JS_EXCEPTION;
    size_t end;
    size_t count = scan64(src, len, &end);
    size_t n = count * 3 / 4;
    /* QuickJS-NG's copy constructor with a null source allocates zeroed,
     * VM-owned storage. Decode into it, without a second output buffer. */
    JSValue result = JS_NewUint8ArrayCopy(ctx, NULL, n);
    if (n && !JS_IsException(result)) {
        size_t size;
        u8 *dst = JS_GetUint8Array(ctx, &size, result);
        if (!dst || size != n) {
            JS_FreeValue(ctx, result);
            result = JS_ThrowInternalError(ctx, "invalid Base64 destination");
        } else {
            decode64(src, end, count, dst);
        }
    }
    JS_FreeCString(ctx, (const char *)src);
    return result;
}
#endif
#endif
