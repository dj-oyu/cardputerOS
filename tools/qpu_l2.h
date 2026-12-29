/* Optional host replay. Independent per-slice L1 caches feed one L2.
 * Tag ranges stand in for unknown physical base addresses. */
#pragma once
#include "qpu_tmu.h"

enum { L2_CODES = 1u << 24, L2_MODELS = 20 };
typedef struct {
    replay_cache_t cache;
    uint64_t instruction, texture, displaced_code, displaced_texture;
} l2_candidate_t;

typedef struct {
    replay_cache_t code[3], texture[3];
    l2_candidate_t models[L2_MODELS];
    unsigned slice;
} l2_trace_t;

/* 8, 16, 32, 64 KiB x 1, 2, 4, 8 ways. Last four shift code
 * by half a 4 KiB page at fixed four-way associativity. */
static inline unsigned l2_ways(unsigned k) { return k < 16 ? 1u << (k/4) : 4; }

static inline void l2_access(l2_trace_t *t, unsigned line, int code)
{
    for (unsigned k = 0; k < L2_MODELS; k++) {
        l2_candidate_t *m = &t->models[k];
        unsigned tag = code ? L2_CODES + line + (k >= 16 ? 32 : 0) : line;
        unsigned lines = 128u << (k%4), ways = l2_ways(k);
        unsigned last = (tag % (lines/ways))*ways + ways-1;
        unsigned victim = m->cache.tags[last];
        uint64_t before = m->cache.fills;
        cache_read(&m->cache, tag, lines, ways);
        if (m->cache.fills == before) continue;
        if (code) {
            m->instruction++;
            if (victim && victim <= L2_CODES) m->displaced_texture++;
        } else {
            m->texture++;
            if (victim > L2_CODES) m->displaced_code++;
        }
    }
}

static inline void l2_fetch(void *ctx, uint32_t line)
{
    l2_trace_t *t = ctx;
    replay_cache_t *c = &t->code[t->slice];
    uint64_t before = c->fills;
    cache_read(c, line, 64, 4);
    if (c->fills != before) l2_access(t, line, 1);
}

static inline void l2_sample(l2_trace_t *t, const uint32_t desc[2],
                             const float s[16], const float uv[16])
{
    unsigned w = desc[1]>>8 & 2047, h = desc[1]>>20 & 2047;
    unsigned linear = (desc[1]&255) == 5, n = 0, tags[64];
    replay_cache_t *c = &t->texture[t->slice];
    for (unsigned lane = 0; lane < 16; lane++)
        for (unsigned j = 0; j <= linear; j++)
            for (unsigned i = 0; i <= linear; i++) {
                unsigned x = tmu_coord(s[lane], w, linear, i);
                unsigned y = tmu_coord(uv[lane], h, linear, j);
                unsigned tile = (desc[0]-1)*65536u + tmu_tile(w,h,x,y);
                unsigned half = tile*2 + (y/2%2);
                unsigned a = 0;
                while (a < n && tags[a] != half) a++;
                if (a == n) tags[n++] = half;
            }
    for (unsigned i = 0; i < n; i++) {
        uint64_t before = c->fills;
        cache_read(c, tags[i], 128, 8);
        if (c->fills != before) l2_access(t, tags[i]/2, 0);
    }
}