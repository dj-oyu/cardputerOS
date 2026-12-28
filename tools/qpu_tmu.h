/* Host-only QRP2, level zero RGBA8888, clamp-to-edge. Each backing
 * texture is 4 KiB aligned, so assign a distinct range of microtile tags.
 * Only the relative address within each texture can be recovered. */
#pragma once
#include "qpu_cache.h"
#include <math.h>

static inline int tmu_valid(const uint32_t *pairs, unsigned i)
{
    unsigned id = pairs[2*i], p = pairs[2*i+1];
    unsigned w = p >> 8 & 2047, h = p >> 20 & 2047;
    unsigned mode = p & 255;
    /* Parameter 1: clamp both axes and use the same min/mag filter. */
    if (!id || id > i+1 || (p & 0x80080000u) || !w || !h || w > 1024 || h > 1024 ||
        (mode != 5 && mode != 0x95)) return 0;
    return pairs[2*(id-1)] == id && (pairs[2*(id-1)+1] >> 8) == (p >> 8);
}

/* Same ordering as pixel() in drivers/vc/v3d_tex.c, in 64-byte units. */
static inline unsigned tmu_tile(unsigned w, unsigned h, unsigned x, unsigned y)
{
    if (w <= 16 || h <= 16) return (y>>2)*((w+3)>>2) + (x>>2);
    static const unsigned order[2][4] = {{0,3,1,2}, {2,1,3,0}};
    unsigned cols = (w+31)>>5, odd = y>>5 & 1;
    unsigned tx = odd ? cols-1-(x>>5) : x>>5;
    unsigned quadrant = (y>>4 & 1)*2 + (x>>4 & 1);
    return ((y>>5)*cols + tx)*64 + order[odd][quadrant]*16 + (y>>2 & 3)*4 + (x>>2 & 3);
}

static inline unsigned tmu_coord(float u, unsigned size, int linear, unsigned tap)
{
    if (!(u > 0)) return 0;
    if (u >= 1) return size-1;
    int x = (int)floorf(u*size - (linear ? .5f : 0.f)) + (int)tap;
    return x < 0 ? 0 : (unsigned)x < size ? (unsigned)x : size-1;
}

/* Four widths crossed with four byte budgets. Entries 16..19
 * ablate one descriptor field each at 64 B / 8 KiB. */
enum { TMU_GRID = 16, TMU_BASE = 20, TMU_MODELS = TMU_BASE + 3*TMU_GRID };
typedef struct { replay_cache_t model[TMU_MODELS]; } tmu_grid_t;

static inline void tmu_grid_request(tmu_grid_t *grid, const uint32_t desc[2],
                                    const float s[16], const float t[16])
{
    unsigned tags[8][64], n[8] = {0};
    unsigned width = desc[1] >> 8 & 2047, height = desc[1] >> 20 & 2047;
    unsigned linear = (desc[1] & 255) == 5;
    for (unsigned lane = 0; lane < 16; lane++) {
        for (unsigned j = 0; j <= linear; j++) {
            unsigned y = tmu_coord(t[lane], height, linear, j);
            for (unsigned i = 0; i <= linear; i++) {
                unsigned x = tmu_coord(s[lane], width, linear, i);
                unsigned base = (desc[0]-1)*65536u;
                unsigned tile = tmu_tile(width, height, x, y);
                unsigned addr = (base+tile)*64 + (y%4)*16 + (x%4)*4;
                unsigned candidates[8] = {
                    addr>>5, addr>>6, addr>>7, addr>>8,
                    base+(y*width+x)/16, tile,
                    base+tmu_tile(128,128,tmu_coord(s[lane],128,linear,i),
                                            tmu_coord(t[lane],128,linear,j)),
                    base+tmu_tile(width,height,tmu_coord(s[lane],width,0,0),
                                             tmu_coord(t[lane],height,0,0))
                };
                for (unsigned v = 0; v < 8; v++) {
                    unsigned k = 0;
                    while (k < n[v] && tags[v][k] != candidates[v]) k++;
                    if (k == n[v]) tags[v][n[v]++] = candidates[v];
                }
            }
        }
    }
    for (unsigned k = 0; k < TMU_MODELS; k++) {
        unsigned slot = k < TMU_BASE ? k : (k-TMU_BASE)%TMU_GRID;
        unsigned ways = k < TMU_BASE ? 4 : (unsigned[]){1,2,8}[(k-TMU_BASE)/TMU_GRID];
        unsigned v = slot < TMU_GRID ? slot/4 : slot-TMU_GRID+4;
        unsigned lines = slot < TMU_GRID ? (4096u << (slot%4))/(32u << v) : 128;
        for (unsigned j = 0; j < n[v]; j++)
            cache_read(&grid->model[k], tags[v][j], lines, ways);
    }
}

static inline void tmu_request(replay_slice_t *slice, const uint32_t desc[2],
                               const float s[16], const float t[16])
{
    unsigned w = desc[1] >> 8 & 2047, h = desc[1] >> 20 & 2047;
    unsigned linear = (desc[1] & 255) == 5;
    unsigned tags[64], n = 0;
    for (unsigned lane = 0; lane < 16; lane++) {
        for (unsigned j = 0; j <= linear; j++) {
            unsigned y = tmu_coord(t[lane], h, linear, j);
            for (unsigned i = 0; i <= linear; i++) {
                unsigned x = tmu_coord(s[lane], w, linear, i);
                unsigned tag = (desc[0]-1)*65536u + tmu_tile(w,h,x,y);
                unsigned k = 0;
                while (k < n && tags[k] != tag) k++;
                if (k == n) tags[n++] = tag;
            }
        }
    }
    for (unsigned i = 0; i < n; i++)
        for (unsigned k = 0; k < 4; k++)
            cache_read(&slice->texture[k], tags[i], 16u << k, 4);
}
