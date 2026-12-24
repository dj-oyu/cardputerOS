/* A worker core lent to one long computation (cz/resident.h), on top of the
 * workers of smp.c, which calls the three cz__smp_len* hooks.
 *
 * The flags in the handle, under a lock, are the truth; the mailboxes are only
 * doorbells, so messages may coalesce or come late.  A worker that is rung for
 * a cz_parallel_for() and for this does the items first.  It keeps its IRQs
 * masked as always: a pending mailbox ends WFI, and a running computation looks
 * at `cancel` in cz_res_checkpoint(). */
#include <cz/resident.h>
#ifdef CZ_POOL_RESIDENT
#include <cz/kernel.h>
#include <cz/smp.h>
#include <cz/board.h>
#include <cz/mmio.h>
#include <cz/proc.h>
#include "../arch/arch.h"
#include "../arch/smp_layout.h"
#include "sched_priv.h"
#include "smp_lend.h"

#define LEND_CORE  (CZ_MAX_CORES - 1)       /* cz_parallel_for() rings the lowest cores first */
#define MBOX_SET(n) (CZ_LOCAL_BASE + 0x80u + 0x10u * (u32)(n))
#define MBOX_CLR(n) (CZ_LOCAL_BASE + 0xC0u + 0x10u * (u32)(n))
#define CANARY     0x5AFEC0DE5AFEC0DEull

extern u8 __stack_bottom[];
static u32 lock_word;
static cz_resident_t *cur;                  /* NULL: the core is not lent */
static cz_proc_t *owner;
static bool pending;                        /* the worker has not picked it up */
static cz_waitq_t wq = CZ_WAITQ_INIT(wq);

/* Held for a few instructions on either side. */
static cz_irqflags_t lock(void)
{
    cz_irqflags_t f = cz_irq_save();
    while (__atomic_exchange_n(&lock_word, 1, __ATOMIC_ACQUIRE))
        ;
    return f;
}

static void unlock(cz_irqflags_t f)
{
    __atomic_store_n(&lock_word, 0, __ATOMIC_RELEASE);
    cz_irq_restore(f);
}

static void ring(int core)
{
    CZ_DSB();
    mmio_write32(MBOX_SET(core), core ? MSG_LEND : MSG_LENT);
}

bool cz_res_on_worker(void) { return (cz_read_mpidr() & 3) != 0; }

/* ---- on the worker ------------------------------------------------------------ */
static void publish(cz_resident_t *r, cz_res_state_t state)
{
    r->status.state = state;
    r->status.sequence++;
    ring(0);
}

static bool checkpoint(cz_resident_t *r, bool report, bool park, u64 deadline)
{
    cz_irqflags_t f = lock();
    r->status.reports += report;
    if (park) {
        r->waiting = true;
        r->status.deadline_us = deadline;
    }
    while (!r->cancel) {
        cz_res_state_t next = r->waiting ? CZ_RES_WAITING : CZ_RES_RUNNING;
        if (report || r->status.state != next)
            publish(r, next);
        report = false;
        if (next == CZ_RES_RUNNING)
            break;
        unlock(f);
        while (!(mmio_read32(MBOX_CLR(LEND_CORE)) & MSG_LEND))
            __asm__ volatile("dsb sy\n wfi" ::: "memory");
        mmio_write32(MBOX_CLR(LEND_CORE), MSG_LEND);
        CZ_DSB();                           /* cleared before the flags are read */
        f = lock();
    }
    bool ok = !r->cancel;
    unlock(f);
    return ok;
}

bool cz_res_checkpoint(cz_resident_t *r, bool report)
{
    if (!report)
        return !__atomic_load_n(&r->cancel, __ATOMIC_RELAXED);
    return checkpoint(r, true, false, 0);
}

bool cz_res_park(cz_resident_t *r, u64 deadline_us) { return checkpoint(r, false, true, deadline_us); }

