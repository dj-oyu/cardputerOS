/* Heavy CPU workloads cut into independent units (owner: services/heavy).
 *
 * These exist to develop and measure the multicore scheduler: the same units
 * can run on one core today and on several later, and the digest shows
 * whether every unit ran exactly once, in a legal order, with its registers
 * and memory intact.
 *
 * The contract that makes a unit safe on any core:
 *   - cz_heavy_unit() calls no kernel function: no heap, log, lock or yield.
 *     It needs less than 8 KiB of stack, the MMU on (caches) and FP/SIMD enabled.
 *   - Two units may run at the same time unless one depends on the other.
 *     All dependencies are listed by cz_heavy_ndeps() / cz_heavy_succs(), and
 *     always point from a lower index to a higher one, so index order is legal.
 *   - Whoever runs a unit must make its writes visible before starting its
 *     successors (release / acquire).
 *   - A unit runs once per cz_heavy_reset().                                */
#pragma once
#include <cz/types.h>

typedef enum {
    CZ_HEAVY_MANDEL = 0,  /* doubles; unit cost varies by > 100x             */
    CZ_HEAVY_HASH,        /* SHA-256; every unit costs the same              */
    CZ_HEAVY_MEM,         /* reads 8 MiB over and over: limited by the DRAM  */
    CZ_HEAVY_WAVE,        /* edit distance; unit (r,c) needs (r-1,c), (r,c-1) */
    CZ_HEAVY_COMPILE,     /* a small compiler: files, packages, program      */
    CZ_HEAVY_KINDS
} cz_heavy_kind_t;

#define CZ_HEAVY_CORES     4
#define CZ_HEAVY_SCALE_MAX 8      /* the wave cells are u16 */

typedef struct {
    cz_heavy_kind_t kind;
    int             scale;
    int             n;        /* number of units                             */
    u32            *result;   /* one per unit                                */
    void           *mem;      /* the kind's data                             */
} cz_heavy_t;

const char *cz_heavy_name(cz_heavy_kind_t kind);       /* NULL: no such kind */
/* Bytes that cz_heavy_init() wants (16-byte aligned); 0 = bad argument. */
size_t cz_heavy_mem_size(cz_heavy_kind_t kind, int scale);
/* Fill in h and prepare mem, a few tens of ms.  0 or -CZ_EINVAL. */
int    cz_heavy_init(cz_heavy_t *h, cz_heavy_kind_t kind, int scale, void *mem);
/* Get ready to run all units (again). */
void   cz_heavy_reset(cz_heavy_t *h);
/* core: 0..CZ_HEAVY_CORES-1.  Selects scratch memory, so two units that run at
 * the same time need different numbers. */
void   cz_heavy_unit(const cz_heavy_t *h, int i, int core);
int    cz_heavy_ndeps(const cz_heavy_t *h, int i);          /* 0..255 */
int    cz_heavy_succs(const cz_heavy_t *h, int i, int out[2]); /* 0..2 */
/* Digest of all results, whatever the order they ran in. */
u32    cz_heavy_digest(const cz_heavy_t *h);
/* The right digest for this kind at scale 1. */
u32    cz_heavy_golden(cz_heavy_kind_t kind);

/* What a schedule of units that take t_us[] would need on `cores` cores, with
 * free communication and no shared-memory slowdown: a bound to compare a real
 * scheduler with. */
typedef struct {
    u64 work_us;      /* sum of all units: one core                          */
    u64 span_us;      /* longest dependency chain: any number of cores       */
    u64 split_us;     /* one contiguous range of units per core              */
    u64 queue_us;     /* one shared FIFO of ready units                      */
} cz_heavy_plan_t;
#define CZ_HEAVY_PLAN_CORES 8
/* scratch: 2 * n u64.  cores 1..CZ_HEAVY_PLAN_CORES. */
void   cz_heavy_plan(const cz_heavy_t *h, const u32 *t_us, int cores, u64 *scratch, cz_heavy_plan_t *out);
