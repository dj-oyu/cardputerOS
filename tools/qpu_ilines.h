/* Instruction-only replay. Merge twelve paths by line transition ordinal.
 * Four consecutive paths share a slice. Keep caches warm across batches. */
#pragma once
#include "qpu_cache.h"

enum { ILINES_LIMIT = 4096 };
typedef struct {
    uint32_t lines[12][ILINES_LIMIT], n[12];
    unsigned group, length, overflow;
    replay_cache_t slice[3], shared[4];
} ilines_t;

static inline void ilines_record(void *ctx, uint32_t line)
{
    ilines_t *p = ctx;
    unsigned i = p->group;
    if (p->n[i] == ILINES_LIMIT) { p->overflow = 1; return; }
    p->lines[i][p->n[i]++] = line;
    if (p->n[i] > p->length) p->length = p->n[i];
}

static inline void ilines_flush(ilines_t *p)
{
    for (unsigned j = 0; j < p->length; j++) {
        for (unsigned i = 0; i < p->group; i++) {
            if (j >= p->n[i]) continue;
            unsigned line = p->lines[i][j];
            replay_cache_t *s = &p->slice[i/4];
            uint64_t before = s->fills;
            cache_read(s, line, 64, 4);
            if (before == s->fills) continue;
            for (unsigned k = 0; k < 4; k++)
                cache_read(&p->shared[k], line, 256, 1u<<k);
        }
    }
    for (unsigned i = 0; i < p->group; i++) p->n[i] = 0;
    p->group = p->length = 0;
}
