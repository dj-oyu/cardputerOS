/* Worker pool: compute units on cores 1-3 (owner: kernel).
 *
 * The kernel itself stays on core 0: threads, drivers, IRQs and every kernel
 * API. Cores 1-3 normally run units, short pure functions, for a thread that
 * waits in cz_pool_run().  They are started by the first call that asks for
 * more than one core, and sleep in WFI (no timer) while there is no work.
 * See resident.h for the optional long-lived job and its mailbox IRQ.
 *
 * A unit
 *   - may run on any core, at the same time as every unit it does not depend
 *     on, and sees everything written by the units it depends on and by the
 *     caller before cz_pool_run();
 *   - must not call the kernel: no heap, log, lock, sleep, yield, file or
 *     device.  Allocate before, print after.  Allowed: plain computation,
 *     mem / str functions, libm, cz_time_us(), cz_pool_core().  Breaking this
 *     on a worker core is caught where IRQs get masked and panics with the
 *     caller's address;
 *   - has CZ_POOL_STACK bytes of stack, and should take 0.2-5 ms: on core 0
 *     nothing else runs until it returns, and a unit is never interrupted for
 *     a job of higher priority.  Longer ones are counted and logged when the
 *     job ends, with the unit function's address.                           */
#pragma once
#include <cz/types.h>

#define CZ_POOL_CORES      4            /* core 0 (the caller) + 3 workers   */
#define CZ_POOL_STACK      (30 * 1024)
#define CZ_POOL_SUCCS_MAX  8
#define CZ_POOL_QUIET_POLL_MS 250
#define CZ_POOL_UNIT_US    5000         /* longest a unit should take        */

typedef struct {
    void (*unit)(void *ctx, int i);     /* run unit i, 0 <= i < n            */
    void  *ctx;
    int    n;
    int    cores;                       /* at most this many cores, core 0
                                           included; 0 = CZ_POOL_CORES       */
    /* Dependencies; both NULL = the units are independent.  Pure and quick:
     * called with the pool locked, on any core.  succs() stores the units
     * that wait for unit i (at most CZ_POOL_SUCCS_MAX), returns how many.   */
    int  (*ndeps)(void *ctx, int i);
    int  (*succs)(void *ctx, int i, int *out);
    /* Optional, called on core 0 by the waiting thread (any kernel call is
     * fine) after each unit it ran: true = start no more units.             */
    bool (*cancelled)(void *arg);
    void  *cancel_arg;
    /* Background work that nobody waits for at the screen: the caller sleeps
     * and runs no unit, so core 0 stays free (and the CPU clock is not raised
     * for it), and workers take a unit only when no other job has one for
     * them.  `cores` then counts workers: 1-3, 0 = all 3; ask for 1 if the
     * units mostly move memory, which slows the foreground down.
     * cancelled() is asked every CZ_POOL_QUIET_POLL_MS instead.  Without any
     * worker core it runs like a normal job.                                */
    bool   quiet;
} cz_pool_spec_t;

/* Run all units and return when the last one has finished.  The calling
 * thread runs units too and yields after each, so other threads on core 0
 * keep running.  Several threads may have jobs at the same time: the workers
 * serve the highest thread priority first and take turns between equals.
 * Thread context only.  If a core does not start, the others do the work.
 * 0, -CZ_ECANCELED, -CZ_ENOMEM, -CZ_EINVAL (bad spec, dependency cycle).   */
int  cz_pool_run(const cz_pool_spec_t *spec);

/* The core that runs the calling unit, 0..CZ_POOL_CORES-1.  A core finishes a
 * unit before it starts another, so memory per core is safe scratch space for
 * the length of a unit (within one job: concurrent jobs need their own).   */
int  cz_pool_core(void);

typedef struct {
    u32 online;                         /* bit per running core (bit 0 = 1)  */
    int jobs;                           /* compute and resident jobs in flight */
    u64 units[CZ_POOL_CORES];           /* since boot                        */
    u64 busy_us[CZ_POOL_CORES];         /* units plus running residents */
#ifdef CZ_POOL_RESIDENT
    u64 res_run_us[CZ_POOL_CORES], res_wait_us[CZ_POOL_CORES], res_pause_us[CZ_POOL_CORES];
    u64 res_queue_us; /* includes jobs not dispatched to a core yet */
#endif
    u64 wakes[CZ_POOL_CORES];           /* times a worker left WFI for work  */
    u64 slow;                           /* units over CZ_POOL_UNIT_US        */
    u64 max_us;                         /* longest unit                      */
} cz_pool_stats_t;
void cz_pool_stats(cz_pool_stats_t *out);
