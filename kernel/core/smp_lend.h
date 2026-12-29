/* Hooks of smp.c for a worker core that is lent out (resident.c). */
#pragma once
#include <cz/types.h>

#define MSG_LEND  2u                /* to a worker */
#define MSG_LENT  4u                /* to core 0: the state changed */
#ifdef CZ_POOL_RESIDENT
void cz__smp_lent_busy(u64 *us);
bool cz__smp_lent(int core, u32 msg);               /* worker: run the resident, if this core is to.  True: it did */
void cz__smp_lent_isr(u32 msg);                     /* core 0 */
/* smp.c leaves out the cores that are lent; under the lock, but for _pending: a resident waits for this one */
bool cz__smp_lent_core(int core);
bool cz__smp_lent_pending(int core);
void cz__smp_lend_limit(int workers);               /* cz_smp_set_limit */
/* Since the boot or the last reset: how long starts waited for a core, and guests (groups without a queue) kept one
 * without a look at who waits.  In us. */
typedef struct { u32 starts, waited, longest, late, look, blind; } cz_res_waits_t;
void cz__smp_lend_waits(cz_res_waits_t *o, bool reset);
#else
static inline void cz__smp_lent_busy(u64 *us) {}
static inline bool cz__smp_lent(int core, u32 msg) { return false; }
static inline void cz__smp_lent_isr(u32 msg) {}
static inline bool cz__smp_lent_core(int core) { return false; }
static inline bool cz__smp_lent_pending(int core) { return false; }
static inline void cz__smp_lend_limit(int workers) {}
#endif

/* smp.c: who has which core, for both; on any core, for a few instructions. */
cz_irqflags_t cz__smp_lock(void);
void cz__smp_unlock(cz_irqflags_t f);
bool cz__smp_ganged(int core);                      /* it computes items; under the lock */
int  cz__smp_online(void);                          /* cores that answered, core 0 with them */
void cz__smp_start(void);                           /* smp.c: wakes cores 1-3, once */

#ifdef CZ_SELFTEST
/* What the queue for cores did, for formal/side/Replay.lean, in the order of the lock.  Whatever happens, the jobs that
 * may start because of it are the next steps.  what:
 *   's' a start that did not fail: task, a = 0 a group without a queue, 1 with one, 2 urgent; b = grace in us
 *   'b' it begins: task, a = core;   'e' it ends: a = core;   'c' cancelled while it waited: task;   'l' a = workers allowed;
 *   'w' one of a group without a queue is told to give its core back: task */
typedef struct { u64 t; u32 what, task, a, b; } cz_res_step_t;
extern cz_res_step_t cz__res_steps[4096];
extern u32 cz__res_nsteps;
#endif
