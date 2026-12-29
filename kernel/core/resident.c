/* A worker core lent to one long computation (cz/resident.h), on top of the
 * workers of smp.c, which calls the three cz__smp_len* hooks.
 *
 * The flags in the handle, under a lock, are the truth; the mailboxes are only
 * doorbells, so messages may coalesce or come late.  A worker that is rung for
 * a cz_parallel_for() and for this does the items first.  It keeps its IRQs
 * masked as always: a pending mailbox ends WFI, and a running computation looks
 * at `cancel` in cz_res_checkpoint().
 *
 * Starts of groups with a queue wait for a core.  fill() gives cores to them, and whoever changes something calls it before
 * it lets go of the lock, so a core comes back and goes on in one step, on the worker that had it; core 0 may be
 * busy.  formal/side/Wait.lean has the rules and what follows from them; change it first. */
#include <cz/resident.h>
#ifdef CZ_POOL_RESIDENT
#include <cz/kernel.h>
#include <cz/smp.h>
#include <cz/board.h>
#include <cz/mmio.h>
#include <cz/proc.h>
#include <string.h>
#include "../arch/arch.h"
#include "../arch/smp_layout.h"
#include "sched_priv.h"
#include "smp_lend.h"

#define LEND_CORE  (CZ_MAX_CORES - 1)       /* cz_parallel_for() rings the lowest cores first */
#define MBOX_SET(n) (CZ_LOCAL_BASE + 0x80u + 0x10u * (u32)(n))
#define MBOX_CLR(n) (CZ_LOCAL_BASE + 0xC0u + 0x10u * (u32)(n))
#define CANARY     0x5AFEC0DE5AFEC0DEull

extern u8 __stack_bottom[];
#define FIRST_LEND 1
typedef struct {
    cz_resident_t *cur;
    cz_proc_t *owner;
    bool pending;
    u64 started, busy;
} loan_t;
static loan_t loans[CZ_MAX_CORES];
#define WORKERS (LEND_CORE - FIRST_LEND + 1)
static int allowed = CZ_MAX_CORES - 1;      /* workers, by the power manager: 0..WORKERS */
static cz_resident_t *queue;                /* the earliest deadline first */
static u64 want_due = ~0ull;                /* the earliest one that a core would help; read without the lock */
static cz_timer_t due_timer;                /* for urgent ones */
static cz_res_waits_t waits;                /* `cores` shows them */
static cz_waitq_t wq = CZ_WAITQ_INIT(wq);

#define lock   cz__smp_lock              /* one for who has which core: smp.c's too */
#define unlock cz__smp_unlock

static void ring(int core)
{
    CZ_DSB();
    mmio_write32(MBOX_SET(core), core ? MSG_LEND : MSG_LENT);
}

#ifdef CZ_SELFTEST
/* What was given to whom, for formal/side/Replay.lean (selftest.c prints it). */
u32 cz__res_trace[2048], cz__res_ntrace;
cz_res_step_t cz__res_steps[4096];
u32 cz__res_nsteps;
static void note(u32 what)               /* under the lock */
{
    if (cz__res_ntrace < CZ_ARRAY_SIZE(cz__res_trace))
        cz__res_trace[cz__res_ntrace++] = what;
}
static u32 tasks;
static void step(u64 now, u32 what, u32 task, u32 a, u32 b)
{
    if (cz__res_nsteps < CZ_ARRAY_SIZE(cz__res_steps))
        cz__res_steps[cz__res_nsteps++] = (cz_res_step_t){ now, what, task, a, b };
}
#define TASK(r) ((r)->task)
#else
static inline void note(u32 what) { (void)what; }
#define step(now, what, task, a, b) ((void)(now))
#endif

/* ---- who gets a core; under the lock, on any core -------------------------------- */
static int lent(void)
{
    int n = 0;
    for (int i = FIRST_LEND; i <= LEND_CORE; i++)
        n += loans[i].cur != NULL;
    return n;
}

bool cz__smp_lent_core(int core) { return core >= FIRST_LEND && loans[core].cur; }
bool cz__smp_lent_pending(int core) { return core >= FIRST_LEND && __atomic_load_n(&loans[core].pending, __ATOMIC_RELAXED); }

