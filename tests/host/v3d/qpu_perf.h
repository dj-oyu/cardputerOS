/* Host-only issue model for the VC4 subset in qpu_sim.h. Feed executed
 * words in order, including branch and end delay slots. A trace represents
 * one 16-lane group at a time. It does not schedule the chip's other QPUs.
 * A zeroed instance starts cold, with zero latency penalties. Keep the
 * instance for repeated groups of the same program to reuse the cache. */
#pragma once
#include <stdint.h>

/* Model parameters, not claims about the physical cache geometry. */
#ifndef QPERF_LINE_WORDS
#define QPERF_LINE_WORDS 8u
#endif
#ifndef QPERF_LINES
#define QPERF_LINES 64u
#endif

typedef struct {
    uint32_t tmu_latency, miss_latency;       /* cycles from issue, cycles per line fill */
    uint64_t sb_ready;                        /* earliest acquisition, absolute cycle */
    uint64_t words, dual, branches, valid_cycles;
    uint64_t icache_hits, icache_misses;
    uint64_t tmu_quads, tmu_wait, fifo_errors;
    uint64_t sb_at, sb_count, sb_wait;        /* most recent arrival, acquires, total wait */
    uint64_t cycles;                          /* elapsed cycles on this timeline */
    uint32_t tags[QPERF_LINES];               /* line + 1, zero means invalid */
    uint64_t ready[2];                        /* TMU0 response FIFO */
    unsigned head, pending, locked;
    void (*fetch)(void *, uint32_t);
    void *fetch_ctx;
    void (*issue)(void *, uint32_t, uint64_t);
    void *issue_ctx;
    uint32_t previous_line;
} qperf_t;

static inline void qperf_step(qperf_t *p, uint32_t pc, uint64_t word)
{
    if (p->issue) p->issue(p->issue_ctx, pc, word);
    const uint32_t line = pc / QPERF_LINE_WORDS;
    if (p->fetch && p->previous_line != line+1u) {
        p->fetch(p->fetch_ctx, line);
        p->previous_line = line+1u;
    }
    uint32_t *tag = &p->tags[line % QPERF_LINES];
    if (*tag == line + 1u) {
        p->icache_hits++;
    } else {
        *tag = line + 1u;
        p->icache_misses++;
        p->cycles += p->miss_latency;
    }
    const uint32_t sig = (uint32_t)(word >> 60);
    if (sig == 15u) {
        p->branches++;
    } else {
        /* Count issued ALU pairs independently of predicated writeback.
         * A load-immediate's literal occupies the opcode bits. */
        if (sig != 14u && ((word >> 24) & 31u) && ((word >> 29) & 7u))
            p->dual++;
        const uint32_t a = ((word >> 49) & 7u) ? (uint32_t)(word >> 38) & 63u : 39u;
        const uint32_t b = ((word >> 46) & 7u) ? (uint32_t)(word >> 32) & 63u : 39u;
        if (sig == 10u) {
            if (!p->pending) {
                p->fifo_errors++;
            } else {
                uint64_t ready = p->ready[p->head];
                if (ready > p->cycles) {
                    p->tmu_wait += ready - p->cycles;
                    p->cycles = ready;
                }
                p->head ^= 1u;
                p->pending--;
            }
        }
        if (!p->locked && (sig == 4u || (a >= 44u && a <= 46u) || (b >= 44u && b <= 46u))) {
            p->locked = 1;
            p->sb_count++;
            p->sb_at = p->cycles;
            if (p->sb_ready > p->cycles) {
                p->sb_wait += p->sb_ready - p->cycles;
                p->cycles = p->sb_ready;
            }
        }
        if (sig == 5u) p->locked = 0;
        /* T only stages the coordinate. S submits four quads. The result
         * latency overlaps subsequent instructions and cache fills. */
        if (a == 56u || b == 56u) {
            if (p->pending == 2u) {
                p->fifo_errors++;
            } else {
                p->ready[(p->head + p->pending) & 1u] = p->cycles + p->tmu_latency;
                p->pending++;
                p->tmu_quads += 4;
            }
        }
    }
    p->words++;
    p->valid_cycles += 4;
    p->cycles += 4;
}
