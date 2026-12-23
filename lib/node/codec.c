#if defined(CZ_NODE) || defined(CZ_OXIDE_SHELL)
#ifdef CZ_OXIDE_SHELL
#include "../oxide/io.h"
#endif
#include "io.h"
#include "codec_config.h"
#include "zlib/zlib.h"
#ifdef CZ_TYPESCRIPT
#include <cz/kernel.h>
#include <cz/proc.h>
#endif

typedef struct {
    z_stream z;
    bool encode;
} codec_t;

static void *codec_alloc(void *rt, unsigned count, unsigned size)
{
    if (!size || count > SIZE_MAX / size) return NULL;
#ifdef CZ_OXIDE_SHELL
    return node_buffer(rt, NULL, (size_t)count * size);
#else
    return js_malloc_rt(rt, (size_t)count * size);
#endif
}

static void codec_free(void *rt, void *ptr)
{
#ifdef CZ_OXIDE_SHELL
    node_buffer(rt, ptr, 0);
#else
    js_free_rt(rt, ptr);
#endif
}

#ifdef CZ_TYPESCRIPT
/* One gzip member. Bound output per turn and verify CRC, ISIZE and EOF
 * before the compiler can evaluate any of the decompressed source. */
bool cz_ts_inflate(JSRuntime *rt, char *src, unsigned size, char *out, unsigned len)
{
    z_stream z = {.zalloc=codec_alloc, .zfree=codec_free, .opaque=rt,
                  .next_in=(Bytef *)src, .avail_in=size, .next_out=(Bytef *)out};
    if (inflateInit2(&z, 31) != Z_OK) return false;
    int rc = Z_OK;
    while (rc == Z_OK && z.total_out <= len && !cz_proc_stopping()) {
        /* One spare byte lets inflate read the trailer at an exact boundary. */
        z.avail_out = CZ_MIN(65536u, len+1-z.total_out);
        rc = inflate(&z, Z_NO_FLUSH);
        cz_yield();
    }
    bool ok = rc == Z_STREAM_END && z.total_out == len && !z.avail_in;
    inflateEnd(&z);
    return ok;
}
#endif

static int codec_init(codec_t *c, void *rt, int bits, int level, bool encode)
{
    c->encode = encode;
    c->z.zalloc = codec_alloc;
    c->z.zfree = codec_free;
    c->z.opaque = rt;
    return encode ? deflateInit2(&c->z, level, Z_DEFLATED, bits, 8, Z_DEFAULT_STRATEGY)
                    : inflateInit2(&c->z, bits);
}

static void codec_end(codec_t *c)
{
    if (c->z.state) {
        if (c->encode) deflateEnd(&c->z);
        else inflateEnd(&c->z);
    }
}

static int codec_step(codec_t *c, const u8 *src, unsigned n, u8 *dst, unsigned m, bool finish)
{
    z_stream *z = &c->z;
    z->next_in = (Bytef *)src;
    z->avail_in = n;
    z->next_out = dst;
    z->avail_out = m;
    int flush = finish ? Z_FINISH : Z_NO_FLUSH;
    int rc = c->encode ? deflate(z, flush) : inflate(z, flush);
    /* The VM can detach either buffer between steps. */
    z->next_in = NULL;
    z->next_out = NULL;
    return rc;
}

#ifdef CZ_OXIDE_SHELL
void oxide_codec_drop(codec_t *c)
{
    if (!c) return;
    codec_end(c);
    node_buffer(oxide_io(), c, 0);
}

codec_t *oxide_codec_new(int bits, int level, bool encode)
{
    codec_t *c = node_buffer(oxide_io(), NULL, sizeof(*c));
    if (!c) return NULL;
    *c = (codec_t){0};
    if (codec_init(c, oxide_io(), bits, level, encode) == Z_OK) return c;
    oxide_codec_drop(c);
    return NULL;
}

