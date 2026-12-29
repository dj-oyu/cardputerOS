/* Scheduler <-> process layer (kernel/core/proc.c).  Not a public API. */
#pragma once
#include <cz/kernel.h>

/* What the scheduler does from the boot on, until the buffer is full: -D CZ_SCHED_TRACE=STEPS (16 bytes each) */
#if defined(CZ_SELFTEST) && !defined(CZ_SCHED_TRACE)
#define CZ_SCHED_TRACE 16384
#endif
#ifdef CZ_SCHED_TRACE
typedef struct { u64 n; u32 who; char what; } cz_sched_step_t;
extern cz_sched_step_t cz__sched_steps[CZ_SCHED_TRACE];
extern u32 cz__sched_nsteps;
bool cz__sched_text(u32 *i, char *line, size_t size);      /* some steps from *i on; false: no more.  Ends the recording. */
#endif

struct cz_proc;
#ifdef CZ_POOL_RESIDENT
void cz__res_cancel_proc(struct cz_proc *p);
void cz__res_drain_proc(struct cz_proc *p);
#endif
/* sched.c */
/* Diagnostic sum of allocated payload sizes for the bounded retired TCB list. */
size_t cz__sched_retired_bytes(void);
struct cz_proc *cz__thread_proc(cz_thread_t *t);
void cz__thread_set_proc(cz_thread_t *t, struct cz_proc *p);
void cz__sched_proc_usage(struct cz_proc *p, u64 *cpu_us, u32 *timer_wakes, int *threads);
/* proc.c, called with IRQs masked: count only, never block */
void cz__proc_thread_added(struct cz_proc *p);
void cz__proc_thread_exited(struct cz_proc *p, u64 cpu_us, u32 timer_wakes);
void cz__proc_thread_moved_out(struct cz_proc *p, u64 cpu_us, u32 timer_wakes);
int  cz__proc_pid(struct cz_proc *p);
/* port.c: p got a signal, its threads that wait on a port must look at it */
void cz__port_signal(struct cz_proc *p);
