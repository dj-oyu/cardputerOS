/* Host-only four-stream instruction fetch hypotheses. Times in QPU words.
 * A slice has one shared cache. Fills in flight can serve multiple QPUs.
 * Warp scheduling, TMU waits and cross-slice contention are not modelled. */
#pragma once
#include "qpu_cache.h"
#include <string.h>

enum { FETCH_MAX = 4096, FETCH_MODELS = 4 };
typedef struct {
    uint32_t at[FETCH_MAX], line[FETCH_MAX], count;
    uint8_t pending[FETCH_MAX];
} fetch_stream_t;

typedef struct {
    replay_cache_t cache[3];
    uint64_t misses, wait, joined, queue, concurrent;
} fetch_model_t;

typedef struct {
    fetch_stream_t stream[4];
    fetch_model_t model[FETCH_MODELS];
    unsigned lane, slice, overflow;
    const unsigned *pending;  /* TMU requests before issuing this word */
} fetch_trace_t;

static inline void fetch_record(fetch_trace_t *f, unsigned word, unsigned line)
{
    fetch_stream_t *s = &f->stream[f->lane];
    if (s->count == FETCH_MAX) { f->overflow = 1; return; }
    s->pending[s->count] = f->pending && *f->pending;
    s->at[s->count] = word;
    s->line[s->count++] = line;
}

/* A wait incurred by two consumers counts twice (aggregate QPU cycles).
 * LRU allocates on request. A matching in-flight request joins its fill. */
static inline void fetch_run(fetch_trace_t *f, unsigned model, unsigned slots,
                             unsigned latency, unsigned stagger)
{
    fetch_model_t *m = &f->model[model];
    replay_cache_t *c = &m->cache[f->slice];
    unsigned ready[4] = {0}, tag[4] = {0}, pos[4] = {0}, delay[4] = {0};
    unsigned next[4];
    for (unsigned i = 0; i < 4; i++)
        next[i] = f->stream[i].count ? f->stream[i].at[0]+i*stagger : UINT32_MAX;
    for (;;) {
        unsigned i = 0;
        for (unsigned k = 1; k < 4; k++) if (next[k] < next[i]) i = k;
        unsigned now = next[i];
        if (now == UINT32_MAX) break;
        fetch_stream_t *s = &f->stream[i];
        unsigned line = s->line[pos[i]], free_slot = 0, until = now;
        for (unsigned j = 0; j < slots; j++) {
            if (ready[j] < ready[free_slot]) free_slot = j;
            if (ready[j] > now && tag[j] == line) until = ready[j];
        }
        if (until > now) {
            m->joined++;
        } else {
            uint32_t *set = c->tags + (line%16)*4;
            unsigned t = line+1;
            int hit = set[0]==t || set[1]==t || set[2]==t || set[3]==t;
            if (!hit && ready[free_slot] > now) {
                /* Retry at completion so intervening requests see the old set. */
                until = ready[free_slot];
                m->queue += 4*(until-now);
                m->wait += 4*(until-now);
                if (s->pending[pos[i]]) m->concurrent += 4*(until-now);
                delay[i] += until-now;
                next[i] = until;
                continue;
            }
            cache_read(c, line, 64, 4);
            if (!hit) {
                m->misses++;
                tag[free_slot] = line;
                ready[free_slot] = until = now+latency;
            }
        }
        m->wait += 4*(until-now);
        if (s->pending[pos[i]]) m->concurrent += 4*(until-now);
        delay[i] += until-now;
        next[i] = ++pos[i] < s->count ? s->at[pos[i]] + delay[i] + i*stagger : UINT32_MAX;
    }
}

static inline void fetch_flush(fetch_trace_t *f)
{
    fetch_run(f, 0, 1, 5, 0);
    fetch_run(f, 1, 2, 5, 0);
    fetch_run(f, 2, 4, 5, 0);
    fetch_run(f, 3, 2, 5, 4);
    for (unsigned i = 0; i < 4; i++) f->stream[i].count = 0;
}
