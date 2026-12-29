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
#if defined(CZ_RIG_SHARED) || defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB) || defined(CZ_SELFTEST)
#define FIRST_LEND 1
#else
#define FIRST_LEND LEND_CORE
#endif
typedef struct {
    cz_resident_t *cur;
    cz_proc_t *owner;
    bool pending;
    u64 started, busy;
} loan_t;
static loan_t loans[CZ_MAX_CORES];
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

#ifdef CZ_SELFTEST
/* What was given to whom, for formal/side/Replay.lean (selftest.c prints it). */
u32 cz__res_trace[2048], cz__res_ntrace;
static void note(u32 what)               /* under the lock */
{
    if (cz__res_ntrace < CZ_ARRAY_SIZE(cz__res_trace))
        cz__res_trace[cz__res_ntrace++] = what;
}
#else
static inline void note(u32 what) { (void)what; }
#endif

bool cz_res_on_worker(void) { return (cz_read_mpidr() & 3) != 0; }

/* ---- on the worker ------------------------------------------------------------ */
static void publish(cz_resident_t *r, cz_res_state_t state)
{
    loan_t *l=&loans[r->status.core];
    u64 now=cz_time_us();
    if (l->started) l->busy+=now-l->started;
    l->started=state==CZ_RES_RUNNING?now:0;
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
        while (!(mmio_read32(MBOX_CLR(r->status.core)) & MSG_LEND))
            __asm__ volatile("dsb sy\n wfi" ::: "memory");
        mmio_write32(MBOX_CLR(r->status.core), MSG_LEND);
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

#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB)
// The worker has IRQs masked. A pending timer or cancellation mailbox ends
// WFI. Don't notify the owner at every frame boundary.
bool cz_res_sleep_until(cz_resident_t *r,u64 deadline)
{
    int core=r->status.core;
    uintptr_t ctl=CZ_LOCAL_BASE+0x40+4u*(u32)core;
    u32 saved=mmio_read32(ctl);
    cz_irqflags_t f=lock();
    loan_t *l=&loans[core];
    u64 start=cz_time_us();
    l->busy+=start-l->started;
    l->started=0;
    unlock(f);
    mmio_write32(ctl,saved|(1u<<3));
    cz_timer_hw_set_deadline(deadline);
    while (!mmio_read32(MBOX_CLR(core)) && cz_time_us()<deadline)
        __asm__ volatile("dsb sy\n wfi" ::: "memory");
    cz_timer_hw_set_deadline(~0ULL);
    mmio_write32(ctl,saved);
    f=lock();
    mmio_write32(MBOX_CLR(core),MSG_LEND);
    CZ_DSB();
    l->started=cz_time_us();
    r->status.wait_us+=l->started-start;
    bool ok=!r->cancel;
    unlock(f);
    return ok;
}
#endif

void cz__smp_lent(int core, u32 msg)
{
    if (!(msg & MSG_LEND) || core < FIRST_LEND)
        return;
    cz_irqflags_t f = lock();
    loan_t *l=&loans[core];
    cz_resident_t *r = l->pending ? l->cur : NULL;        /* else a late doorbell */
    l->pending = false;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB)
    u64 start=cz_time_us();
#endif
    unlock(f);
    if (!r)
        return;
    int result = checkpoint(r, false, false, 0) ? r->run(r->arg) : -CZ_ECANCELED;
    if (CZ_UNLIKELY(*(volatile u64 *)(__stack_bottom + (core - 1) * SMP_STACK_STRIDE) != CANARY))
        cz_panic("stack overflow in resident %p", (void *)r->run);
    f = lock();
    r->status.result = result;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB)
    r->status.run_us=cz_time_us()-start-r->status.wait_us;
#endif
    l->cur = NULL;                             /* work rung from now on waits in the mailbox */
    l->owner = NULL;
    if (r->group)
        r->group->used--;
    note((u32)core);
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
    cz_irqflags_t f=lock();
    for(int i=FIRST_LEND;i<=LEND_CORE;i++) if(loans[i].cur) {
        *on &= ~(1u << i);
        limit--;
    }
    *want=CZ_MIN(*want,CZ_MAX(limit-1,0));
    unlock(f);
}

void cz__smp_lent_busy(u64 *us)
{
    cz_irqflags_t f=lock();
    u64 now=cz_time_us();
    for(int i=FIRST_LEND;i<=LEND_CORE;i++) {
        loan_t *l=&loans[i];
        us[i]+=l->busy+(l->started?now-l->started:0);
    }
    unlock(f);
}

u64 cz_res_busy_us(void)
{
    u64 us[CZ_MAX_CORES] = { 0 }, all = 0;
    cz__smp_lent_busy(us);
    for (int i = FIRST_LEND; i <= LEND_CORE; i++)
        all += us[i];
    return all;
}

int cz_group_room(const cz_group_t *g)
{
    cz_smp_stats_t st;
    cz_smp_stats(&st);
    int room = CZ_MIN(st.limit - 1, LEND_CORE - FIRST_LEND + 1);
    cz_irqflags_t f = lock();
    for (int i = FIRST_LEND; i <= LEND_CORE; i++)
        room -= loans[i].cur != NULL;
    room = CZ_MIN(room, g->quota - g->used);
    unlock(f);
    return CZ_MAX(room, 0);
}

static void nothing(void *arg, int i, int core) {}

int cz_res_start(cz_resident_t *r, int (*run)(void *), void *arg) { return cz_res_start_in(NULL, r, run, arg); }

int cz_res_start_in(cz_group_t *g, cz_resident_t *r, int (*run)(void *), void *arg)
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
    int core=0,available=st.limit-1;
    for(int i=FIRST_LEND;i<=LEND_CORE;i++) {
        if(loans[i].cur==r) {unlock(f);return -CZ_EBUSY;}
        if(loans[i].cur) available--;
        else core=i;
    }
    if(!core || available<=0 || (g && g->used>=g->quota)) {unlock(f);return -CZ_EBUSY;}
    *r=(cz_resident_t){.run=run,.arg=arg,.group=g,
        .status={.state=CZ_RES_STARTING,.sequence=1,.core=core}};
    loans[core].cur=r;
    loans[core].owner=cz_proc_self();
    loans[core].pending=true;
    if (g)
        g->used++;
    note(0x80000000u | (g ? 1u + ((u32)(uintptr_t)g >> 2) % 1000003u : 0) << 8 | (u32)core << 4 | (u32)(st.limit - 1));
    ring(core);
    unlock(f);
    return 0;
}

int cz_res_signal(cz_resident_t *r, cz_res_cmd_t cmd)
{
    cz_irqflags_t f = lock();
    int core=r?r->status.core:0;
    bool ok = core>=FIRST_LEND && core<=LEND_CORE && r==loans[core].cur && !r->cancel;
    if (ok) {
        if (cmd == CZ_RES_CANCEL)
            r->cancel = true;
        else
            r->waiting = false;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB)
        if(cmd==CZ_RES_WAKE)r->status.wake_requests++;
#endif
        ring(core);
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
    for(int i=FIRST_LEND;i<=LEND_CORE;i++) if(loans[i].cur && loans[i].owner==p) {
        loans[i].cur->cancel=true;
        ring(i);
    }
    unlock(f);
}

static bool drained(cz_proc_t *p)
{
    cz_irqflags_t f = lock();
    bool yes=true;
    for(int i=FIRST_LEND;i<=LEND_CORE;i++)
        if(loans[i].cur && loans[i].owner==p) yes=false;
    unlock(f);
    return yes;
}

void cz__res_drain_proc(cz_proc_t *p) { cz_wait_event(&wq, drained(p), -1); }
#endif
