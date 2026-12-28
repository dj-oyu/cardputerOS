/* Optional host-only VC4 hypotheses. Each tag is one plus its address.
 * The MRU tag is first within a set. No physical cache geometry is assumed. */
#pragma once
#include <stdint.h>

typedef struct {
    uint32_t tags[1024];  /* up to 32 KiB at 32 bytes per line */
    uint64_t fills;
} replay_cache_t;

static inline void cache_read(replay_cache_t *cache, unsigned address,
                              unsigned capacity, unsigned ways)
{
    uint32_t *set = cache->tags + address % (capacity / ways) * ways;
    uint32_t tag = address + 1;
    if (set[0] == tag) return;
    unsigned i = 1;
    while (i < ways && set[i] != tag) i++;
    if (i == ways) {
        cache->fills++;
        i--;
    }
    while (i) {
        set[i] = set[i-1];
        i--;
    }
    set[0] = tag;
}

typedef struct {
    replay_cache_t code[4], texture[4];
} replay_slice_t;

static inline void replay_fetch(void *ctx, uint32_t line)
{
    replay_slice_t *s = ctx;
    for (unsigned i = 0; i < 4; i++)
        cache_read(&s->code[i], line, 64, 1u << i);
}

/* Approximate tiled addressing on the normalized 32x32 footprint grid.
 * Interleave coordinates so nearby cells do not all share a set. */
static inline unsigned spread5(unsigned x)
{
    return (x & 1) | (x & 2) << 1 | (x & 4) << 2 | (x & 8) << 3 | (x & 16) << 4;
}

static inline void replay_sample(replay_slice_t *s, unsigned x, unsigned y)
{
    unsigned id = spread5(x) | (spread5(y) << 1);
    for (unsigned i = 0; i < 4; i++)
        cache_read(&s->texture[i], id, 16u << i, 4);
}
