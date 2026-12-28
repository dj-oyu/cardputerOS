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

/* Each record owns its own arrays. A failure at any point can be
 * unwound by sl_free, including a partially restored variant set. */
static sl_prog_t *restore_program(const u8 *data, size_t size, size_t *offset, size_t layout)
{
    if (*offset > size || size - *offset < sizeof(sl_prog_t) + layout) return NULL;
    sl_prog_t *p = cz_malloc(sizeof(*p));
    if (!p) return NULL;
    memcpy(p, data + *offset, sizeof(*p));
    *offset += sizeof(*p) + layout;
    p->ins = p->raw = p->pre = NULL;
    p->code = p->plain = NULL;
    p->k = NULL;
    memset(p->variant, 0, sizeof(p->variant));
    if (p->nguards > CZ_ARRAY_SIZE(p->guards)) goto fail;
#define RESTORE(field, count) do { \
    size_t n = (size_t)p->count * sizeof(*p->field); \
    if (n) { \
        if (n > size - *offset || !(p->field = cz_malloc(n))) goto fail; \
        memcpy(p->field, data + *offset, n); \
        *offset += n; \
    } \
} while (0)
    RESTORE(raw, nraw);
    RESTORE(ins, n);
    RESTORE(pre, npre);
    RESTORE(k, nk);
    RESTORE(code, words);
    RESTORE(plain, plain_words);
#undef RESTORE
    return p;
fail:
    sl_free(p);
    return NULL;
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
            size_t offset = 0;
            p = restore_program(data, size, &offset, stage ? sizeof(*stage) : 0);
            if (!p) goto done;
            u32 mask;
            if (sizeof(mask) > size - offset) goto fail;
            memcpy(&mask, data + offset, sizeof(mask));
            offset += sizeof(mask);
            if ((mask >> CZ_ARRAY_SIZE(p->variant)) || (mask && stage)) goto fail;
            for (unsigned j = 0; j < CZ_ARRAY_SIZE(p->variant); ++j) {
                if (!(mask & (1u << j))) continue;
                p->variant[j] = restore_program(data, size, &offset, 0);
                if (!p->variant[j]) goto fail;
            }
            if (offset != size) goto fail;
            if (stage) memcpy(stage, data + sizeof(*p), sizeof(*stage));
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
