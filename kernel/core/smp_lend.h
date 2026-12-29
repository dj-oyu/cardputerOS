/* Hooks of smp.c for a worker core that is lent out (resident.c). */
#pragma once
#include <cz/types.h>

#define MSG_LEND  2u                /* to a worker */
#define MSG_LENT  4u                /* to core 0: the state changed */
#ifdef CZ_POOL_RESIDENT
void cz__smp_lent_busy(u64 *us);
void cz__smp_lent(int core, u32 msg);               /* worker: run the resident, if this core is to */
void cz__smp_lent_isr(u32 msg);                     /* core 0 */
/* cz_parallel_for: leaves the cores out that are lent.  From lend_lock() to lend_unlock() none is given away, so that a
 * core which was free is still when it is rung. */
cz_irqflags_t cz__smp_lend_lock(void);
void cz__smp_lend_unlock(cz_irqflags_t f);
void cz__smp_lend_adjust(u32 *on, int *want, int limit);
void cz__smp_lend_limit(int workers);               /* cz_smp_set_limit */
/* Since the boot or the last reset: how long starts waited for a core, and guests (groups without a queue) kept one
 * without a look at who waits.  In us. */
typedef struct { u32 starts, waited, longest, late, look, blind; } cz_res_waits_t;
void cz__smp_lend_waits(cz_res_waits_t *o, bool reset);
#else
static inline void cz__smp_lent_busy(u64 *us) {}
static inline void cz__smp_lent(int core, u32 msg) {}
static inline void cz__smp_lent_isr(u32 msg) {}
static inline cz_irqflags_t cz__smp_lend_lock(void) { return 0; }
static inline void cz__smp_lend_unlock(cz_irqflags_t f) {}
static inline void cz__smp_lend_adjust(u32 *on, int *want, int limit) {}
static inline void cz__smp_lend_limit(int workers) {}
#endif

void cz__smp_start(void);                           /* smp.c: wakes cores 1-3, once */

#ifdef CZ_SELFTEST
/* What the queue for cores did, for formal/side/Replay.lean, in the order of the lock.  Whatever happens, the jobs that
 * may start because of it are the next steps.  what:
 *   's' a start that did not fail: task, a = 0 a group without a queue, 1 with one, 2 urgent; b = grace in us
 *   'b' it begins: task, a = core;   'e' it ends: a = core;   'c' cancelled while it waited: task;   'l' a = workers allowed */
typedef struct { u64 t; u32 what, task, a, b; } cz_res_step_t;
extern cz_res_step_t cz__res_steps[4096];
extern u32 cz__res_nsteps;
#endif