/* Both counts fit in 15 bits for a 16 KiB chunk. */
int oxide_codec_run(codec_t *c, const u8 *src, unsigned n, u8 *dst, unsigned m, bool finish)
{
    if (!c || n > 16384 || !m || m > 16384) return -1;
    int rc = codec_step(c, src, n, dst, m, finish);
    if (rc != Z_OK && rc != Z_BUF_ERROR && rc != Z_STREAM_END) return -1;
    return (n - c->z.avail_in) | ((m - c->z.avail_out) << 15) | ((rc == Z_STREAM_END) << 30);
}
#else
static void codec_close(JSRuntime *rt, JSValue value)
{
    codec_t *c = JS_GetOpaque(value, JS_GetClassID(value));
    if (!c) return;
    JS_SetOpaque(value, NULL);
    codec_end(c);
    js_free_rt(rt, c);
}

static JSValue codec_open(JSContext *ctx, node_io_t *io, int bits, int level, bool encode)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    if (!io->codec_class) {
        static const JSClassDef def = {.class_name="ZStream", .finalizer=codec_close};
        JSClassID id = 0;
        JS_NewClassID(rt, &id);
        if (JS_NewClass(rt, id, &def)) return JS_ThrowOutOfMemory(ctx);
        io->codec_class = id;
    }
    JSValue handle = JS_NewObjectClass(ctx, io->codec_class);
    if (JS_IsException(handle)) return handle;
    codec_t *c = js_mallocz(ctx, sizeof(*c));
    if (!c) { JS_FreeValue(ctx, handle); return JS_EXCEPTION; }
    JS_SetOpaque(handle, c);
    int rc = codec_init(c, rt, bits, level, encode);
    if (rc == Z_OK) return handle;
    JS_FreeValue(ctx, handle);
    return rc == Z_MEM_ERROR ? JS_ThrowOutOfMemory(ctx) : JS_ThrowRangeError(ctx, "Invalid zlib options");
}

JSValue node_codec(JSContext *ctx, node_io_t *io, int argc, JSValueConst *args)
{
    if (JS_IsNumber(args[1]) && argc == 4) {
        int32_t bits, level;
        if (JS_ToInt32(ctx, &bits, args[1]) || JS_ToInt32(ctx, &level, args[2])) return JS_EXCEPTION;
        return codec_open(ctx, io, bits, level, JS_ToBool(ctx, args[3]));
    }
    if (!io->codec_class) return JS_ThrowTypeError(ctx, "Invalid zlib stream");
    codec_t *c = JS_GetOpaque2(ctx, args[1], io->codec_class);
    if (!c) return JS_EXCEPTION;
    if (argc == 2) {
        codec_close(JS_GetRuntime(ctx), args[1]);
        return JS_UNDEFINED;
    }
    if (argc != 5) return JS_ThrowTypeError(ctx, "Invalid zlib step");
    size_t n, m;
    u8 *src = JS_GetUint8Array(ctx, &n, args[2]);
    if (!src) return JS_EXCEPTION;
    u8 *dst = JS_GetUint8Array(ctx, &m, args[3]);
    if (!dst) return JS_EXCEPTION;
    if (n > 16384 || !m || m > 16384 || ((uintptr_t)src < (uintptr_t)(dst + m) &&
        (uintptr_t)dst < (uintptr_t)(src + n)))
        return JS_ThrowRangeError(ctx, "Invalid zlib buffers");
    z_stream *z = &c->z;
    int rc = codec_step(c, src, n, dst, m, JS_ToBool(ctx, args[4]));
    if (rc == Z_MEM_ERROR) return JS_ThrowOutOfMemory(ctx);
    if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR)
        return JS_ThrowTypeError(ctx, "%s", z->msg ? z->msg : "Invalid compressed data");
    JSValue result = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(result)) return result;
    if (JS_SetPropertyStr(ctx, result, "read", JS_NewInt32(ctx, n - z->avail_in)) < 0 ||
        JS_SetPropertyStr(ctx, result, "written", JS_NewInt32(ctx, m - z->avail_out)) < 0 ||
        JS_SetPropertyStr(ctx, result, "done", JS_NewBool(ctx, rc == Z_STREAM_END)) < 0) {
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }
    return result;
}
#endif
#endif
