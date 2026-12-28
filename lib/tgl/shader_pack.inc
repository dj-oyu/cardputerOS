/* Cold tier. Each stream is linked into this kernel, never supplied by
 * the sketch. Exact text matching allows live editing and ordinary misses. */
#include "../../net/tls/inflate.h"
#include "shader_index.h"

extern const u8 sl_blob[];
static bool pack_enabled = true;
static u32 pack_hits;

#ifdef CZ_FOX_BENCH
void sl_pack_enable(bool enabled) { pack_enabled = enabled; pack_hits = 0; }
u32 sl_pack_hits(void) { return pack_hits; }
#endif

typedef struct {
    const u8 *src;
    size_t remaining, room;
    u8 *dst;
} pack_reader;

static ssize_t pack_read(void *arg, u8 *p, size_t n)
{
    pack_reader *r = arg;
    n = CZ_MIN(n, r->remaining);
    memcpy(p, r->src, n);
    r->src += n;
    r->remaining -= n;
    return n;
}

static int pack_write(void *arg, const u8 *p, size_t n)
{
    pack_reader *r = arg;
    if (n > r->room) return -CZ_EINVAL;
    memcpy(r->dst, p, n);
    r->dst += n;
    r->room -= n;
    return 0;
}

static sl_prog_t *unpack_shader(const char *src, size_t len, sl_stage_t *stage)
{
    if (!pack_enabled) return NULL;
    unsigned kind = !stage ? 0 : stage->vertex ? 1 : 2;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(sl_index); ++i) {
        const u8 *key = sl_blob + sl_index[i].offset;
        if (kind != sl_index[i].kind || len != sl_index[i].length || memcmp(key, src, len)) continue;
        size_t size = sl_index[i].size;
        u8 *data = cz_malloc(size);
        if (!data) return NULL;
        pack_reader reader = {key + len, sl_index[i].packed, size, data};
        const inflate_io_t io = {pack_read, pack_write, &reader};
        const char *why;
        sl_prog_t *p = NULL;
        if (!inflate_run(INFLATE_DEFLATE, &io, &why) && !reader.room) {
            sl_prog_t h;
            memcpy(&h, data, sizeof(h));
            size_t offset = sizeof(h) + (stage ? sizeof(*stage) : 0);
            /* Copy into independently owned, naturally aligned allocations.
             * The byte sequence itself need not be aligned. */
            p = cz_malloc(sizeof(h));
            if (!p) goto done;
            *p = h;
#define RESTORE(field, count) do { \
    size_t n = (size_t)h.count * sizeof(*p->field); \
    if (n) { \
        if (offset > size || n > size - offset || !(p->field = cz_malloc(n))) goto fail; \
        memcpy(p->field, data + offset, n); \
        offset += n; \
    } \
} while (0)
            RESTORE(raw, nraw);
            RESTORE(ins, n);
            RESTORE(pre, npre);
            RESTORE(k, nk);
            RESTORE(code, words);
            RESTORE(plain, plain_words);
#undef RESTORE
            if (offset != size) goto fail;
            if (stage) memcpy(stage, data + sizeof(h), sizeof(*stage));
            save_shader(src, len, stage, p);
            ++pack_hits;
        }
        goto done;
fail:
        sl_free(p);
        p = NULL;
done:
        cz_free(data);
        return p;
    }
    return NULL;
}
