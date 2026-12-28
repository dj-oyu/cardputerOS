#ifdef CZ_OXIDE_SHELL
#include "../oxide/io.h"
#include "io.h"
#include "codec_config.h"
#include "zlib/zlib.h"

typedef struct {
    z_stream z;
    bool encode;
} codec_t;

static void *codec_alloc(void *rt, unsigned count, unsigned size)
{
    if (!size || count > SIZE_MAX / size) return NULL;
    return node_buffer(rt, NULL, (size_t)count * size);
}

static void codec_free(void *rt, void *ptr)
{
    node_buffer(rt, ptr, 0);
}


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
#endif
