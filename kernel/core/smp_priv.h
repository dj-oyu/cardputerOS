/* What the worker pool (pool.c) needs from the hardware (smp.c).  The host
 * test (tests/host/pool) implements the same functions with pthreads. */
#pragma once
#include <cz/types.h>

/* Start cores 1-3 if that has not been tried yet (blocks); returns the mask
 * of running cores. */
u32  cz_smp_start(void);
u32  cz_smp_online(void);          /* the same without starting; takes the lock */
/* The pool lock.  Masks IRQs, so it is safe against IRQ handlers. */
u64  cz_smp_lock(void);
void cz_smp_unlock(u64 flags);
/* Wake a worker from cz_smp_idle(), or (core 0) the threads in cz_smp_wait().
 * Not lost if the target is not waiting yet.  Any core, lock held or not. */
void cz_smp_notify(int core);
void cz_smp_idle(int core);                 /* worker: until notified */
#ifdef CZ_POOL_RESIDENT
void cz_smp_ipi_enable(bool enable);
u32 cz_smp_ipi_count(int core);
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
void cz_smp_timed_idle(int core, u64 deadline);
#endif
#endif
/* Core 0, thread context: block until cond(arg).  cond is evaluated with IRQs
 * masked and may take the pool lock.  ms: give up after that time, -1 = never. */
void cz_smp_wait(bool (*cond)(void *arg), void *arg, int ms);
void cz_smp_check_stack(int core);          /* worker: fault on overflow */

/* pool.c: what a worker core does, for ever. */
CZ_NORETURN void cz_pool_worker(int core);