/* A guest had its core until now without a look. */
static void held(cz_resident_t *r, u32 *longest, u64 now)
{
    if (now < r->looked)                    /* an interrupt has looked since (cz_fiber_watch) */
        return;
    const u32 us = (u32)(now - r->looked);
    if (us > __atomic_load_n(longest, __ATOMIC_RELAXED))
        __atomic_store_n(longest, us, __ATOMIC_RELAXED);    /* two at once may lose one: only for people to read */
    r->looked = now;
}

static void place(cz_resident_t *r, u64 now)
{
    int core = 0;                           /* cz_parallel_for() takes the lowest; one that computes for it comes after its item */
    for (int i = FIRST_LEND; i <= LEND_CORE; i++)
        if (!loans[i].cur && (!core || !cz__smp_ganged(i) || cz__smp_ganged(core)))
            core = i;
    r->status.core = core;
    r->status.state = CZ_RES_STARTING;
    r->status.sequence++;
    loans[core].cur = r;
    loans[core].owner = r->owner;
    loans[core].pending = true;
    if (r->group)
        r->group->used++;
    r->looked = now;
    if (r->group && r->group->queue) {
        const u64 asked = r->due - r->group->grace_ms * 1000ull;
        waits.starts++;
        waits.waited += now > asked;
        waits.longest = CZ_MAX(waits.longest, (u32)(now - asked));
        if (now > r->due)
            waits.late = CZ_MAX(waits.late, (u32)(now - r->due));
    }
    note(0x80000000u | (r->group ? 1u + ((u32)(uintptr_t)r->group >> 2) % 1000003u : 0) << 8 | (u32)core << 4 | (u32)allowed);
    step(now, 'b', TASK(r), core, 0);
    ring(core);
}

/* Is there room in its group, if all of the group who are before it get a core? */
static bool room_for(const cz_resident_t *r)
{
    int n = r->group->used;
    for (const cz_resident_t *q = queue; q != r; q = q->next)
        n += q->group == r->group;
    return n < r->group->quota;
}

/* Cores to those who wait, as long as somebody may have one.  Then what cz_res_wanted() looks at. */
static void fill(u64 now)
{
    for (cz_resident_t **p = &queue; *p;) {
        cz_resident_t *r = *p;
        const int n = lent();
        if (n == WORKERS)
            break;
        const bool over = r->group->urgent && r->due <= now;
        if (r->group->used >= r->group->quota || n >= (over ? WORKERS : allowed)) {
            p = &r->next;                   /* who comes before it still may not: only less became free */
            continue;
        }
        *p = r->next;
        place(r, now);
    }
    u64 due = ~0ull;
    for (const cz_resident_t *r = queue; r && due == ~0ull; r = r->next)
        if (room_for(r))
            due = r->due;
    if (lent() > allowed)                   /* the power manager wants one back: whoever can go does */
        due = 0;
    __atomic_store_n(&want_due, due, __ATOMIC_RELAXED);
}

/* Now, for whoever is about to change something: first those get their core whose deadline has passed since, for the timer
 * rings up to a millisecond late.  Under the lock; one that waited may have begun after this. */
static u64 clock(void)
{
    const u64 now = cz_time_us();
    if (queue)
        fill(now);
    return now;
}

/* One that waits ends without a run.  False: it does not wait. */
static bool unqueue(cz_resident_t *r, u64 now)
{
    for (cz_resident_t **p = &queue; *p; p = &(*p)->next)
        if (*p == r) {
            *p = r->next;
            r->cancel = true;
            r->status.state = CZ_RES_EXITED;
            r->status.result = -CZ_ECANCELED;
            r->status.sequence++;
            step(now, 'c', TASK(r), 0, 0);
            fill(now);
            return true;
        }
    return false;
}

bool cz_res_wanted(cz_resident_t *r)
{
    const u64 t = cz_time_us();
    if (r) {
        held(r, &waits.look, t);
        r->looks = true;
    }
    if (t < __atomic_load_n(&want_due, __ATOMIC_RELAXED))
        return false;
    cz_irqflags_t f = lock();
    const u64 now = clock();
    int need = 0;
    for (const cz_resident_t *q = queue; q && q->due <= now; q = q->next)
        need += room_for(q);
    if (r && !(r->group && r->group->queue))
        need = CZ_MAX(need, lent() - allowed);
    for (int i = FIRST_LEND; i <= LEND_CORE; i++)
        need -= loans[i].cur && loans[i].cur->leaving;
    const bool yes = need > 0 || (r && r->leaving);
    if (r && yes) {
        if (!r->leaving && !(r->group && r->group->queue))
            step(now, 'w', TASK(r), 0, 0);
        r->leaving = true;
    }
    unlock(f);
    return yes;
}

