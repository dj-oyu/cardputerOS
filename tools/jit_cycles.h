/* Host-only, aggregate fragment QPU cycle estimate (event 15), not wall
 * time. Feed actual qsim paths. Keep this scratch off the target stack. */
#pragma once

#include "../tests/host/v3d/qpu_perf.h"
#include "qpu_ilines.h"
#include "qpu_issue.h"
#include "qpu_l2.h"

typedef struct {
    qperf_t perf;
    ilines_t paths;
    issue_trace_t issue;
    fetch_trace_t fetch;
    l2_trace_t l2;
    uint64_t done[12], release[3];
    unsigned groups, group;
} jit_cycles_t;

typedef struct {
    uint64_t predicted_cycles, issue_cycles, fetch_cycles, tmu_cycles, scoreboard_cycles;
    uint64_t ic_fills, conflict_fills, l2_fills, texture_fills;
} jit_cost_t;

static inline void jit_cycles_flush(jit_cycles_t *m)
{
    /* qpu_fetch model 3, staggered four-stream hypothesis. */
    fetch_run(&m->fetch, 3, 2, 5, 4);
    for (unsigned i = 0; i < 4; i++) m->fetch.stream[i].count = 0;
}

/* A new tile restarts lane and scoreboard clocks, retaining cache tags. */
static inline void jit_cycles_tile(jit_cycles_t *m)
{
    if (m->group % 4) jit_cycles_flush(m);
    if (m->paths.group) ilines_flush(&m->paths);
    for (unsigned i = 0; i < 12; i++) m->done[i] = 16*i;
    memset(m->release, 0, sizeof(m->release));
    m->group = 0;
}

static inline void jit_cycles_fetch(void *ctx, uint32_t line)
{
    jit_cycles_t *m = ctx;
    ilines_record(&m->paths, line);
    /* The mixed code/texture fit used one code stream per slice. */
    if (!(m->group % 4)) l2_fetch(&m->l2, line);
}

static inline void jit_cycles_reset(jit_cycles_t *m)
{
    memset(m, 0, sizeof(*m));
    m->perf.fetch = jit_cycles_fetch;
    m->perf.fetch_ctx = m;
    m->perf.issue = issue_word;
    m->perf.issue_ctx = &m->issue;
    m->issue.fetch = &m->fetch;
    m->fetch.pending = &m->perf.pending;
    m->perf.tmu_latency = 84;
    jit_cycles_tile(m);
}

static inline qperf_t *jit_cycles_begin(jit_cycles_t *m)
{
    issue_begin(&m->issue, m->group);
    m->l2.slice = m->issue.slice;
    m->perf.previous_line = 0;
    m->perf.cycles = m->done[m->group % 12];
    m->perf.sb_ready = m->release[m->issue.slice];
    return &m->perf;
}

static inline void jit_cycles_sample(jit_cycles_t *m, const uint32_t desc[2],
                                     const float s[16], const float t[16])
{
    l2_sample(&m->l2, desc, s, t);
}

static inline int jit_cycles_end(jit_cycles_t *m)
{
    qperf_t *p = &m->perf;
    if (p->fifo_errors || p->pending || p->locked) return 0;
    m->done[m->group % 12] = m->release[m->issue.slice] = p->cycles;
    m->groups++;
    if (!(++m->group % 4)) jit_cycles_flush(m);
    if (++m->paths.group == 12) ilines_flush(&m->paths);
    return !m->fetch.overflow && !m->paths.overflow;
}

static inline jit_cost_t jit_cycles_finish(jit_cycles_t *m)
{
    jit_cycles_tile(m);
    /* Rounded frozen parameters from the 250 MHz 'miss' TMU wait fit
     * (miss_model.py) and 'evictions' fit (overlap_model.py). Fitted weights
     * include overlap; do not treat them as per-instruction latencies. */
    const fetch_model_t *f = &m->fetch.model[3];
    const l2_candidate_t *mixed = &m->l2.models[10];
    jit_cost_t c = {0};
    uint64_t serial = 0;
    for (unsigned i = 0; i < 3; i++) {
        serial += m->issue.serial[i].fills;
        c.texture_fills += m->l2.texture[i].fills;
    }
    c.ic_fills = f->misses;
    c.conflict_fills = mixed->displaced_code + mixed->displaced_texture;
    c.l2_fills = m->perf.tmu_quads ? mixed->instruction + mixed->texture :
                                    m->paths.shared[2].fills;
    const double exposed = (f->wait - f->concurrent) / 80.0;
    const double overlap = f->concurrent / 80.0;
    c.issue_cycles = m->perf.valid_cycles +
        (uint64_t)(34.02841*m->groups + 0.033896*m->issue.acc1 + .5);
    c.fetch_cycles = (uint64_t)((69.42119 + (m->perf.tmu_quads ? 19.38224 : 0))*exposed +
                     3.02539*overlap + 2.80016*serial + 6.75124*c.l2_fills +
                     2.61412*c.conflict_fills + .5);
    c.tmu_cycles = (uint64_t)(0.895061*(0.548274*m->perf.tmu_wait + 22.711523*c.texture_fills) + .5);
    c.scoreboard_cycles = (uint64_t)(0.044387*m->perf.sb_wait + .5);
    c.predicted_cycles = c.issue_cycles + c.fetch_cycles + c.tmu_cycles + c.scoreboard_cycles;
    return c;
}
