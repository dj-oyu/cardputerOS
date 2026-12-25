/* Textures for the TMUs, see cz/v3d_tex.h.
 *
 * Layout (Mesa's vc4_tiling.c and vc4_resource.c describe it): 4x4 pixels are
 * a microtile.  A level at most 4 microtiles wide or high is rows of them
 * ("LT").  A larger one ("T") is 4 KiB tiles of 32x32 pixels, rows of tiles
 * running left to right and right to left in turn, each tile four 1 KiB
 * subtiles in an order that also depends on the row.  The smallest level
 * comes first in memory; level 0 starts on a 4 KiB boundary, and the TMU
 * finds the others from it and the size. */
#include <cz/v3d_tex.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <string.h>

#define LEVELS 11u
typedef struct {
    u8  *mem;
    u32  w, h, levels;
    u32  at[LEVELS], row[LEVELS];       /* offset and bytes of a pixel row, whole tiles */
    bool lt[LEVELS];
    bool target;                        /* cz_v3d_target_create()              */
    u32  bytes;
} tex_t;
static tex_t g_tex[CZ_V3D_TEX_MAX];

static tex_t *get(int id) { return id > 0 && id <= (int)CZ_V3D_TEX_MAX && g_tex[id - 1].mem ? &g_tex[id - 1] : NULL; }
static u32 pot(u32 v) { u32 p = 1; while (p < v) p <<= 1; return p; }

static void level_size(const tex_t *t, u32 l, u32 *w, u32 *h)
{
    *w = l ? CZ_MAX(pot(t->w) >> l, 1u) : t->w;
    *h = l ? CZ_MAX(pot(t->h) >> l, 1u) : t->h;
}

void cz_v3d_tex_clear(int id)
{
    const tex_t *t = get(id);
    if (t) memset(t->mem, 0, t->bytes);
}

static int create(u32 w, u32 h, bool target)
{
    int id = 0;
    while (id < (int)CZ_V3D_TEX_MAX && g_tex[id].mem) id++;
    if (id == (int)CZ_V3D_TEX_MAX) return -CZ_ENOMEM;
    tex_t *t = &g_tex[id];
    *t = (tex_t){ .w = w, .h = h, .target = target };
    if (target) t->levels = 1;
    else for (u32 s = CZ_MAX(pot(w), pot(h)); s; s >>= 1) t->levels++;
    u32 off = 0, first = 0;
    for (u32 l = t->levels; l-- > 0;) {
        u32 lw, lh;
        level_size(t, l, &lw, &lh);
        t->lt[l] = lw <= 16 || lh <= 16;
        const u32 to = t->lt[l] ? 3u : 31u;
        t->row[l] = ((lw + to) & ~to) * 4u;
        if (!l) { first = (4096u - (off & 4095u)) & 4095u; off += first; }
        t->at[l] = off;
        off += t->row[l] * ((lh + to) & ~to);
    }
    for (u32 l = 1; l < t->levels; l++) t->at[l] += first;     /* right below level 0 */
    t->mem = cz_dma_alloc(off, 4096);
    t->bytes = off;
    if (target) cz_v3d_tex_clear(id + 1);
    return t->mem ? id + 1 : -CZ_ENOMEM;
}

int cz_v3d_tex_create(u32 w, u32 h)
{
    if (!w || !h || w > CZ_V3D_TEX_MAX_SIZE || h > CZ_V3D_TEX_MAX_SIZE) return -CZ_EINVAL;
    return create(w, h, false);
}

/* Whole tiles of 32x32: the renderer then never writes past the picture, and
 * the smallest is "T" already, the one layout this has been tried with. */
int cz_v3d_target_create(u32 w, u32 h)
{
    if (!w || !h || w % CZ_V3D_TARGET_STEP || h % CZ_V3D_TARGET_STEP || w > CZ_V3D_TARGET_MAX_W || h > CZ_V3D_TARGET_MAX_H) return -CZ_EINVAL;
    return create(w, h, true);
}