bool cz_res_on_worker(void) { return cz_on_worker(); }

/* ---- on the worker ------------------------------------------------------------ */
static void publish(cz_resident_t *r, cz_res_state_t state)
{
    const bool began = r->status.state == CZ_RES_STARTING && state == CZ_RES_RUNNING;
    loan_t *l=&loans[r->status.core];
    u64 now=cz_time_us();
    if (l->started) l->busy+=now-l->started;
    l->started=state==CZ_RES_RUNNING?now:0;
    r->status.state = state;
    r->status.sequence++;
    if (!began)                             /* that it began interests nobody enough to wake core 0 */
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

bool cz__smp_lent(int core, u32 msg)
{
    if (!(msg & MSG_LEND) || core < FIRST_LEND)
        return false;
    cz_irqflags_t f = lock();
    loan_t *l=&loans[core];
    cz_resident_t *r = l->pending ? l->cur : NULL;        /* else a late doorbell */
    l->pending = false;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB)
    u64 start=cz_time_us();
#endif
    unlock(f);
    if (!r)
        return false;
    int result = checkpoint(r, false, false, 0) ? r->run(r->arg) : -CZ_ECANCELED;
    if (CZ_UNLIKELY(*(volatile u64 *)(__stack_bottom + (core - 1) * SMP_STACK_STRIDE) != CANARY))
        cz_panic("stack overflow in resident %p", (void *)r->run);
    f = lock();
    r->status.result = result;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB)
    r->status.run_us=cz_time_us()-start-r->status.wait_us;
#endif
    const u64 now = clock();
    l->cur = NULL;                             /* work rung from now on waits in the mailbox */
    l->owner = NULL;
    if (r->group) {
        r->group->used--;
        if (!r->group->queue)
            held(r, r->looks ? &waits.look : &waits.blind, cz_time_us());
    }
    note((u32)core);
    publish(r, CZ_RES_EXITED);              /* r may be gone after the unlock */
    step(now, 'e', 0, core, 0);
    fill(now);
    unlock(f);
    return true;
}

/* ---- on core 0 ------------------------------------------------------------------ */
void cz__smp_lent_isr(u32 msg)
{
    if (msg & MSG_LENT)
        cz_waitq_wake_all(&wq);
}

void cz__smp_lend_limit(int workers)
{
    cz_irqflags_t f = lock();
    const u64 now = clock();
    allowed = workers;
    step(now, 'l', 0, workers, 0);
    fill(now);
    unlock(f);
    cz_group_wake();
}

void cz__smp_lend_waits(cz_res_waits_t *o, bool reset)
{
    cz_irqflags_t f = lock();
    *o = waits;
    if (reset)
        memset(&waits, 0, sizeof waits);
    unlock(f);
}

/* An urgent one waits for its deadline: from then on the power manager's limit does not hold for it. */
static void due_arm(void);
static void due_cb(cz_timer_t *t, void *arg)
{
    cz_irqflags_t f = lock();
    fill(cz_time_us());
    unlock(f);
    due_arm();
}

static void due_arm(void)
{
    cz_irqflags_t f = lock();
    const u64 now = cz_time_us();
    u64 due = 0;
    for (const cz_resident_t *r = queue; r && !due; r = r->next)
        if (r->group->urgent && r->due > now)
            due = r->due;
    unlock(f);
    if (due)
        cz_timer_start(&due_timer, (u32)((due - now + 999) / 1000), 0, due_cb, NULL);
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
    cz_irqflags_t f = lock();
    const int room = CZ_MIN(allowed - lent(), g->quota - g->used);
    unlock(f);
    return CZ_MAX(room, 0);
}

void cz_group_wait(const cz_group_t *g, bool (*stop)(void *), void *arg) { cz_wait_event(&wq, stop(arg) || cz_group_room(g) > 0, -1); }
void cz_group_wake(void) { cz_waitq_wake_all(&wq); }

