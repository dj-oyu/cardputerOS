/* Dynamic issue proxies. Count encoded operands, not predicate outcomes. */
#pragma once
#include <stdint.h>
#include "qpu_fetch.h"

typedef struct {
    fetch_trace_t *fetch;
    uint64_t jumps, sfu, r4_early, raw2, acc1, divergent;
    replay_cache_t serial[3];
    uint32_t pc_next, step, written[68], result;
    unsigned slice, leader;
    uint32_t leader_line[4096];
    unsigned leader_count, previous, ordinal;
} issue_trace_t;

static inline void issue_begin(issue_trace_t *p, unsigned group)
{
    p->pc_next = p->step = p->previous = p->ordinal = p->result = 0;
    for (unsigned i = 0; i < 68; i++) p->written[i] = 0;
    p->slice = group/4%3;
    p->leader = group%4 == 0;
    if (p->fetch) {
        p->fetch->lane = group%4;
        p->fetch->slice = p->slice;
    }
    if (p->leader) p->leader_count = 0;
}

static inline void issue_word(void *ctx, uint32_t pc, uint64_t w)
{
    issue_trace_t *p = ctx;
    unsigned n = ++p->step, sig = w >> 60, line = pc/8;
    p->jumps += pc != p->pc_next;
    p->pc_next = pc+1;
    if (p->previous != line+1) {
        p->previous = line+1;
        if (p->fetch) fetch_record(p->fetch, n-1, line);
        cache_read(&p->serial[p->slice], line, 64, 4);
        if (p->ordinal < 4096) {
            if (p->leader) p->leader_line[p->leader_count++] = line;
            else p->divergent += p->ordinal >= p->leader_count || p->leader_line[p->ordinal] != line;
        }
        p->ordinal++;
    }
    if (sig == 15) return;
    if (sig != 14) {
        unsigned used = 0;
        if ((w >> 24) & 31) used |= (1u << ((w>>9)&7)) | (1u << ((w>>6)&7));
        if ((w >> 29) & 7) used |= (1u << ((w>>3)&7)) | (1u << (w&7));
        for (unsigned i = 0; i < 4; i++)
            if ((used & (1u<<i)) && n > 1 && p->written[64+i] == n-1) p->acc1++;
        for (unsigned i = 0; i < 2; i++) {
            unsigned r = (w >> (18-6*i)) & 63;
            if ((used & (64u<<i)) && (!i || sig != 13) && r < 32 &&
                n > 2 && p->written[r+32*i] == n-2) p->raw2++;
        }
        if ((used & 16) && p->result) {
            p->r4_early += n == p->result+3;
            p->result = 0;
        }
    }
    if (sig == 8 || sig == 10) p->result = 0;
    for (unsigned i = 0; i < 2; i++) {
        if (!((w >> (49-3*i)) & 7)) continue;
        unsigned r = (w >> (38-6*i)) & 63;
        if (r < 32) p->written[r+32*(i^((w>>44)&1))] = n;
        else if (r <= 35) p->written[32+r] = n;
        else if (r >= 52 && r <= 55) {
            p->sfu++;
            p->result = n;
        }
    }
}
