/* Client pointers, VBO contents and uniforms can all change at the next
 * draw. Workers only see the values consumed by this draw, never GL state. */
enum {
    PROJECT_PARTS = 4, PROJECT_GROUP = 128,
    PROJECT_LIMIT = PROJECT_PARTS * PROJECT_GROUP, PROJECT_MIN = 96
};
/* Short bursts of worker activity can fall between governor samples.
 * Wait for two substantial bursts before hinting. No timer runs here:
 * only a new drain can renew the hint. */
struct project_load {
    u64 window, previous, last_hint;
    unsigned faces;
};

static bool project_busy(struct project_load *load, u64 now, unsigned faces)
{
    if (now - load->window > 100000) {
        load->window = now;
        load->faces = 0;
    }
    load->faces += faces;
    if (load->faces < 8 * PROJECT_LIMIT) return false;
    load->faces = 0;
    load->window = now;
    u64 prev = load->previous;
    load->previous = now;
    if (!prev || now - prev > 100000 || now - load->last_hint < 100000)
        return false;
    load->last_hint = now;
    return true;
}

struct project_queue {
    unsigned count, room, span, last_transform;
    float *first_stream;
    struct project_input {
        u32 xy[3];
        i16 z[3];
        u16 transform;
        union { float rgb[3]; u32 packed; };
    } in[PROJECT_LIMIT];
    layer_projection transforms[PROJECT_LIMIT];
    struct project_block {
        unsigned vertices, count;
        u16 indices[3*PROJECT_GROUP];
        float stream[3*PROJECT_GROUP*5];
    } blocks[PROJECT_LIMIT/PROJECT_GROUP];
    struct project_load load;
};

/* The common draw already proved count != 0 and passes changed=false.
 * Fold away the transform checks and copy in that caller. */
static inline __attribute__((always_inline)) bool project_push(struct project_queue *q, const layer_projection *t,
                                const u8 *src, const u8 *indices, const float *rgb, bool changed, u32 packed)
{
    /* No deferred failure: Q14 rotation has L1 norm <= 1.5. Bound either
     * delta by 1.5*16384 + 4096 + 2048 = 30720 before dividing by >= 16.
     * Larger transforms or coordinates use the exact synchronous check. */
    const unsigned count = q->count;
    const bool snapshot = !count || changed;
    if (count == PROJECT_LIMIT) return false;
    if (snapshot &&
        (t->zoom < 4 || __builtin_abs(t->ox) > 8192 || __builtin_abs(t->oy) > 8192 ||
         __builtin_abs(t->sx) > 2048 || __builtin_abs(t->sy) > 2048)) return false;
    struct project_input *in = &q->in[count];
    /* Read exactly six bytes per vertex even for the final element.
     * In a signed 14-bit value bits 13, 14 and 15 are equal. Check both
     * halves of each XY word before publishing the snapshot. */
    u32 high = 0;
    unsigned zrange = 0;
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 3
#endif
    for (int i = 0; i < 3; ++i) {
        u16 id;
        u32 xy;
        i16 z;
        __builtin_memcpy(&id, indices + 2*i, 2);
        __builtin_memcpy(&xy, src + 6*id, 4);
        __builtin_memcpy(&z, src + 6*id + 4, 2);
        high |= xy ^ (xy >> 1);
        zrange |= (unsigned)(z + 8192);
        in->xy[i] = xy;
        in->z[i] = z;
    }
    if ((high & 0x60006000u) || zrange >= 16384u) return false;
    /* Dense transform snapshots keep a run of draws in adjacent cache
     * lines. The first successful push after a drain starts a new run. */
    unsigned slot = count ? q->last_transform : 0;
    if (snapshot) {
        if (count) ++slot;
        q->last_transform = slot;
        q->transforms[slot] = *t;
    }
    if (packed) {
        in->transform = slot | 0x8000u;
        in->packed = packed;
    } else {
        in->transform = slot;
        __builtin_memcpy(in->rgb, rgb, sizeof in->rgb);
    }
    q->count = count + 1;
    return true;
}