int cz_res_start(cz_resident_t *r, int (*run)(void *), void *arg) { return cz_res_start_in(NULL, r, run, arg); }

int cz_res_start_in(cz_group_t *g, cz_resident_t *r, int (*run)(void *), void *arg)
{
    if (!r || !run)
        return -CZ_EINVAL;
    cz__core0_only("cz_res_start()");
    const bool waits = g && g->queue;
    for (int i = 0; ; i++) {                /* another thread may be starting the cores */
        if (!allowed && !waits)
            return -CZ_EBUSY;
        if (cz__smp_online() == CZ_MAX_CORES)
            break;
        if (i == 5)
            return -CZ_ENODEV;
        cz__smp_start();
        if (i)
            cz_sleep_ms(5);
    }
    if (cz_proc_stopping())
        return -CZ_ECANCELED;
    cz_irqflags_t f = lock();
    const u64 now = clock();
    bool known = false;                     /* it runs or waits already */
    for (int i = FIRST_LEND; i <= LEND_CORE; i++)
        known |= loans[i].cur == r;
    for (const cz_resident_t *q = queue; q; q = q->next)
        known |= q == r;
    if (known || (!waits && (lent() >= allowed || (g && g->used >= g->quota)))) {
        unlock(f);
        return -CZ_EBUSY;
    }
    *r = (cz_resident_t){ .run = run, .arg = arg, .group = g, .owner = cz_proc_self(),
                          .status = { .state = CZ_RES_STARTING } };
#ifdef CZ_SELFTEST
    r->task = tasks++;
#endif
    if (waits) {
        r->status.state = CZ_RES_QUEUED;
        r->status.sequence = 1;
        r->due = now + g->grace_ms * 1000ull;
        cz_resident_t **p = &queue;
        while (*p && (*p)->due <= r->due)
            p = &(*p)->next;
        r->next = *p;
        *p = r;
        step(now, 's', TASK(r), g->urgent ? 2 : 1, g->grace_ms * 1000);
        fill(now);
    } else {
        step(now, 's', TASK(r), 0, 0);
        place(r, now);
    }
    const bool timer = r->status.state == CZ_RES_QUEUED && g->urgent;
    unlock(f);
    if (timer)
        due_arm();
    return 0;
}

int cz_res_signal(cz_resident_t *r, cz_res_cmd_t cmd)
{
    cz_irqflags_t f = lock();
    const u64 now = clock();
    if (r && r->status.state == CZ_RES_QUEUED) {
        if (cmd == CZ_RES_CANCEL && unqueue(r, now))
            cz_waitq_wake_all(&wq);
        unlock(f);
        return 0;                           /* WAKE: it does not sleep yet */
    }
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

static bool ended(cz_resident_t *r)
{
    cz_irqflags_t f = lock();               /* the worker is done with r when it gives this back */
    const bool yes = r->status.state == CZ_RES_EXITED;
    unlock(f);
    return yes;
}

int cz_res_join(cz_resident_t *r, cz_res_status_t *last)
{
    cz_wait_event(&wq, ended(r), -1);
    if (last)
        *last = r->status;
    return r->status.result;
}

/* proc.c: a stop signal for p, and before the memory of p is freed */
void cz__res_cancel_proc(cz_proc_t *p)
{
    cz_irqflags_t f = lock();
    const u64 now = clock();
    for (cz_resident_t *r = queue; r;)      /* first: this may give a core to another of its own */
        r = r->owner == p && unqueue(r, now) ? queue : r->next;
    for(int i=FIRST_LEND;i<=LEND_CORE;i++) if(loans[i].cur && loans[i].owner==p) {
        loans[i].cur->cancel=true;
        ring(i);
    }
    cz_waitq_wake_all(&wq);
    unlock(f);
}

static bool drained(cz_proc_t *p)
{
    cz_irqflags_t f = lock();
    bool yes=true;
    for(int i=FIRST_LEND;i<=LEND_CORE;i++)
        if(loans[i].cur && loans[i].owner==p) yes=false;
    for (const cz_resident_t *r = queue; r; r = r->next)
        yes &= r->owner != p;
    unlock(f);
    return yes;
}

void cz__res_drain_proc(cz_proc_t *p) { cz_wait_event(&wq, drained(p), -1); }
#endif