u8 *cz_v3d_target_memory(int id, u32 *w, u32 *h)
{
    const tex_t *t = get(id);
    if (!t || !t->target) return NULL;
    *w = t->w;
    *h = t->h;
    return t->mem + t->at[0];
}

void cz_v3d_tex_free(int id)
{
    tex_t *t = get(id);
    if (t) { cz_dma_free(t->mem); t->mem = NULL; }
}

u32 cz_v3d_tex_levels(int id) { const tex_t *t = get(id); return t ? t->levels : 0; }
void cz_v3d_tex_size(int id, u32 level, u32 *w, u32 *h)
{
    const tex_t *t = get(id);
    if (t) level_size(t, level, w, h); else *w = *h = 0;
}

static u32 *pixel(const tex_t *t, u32 l, u32 x, u32 y)
{
    const u32 in = ((y & 3) * 4 + (x & 3)) * 4;
    u32 off;
    if (t->lt[l]) off = (y >> 2) * t->row[l] * 4 + (x >> 2) * 64;
    else {
        static const u8 order[2][4] = { { 0, 3, 1, 2 }, { 2, 1, 3, 0 } };
        const u32 across = t->row[l] >> 7, odd = y >> 5 & 1;
        const u32 tx = odd ? across - 1 - (x >> 5) : x >> 5;
        off = 4096 * ((y >> 5) * across + tx) + 1024u * order[odd][(y >> 4 & 1) * 2 + (x >> 4 & 1)] +
              ((y >> 2 & 3) * 4 + (x >> 2 & 3)) * 64;
    }
    return (u32 *)(void *)(t->mem + t->at[l] + off + in);
}

int cz_v3d_tex_write(int id, u32 level, u32 x, u32 y, u32 w, u32 h, const u32 *px, u32 stride)
{
    const tex_t *t = get(id);
    u32 lw, lh;
    if (!t || level >= t->levels) return -CZ_EINVAL;
    level_size(t, level, &lw, &lh);
    if (x > lw || y > lh || w > lw - x || h > lh - y) return -CZ_EINVAL;
    for (u32 j = 0; j < h; j++, px += stride)
        for (u32 i = 0; i < w; i++) *pixel(t, level, x + i, y + j) = px[i];
    return 0;
}

u32 cz_v3d_tex_pixel(int id, u32 level, u32 x, u32 y)
{
    const tex_t *t = get(id);
    return t && level < t->levels ? *pixel(t, level, x, y) : 0;
}

void cz_v3d_tex_build_levels(int id)
{
    const tex_t *t = get(id);
    for (u32 l = 1; t && l < t->levels; l++) {
        u32 w, h, sw, sh;
        level_size(t, l, &w, &h);
        level_size(t, l - 1, &sw, &sh);
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w; x++) {
                /* the 1 to 4 pixels above; level 1 of an odd size: the nearest ones */
                const u32 x0 = x * sw / w, y0 = y * sh / h;
                const u32 x1 = CZ_MIN(x0 + (sw > 1), sw - 1), y1 = CZ_MIN(y0 + (sh > 1), sh - 1);
                const u32 p[4] = { *pixel(t, l - 1, x0, y0), *pixel(t, l - 1, x1, y0), *pixel(t, l - 1, x0, y1), *pixel(t, l - 1, x1, y1) };
                u32 out = 0;
                for (int s = 0; s < 32; s += 8) {
                    u32 sum = 2;
                    for (int k = 0; k < 4; k++) sum += p[k] >> s & 255u;
                    out |= (sum >> 2) << s;
                }
                *pixel(t, l, x, y) = out;
            }
    }
}

bool cz_v3d_tex_config(int id, u32 mode, u32 p[2])
{
    const tex_t *t = get(id);
    if (!t) return false;
    const u32 levels = (mode >> 4 & 7u) >= CZ_V3D_TEX_NEAREST_MIP_NEAREST ? t->levels - 1 : 0;
    p[0] = CZ_PHYS_TO_BUS(t->mem + t->at[0]) | levels;          /* type 0: RGBA8888 */
    p[1] = (t->h & 2047u) << 20 | (t->w & 2047u) << 8 | (mode & 255u);
    return true;
}