void cz__smp_lent(int core, u32 msg)
{
    if (!(msg & MSG_LEND) || core != LEND_CORE)
        return;
    cz_irqflags_t f = lock();
    cz_resident_t *r = pending ? cur : NULL;        /* else a late doorbell */
    pending = false;
    unlock(f);
    if (!r)
        return;
    int result = checkpoint(r, false, false, 0) ? r->run(r->arg) : -CZ_ECANCELED;
    if (CZ_UNLIKELY(*(volatile u64 *)(__stack_bottom + (core - 1) * SMP_STACK_STRIDE) != CANARY))
        cz_panic("stack overflow in resident %p", (void *)r->run);
    f = lock();
    r->status.result = result;
    cur = NULL;                             /* work rung from now on waits in the mailbox */
    owner = NULL;
    publish(r, CZ_RES_EXITED);              /* r may be gone after the unlock */
    unlock(f);
}

/* ---- on core 0 ------------------------------------------------------------------ */
void cz__smp_lent_isr(u32 msg)
{
    if (msg & MSG_LENT)
        cz_waitq_wake_all(&wq);
}

void cz__smp_lend_adjust(u32 *on, int *want, int limit)
{
    if (!__atomic_load_n(&cur, __ATOMIC_ACQUIRE))
        return;
    *on &= ~(1u << LEND_CORE);
    *want = CZ_MIN(*want, CZ_MAX(limit - 2, 0));    /* it counts against the limit */
}

static void nothing(void *arg, int i, int core) {}

int cz_res_start(cz_resident_t *r, int (*run)(void *), void *arg)
{
    if (!r || !run)
        return -CZ_EINVAL;
    cz__core0_only("cz_res_start()");
    cz_smp_stats_t st;
    for (int i = 0;; i++) {                 /* another thread may be starting the cores */
        cz_smp_stats(&st);
        if (st.limit < 2)
            return -CZ_EBUSY;
        if (st.online == CZ_MAX_CORES)
            break;
        if (i == 5)
            return -CZ_ENODEV;
        cz_parallel_for(2, nothing, NULL);
        if (i)
            cz_sleep_ms(5);
    }
    if (cz_proc_stopping())
        return -CZ_ECANCELED;
    cz_irqflags_t f = lock();
    bool free = !cur;
    if (free) {
        *r = (cz_resident_t){ .run = run, .arg = arg,
                              .status = { .state = CZ_RES_STARTING, .sequence = 1, .core = LEND_CORE } };
        __atomic_store_n(&cur, r, __ATOMIC_RELEASE);
        owner = cz_proc_self();
        pending = true;
        ring(LEND_CORE);
    }
    unlock(f);
    return free ? 0 : -CZ_EBUSY;
}

int cz_res_signal(cz_resident_t *r, cz_res_cmd_t cmd)
{
    cz_irqflags_t f = lock();
    bool ok = r && r == cur && !r->cancel;
    if (ok) {
        if (cmd == CZ_RES_CANCEL)
            r->cancel = true;
        else
            r->waiting = false;
        ring(LEND_CORE);
    }
    unlock(f);
    return ok ? 0 : -CZ_EINVAL;
}

static bool changed(cz_resident_t *r, u32 sequence)
{
    cz_irqflags_t f = lock();
    bool yes = r->status.sequence != sequence || r->status.state == CZ_RES_EXITED;
    unlock(f);
    return yes;
}

void cz_res_wait(cz_resident_t *r, cz_res_status_t *status, int ms)
{
    cz_wait_event(&wq, changed(r, status->sequence), ms);
    cz_irqflags_t f = lock();
    *status = r->status;
    unlock(f);
}

/* proc.c: a stop signal for p, and before the memory of p is freed */
void cz__res_cancel_proc(cz_proc_t *p)
{
    cz_irqflags_t f = lock();
    if (cur && owner == p) {
        cur->cancel = true;
        ring(LEND_CORE);
    }
    unlock(f);
}

static bool drained(cz_proc_t *p)
{
    cz_irqflags_t f = lock();
    bool yes = !cur || owner != p;
    unlock(f);
    return yes;
}

void cz__res_drain_proc(cz_proc_t *p) { cz_wait_event(&wq, drained(p), -1); }
#endif