static void project_group(void *arg, int item, int core)
{
    (void)core;
    struct project_queue *q = arg;
    unsigned first = item * q->span;
    unsigned end = first + q->span;
    if (end > q->count) end = q->count;
    struct project_block *block = &q->blocks[item];
    /* Only the first output offset is known before rejection. */
    float *stream = !item && q->first_stream ? q->first_stream : block->stream;
    unsigned n = 0, count = 0, base = 0;
    u64 rg = 0;
    u32 blue = 0, last_packed = 0;
    struct { i16 x, y; u16 id; } cache[32] = {0};
    for (unsigned i = first; i < end; ++i) {
        const struct project_input *in = &q->in[i];
        const layer_projection *t = &q->transforms[in->transform & 0x7fffu];
        layer_point xy[3];
        unsigned common = 15;
        /* Keep coordinates relative to the viewport centre through
         * culling and packing. project_push proved the 11-bit bound,
         * so identity rotation needs no overflow sentinel check. */
        const bool identity = t->co == 16384 && !t->sn;
        for (int j = 0; j < 3; ++j) {
            i16 x = (i16)in->xy[j], y = (i16)(in->xy[j] >> 16), z = in->z[j];
            layer_point p;
            if (identity) {
                int dx = x + t->ox + z / 6 - t->sx;
                int dy = t->sy - (y + t->oy + z / 2);
                p.x = dx < 0 ? -((-dx) >> t->zoom) : dx >> t->zoom;
                p.y = dy < 0 ? -((-dy) >> t->zoom) : dy >> t->zoom;
            } else {
                p = layer_project_exact(t, x, y, z);
                p.x -= t->cx;
                p.y -= t->cy;
            }
            xy[j] = p;
            common &= (p.x < -t->cx) | ((p.x >= t->cx) << 1) |
                      ((p.y < -t->cy) << 2) | ((p.y >= t->cy) << 3);
        }
        u64 a, b, d;
        __builtin_memcpy(&a, xy, 8);
        __builtin_memcpy(&b, xy+1, 8);
        __builtin_memcpy(&d, xy+2, 8);
        if (common || a == b || b == d || a == d) continue;
        u64 next_rg;
        u32 next_blue;
        /* Opaque byte colours are nonzero. Reuse the decoded bits across
         * adjacent faces, but never across a floating-point colour. */
        if ((in->transform & 0x8000u) && last_packed && last_packed == in->packed) {
            next_rg = rg;
            next_blue = blue;
        } else if (in->transform & 0x8000u) {
            u32 rgb = last_packed = in->packed;
            float pair[] = {color_byte[rgb & 255], color_byte[(rgb >> 8) & 255]};
            __builtin_memcpy(&next_rg, pair, 8);
            __builtin_memcpy(&next_blue, &color_byte[(rgb >> 16) & 255], 4);
        } else {
            last_packed = 0;
            __builtin_memcpy(&next_rg, in->rgb, 8);
            __builtin_memcpy(&next_blue, in->rgb+2, 4);
        }
        if (next_rg != rg || next_blue != blue) {
            base = n;
            rg = next_rg;
            blue = next_blue;
        }
        for (int j = 0; j < 3; ++j) {
            int x = xy[j].x, y = xy[j].y;
            unsigned h = ((u32)x + 17u*(u32)y) & 31;
            if (cache[h].id > base && cache[h].x == x && cache[h].y == y) {
                block->indices[count++] = cache[h].id - 1;
                continue;
            }
            float *dst = stream + n*5;
            dst[0] = x*16.f + (x < 0 ? -.25f : .25f);
            dst[1] = y*16.f + (y < 0 ? -.25f : .25f);
            __builtin_memcpy(dst+2, &rg, 8);
            __builtin_memcpy(dst+4, &blue, 4);
            block->indices[count++] = n++;
            cache[h].x = x;
            cache[h].y = y;
            cache[h].id = n;
        }
    }
    block->vertices = n;
    block->count = count;
}

static void project_run(struct project_queue *q)
{
    /* Keep the tail in a single wave with similar work on each core. */
    if (q->count >= PROJECT_MIN) {
        q->span = (q->count + PROJECT_PARTS - 1) / PROJECT_PARTS;
        cz_parallel_for(PROJECT_PARTS, project_group, q);
    } else if (q->count) {
        q->span = q->count;
        project_group(q, 0, 0);
    }
}
