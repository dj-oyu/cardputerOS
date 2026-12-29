/* Cores 1-3 as compute workers (kernel/core/smp.c, docs/modules/kernel.md).
 *
 * The kernel stays a one-core system: threads, interrupts, drivers and all
 * kernel calls live on core 0.  The other cores compute: items of
 * cz_parallel_for(), one function (cz_offload()), or something that travels
 * (cz/away.h).  They sleep in WFI before and after it, and are not even
 * started before the first use. */
#pragma once
#include <cz/types.h>

#define CZ_MAX_CORES 4

/* Item i of a computation, running on core (0..CZ_MAX_CORES - 1; index scratch
 * memory with it: no two items run on one core at the same time).
 *
 * It runs outside the kernel.  Allowed: reading and writing memory that no
 * other item writes, FP/NEON, memcpy and other pure library functions,
 * cz_dcache_*, cz_time_us(), cz_malloc() and cz_free().  NOT allowed: everything that blocks, yields,
 * logs, draws through cz_gfx or touches a driver (the usual mistakes
 * panic with "... on core N").  Items take turns with nothing on core 0, so
 * keep one below about 5 ms, and above about 50 us to be worth the hand-over. */
typedef void (*cz_par_fn)(void *arg, int i, int core);

/* Run fn(arg, i, core) for i = 0 .. n - 1, in any order, and return when all are
 * done.  Thread context only.  The calling thread works too, with a yield between
 * its items, then blocks (other threads run) until the workers are done.
 * It always succeeds: if the workers are busy, limited or missing, the caller
 * does the items itself.  Several threads may do it at once: they share the workers. */
void cz_parallel_for(int n, cz_par_fn fn, void *arg);

/* Run fn(arg) on another core, by the rules for items, while the calling thread
 * waits and others have core 0.  Without a free core the caller does it itself:
 * then, and only then, fn may yield (!cz_on_worker()) and the result is false.
 * Nothing can stop it on its way, so for about 50 us to 100 ms. */
bool cz_offload(void (*fn)(void *arg), void *arg);

bool cz_on_worker(void);            /* is this one of the cores 1-3? */
/* Panics on cores 1-3: for the entry of something only core 0 may call and
 * that would not notice by itself. */
void cz__core0_only(const char *what);

/* How many cores cz_parallel_for() may use now, core 0 included. */
int  cz_smp_cores(void);
/* Limit them (1..CZ_MAX_CORES).  The power manager owns this: setting power.cores,
 * policy, battery, temperature. */
void cz_smp_set_limit(int cores);

typedef struct {
    int online;                     /* cores that answered, core 0 included; 1 before the first use */
    int limit;
    u32 jobs;                       /* computations shared with the workers */
    u32 solo;                       /* done by the caller alone */
    u32 items[CZ_MAX_CORES];
    u32 wakes[CZ_MAX_CORES];        /* times a worker left WFI (0 while idle) */
    u64 busy_us[CZ_MAX_CORES];      /* time in items of shared computations */
} cz_smp_stats_t;
void cz_smp_stats(cz_smp_stats_t *out);
