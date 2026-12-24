#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
#include "io.h"
#include <cz/crypto.h>
#include <mbedtls/md.h>
#include <string.h>

/* Each QuickJS runtime owns its class ID. No digest state crosses VMs. */
typedef struct {
    mbedtls_md_context_t md;
    size_t length;
    bool keyed;
} digest_t;

static int digest_init(digest_t *d, int bits, const u8 *key, size_t n, bool keyed)
{
    mbedtls_md_type_t type = bits == 256 ? MBEDTLS_MD_SHA256 :
                             bits == 384 ? MBEDTLS_MD_SHA384 :
                             bits == 512 ? MBEDTLS_MD_SHA512 : MBEDTLS_MD_NONE;
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(type);
    if (!info) return -1;
    d->length = mbedtls_md_get_size(info);
    d->keyed = keyed;
    mbedtls_md_init(&d->md);
    return mbedtls_md_setup(&d->md, info, keyed) ||
        (keyed ? mbedtls_md_hmac_starts(&d->md, key, n) : mbedtls_md_starts(&d->md));
}

static int digest_update(digest_t *d, const u8 *p, size_t n)
{
    while (n) {
        size_t take = CZ_MIN(n, 16384u);
        int rc = d->keyed ? mbedtls_md_hmac_update(&d->md, p, take)
                          : mbedtls_md_update(&d->md, p, take);
        if (rc) return -1;
        n -= take;
        p += take;
        if (n) cz_yield();
    }
    return 0;
}

#ifdef CZ_OXIDE_SHELL
#include "../oxide/io.h"

digest_t *oxide_hash_new(int bits, const u8 *key, size_t n)
{
    digest_t *d = node_buffer(oxide_io(), NULL, sizeof(*d));
    if (!d) return NULL;
    *d = (digest_t){0};
    if (!digest_init(d, bits, key, n, key != NULL)) return d;
    mbedtls_md_free(&d->md);
    node_buffer(oxide_io(), d, 0);
    return NULL;
}

void oxide_hash_drop(digest_t *d)
{
    if (d->length) mbedtls_md_free(&d->md);
    node_buffer(oxide_io(), d, 0);
}

int oxide_hash_run(digest_t *d, const u8 *p, size_t n, u8 *out)
{
    if (!d->length) return -1;
    if (!out) return digest_update(d,p,n);
    int rc = d->keyed ? mbedtls_md_hmac_finish(&d->md, out) : mbedtls_md_finish(&d->md, out);
    int length = d->length;
    mbedtls_md_free(&d->md);
    d->length = 0;
    return rc ? -1 : length;
}
#else
static void release_hash(JSRuntime *rt, JSValue value)
{
    digest_t *d = JS_GetOpaque(value, JS_GetClassID(value));
    if (d) {
        if (d->length) mbedtls_md_free(&d->md);
        js_free_rt(rt, d);
    }
}

static JSValue start(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args)
{
    int32_t bits;
    if (argc < 3 || JS_ToInt32(ctx, &bits, args[2])) return JS_EXCEPTION;
    bool keyed = argc > 3;
    size_t n = 0;
    u8 *key = keyed ? JS_GetUint8Array(ctx, &n, args[3]) : NULL;
    if (keyed && !key) return JS_EXCEPTION;
    if (!io->hash_class) {
        static const JSClassDef def = {.class_name="Digest", .finalizer=release_hash};
        JSRuntime *rt = JS_GetRuntime(ctx);
        JSClassID id = 0;
        JS_NewClassID(rt, &id);
        if (JS_NewClass(rt, id, &def)) return JS_ThrowOutOfMemory(ctx);
        io->hash_class = id;
    }
    JSValue handle = JS_NewObjectClass(ctx, io->hash_class);
    if (JS_IsException(handle)) return handle;
    digest_t *d = js_mallocz(ctx, sizeof(*d));
    if (!d) { JS_FreeValue(ctx, handle); return JS_EXCEPTION; }
    JS_SetOpaque(handle, d);
    if (digest_init(d,bits,key,n,keyed)) {
        JS_FreeValue(ctx, handle);
        return JS_ThrowInternalError(ctx, "Digest initialization failed");
    }
    return handle;
}

JSValue node_crypto(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args)
{
    int32_t op;
    if (!JS_IsNumber(args[1]) || JS_ToInt32(ctx, &op, args[1]) || argc < 3)
        return JS_ThrowTypeError(ctx, "Invalid crypto operation");
    if (op == 0) return start(ctx, io, argc, args);
    if (op == 3 || op == 4) {
        size_t n, m;
        u8 *p = JS_GetUint8Array(ctx, &n, args[2]);
        if (!p) return JS_EXCEPTION;
        if (op == 3) {
            if (n > 65536) return JS_ThrowRangeError(ctx, "Random request too large");
            cz_random_bytes(p, n);
            return JS_UNDEFINED;
        }
        if (argc != 4) return JS_ThrowTypeError(ctx, "Expected two buffers");
        u8 *q = JS_GetUint8Array(ctx, &m, args[3]);
        if (!q) return JS_EXCEPTION;
        if (n != m) return JS_ThrowRangeError(ctx, "Different lengths");
        return JS_NewBool(ctx, cz_ct_memeq(p,q,n));
    }
    if (!io->hash_class) return JS_ThrowTypeError(ctx, "Invalid digest");
    digest_t *d = JS_GetOpaque2(ctx, args[2], io->hash_class);
    if (!d) return JS_EXCEPTION;
    if (!d->length) return JS_ThrowTypeError(ctx, "Digest already finalized");
    if (op == 1 && argc == 4) {
        size_t n;
        const u8 *p = JS_GetUint8Array(ctx, &n, args[3]);
        if (!p) return JS_EXCEPTION;
        if (digest_update(d,p,n)) return JS_ThrowInternalError(ctx, "Digest update failed");
        return JS_UNDEFINED;
    }
    if (op != 2) return JS_ThrowTypeError(ctx, "Invalid digest operation");
    u8 out[MBEDTLS_MD_MAX_SIZE];
    int rc = d->keyed ? mbedtls_md_hmac_finish(&d->md, out) : mbedtls_md_finish(&d->md, out);
    mbedtls_md_free(&d->md);
    size_t len = d->length;
    d->length = 0;
    if (rc) return JS_ThrowInternalError(ctx, "Digest failed");
    JSValue result = JS_NewUint8ArrayCopy(ctx, out, len);
    cz_secure_zero(out, sizeof(out));
    return result;
}
#endif
#endif
