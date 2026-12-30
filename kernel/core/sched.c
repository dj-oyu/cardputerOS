/* Cooperative scheduler, wait queues, mutexes, semaphores, sleep.
 *
 * Core 0 only (cores 1-3 just compute: smp.c), no preemption.  The scheduler state is protected by
 * masking IRQs, because IRQ handlers may wake threads.  When nothing is
 * runnable the scheduler idles in place with WFI (tickless: the generic timer
 * is programmed for the earliest sleeper, or switched off if there is none).
 *
 * Who runs next, who is woken and when: runq.h, without anything of the machine, so that a host test can compare it
 * with its specification.  The rest is here: the calls, switching, idling, stacks, statistics.
 *
 * Invariants (all with IRQs masked):
 *   - T_READY threads (except `current`) are on ready_q[prio] via `node`.
 *   - T_BLOCKED threads are on exactly one wait queue via `node`, and on the
 *     sleepers list too if the wait has a deadline.
 *   - T_SLEEPING threads are only on the sleepers list.
 *   - T_DEAD threads are on `zombies` via `node` until another thread reaps
 *     them (stack freed, TCB parked in the graveyard).
 *   - Every stack has STACK_CANARY_WORDS canary words at its lowest address,
 *     checked whenever the thread is switched out.
 */
#ifndef CZ_WAKE_TRACE_FROM
#define CZ_WAKE_TRACE_FROM 15000000ull   /* -D CZ_WAKE_TRACE: log wakeups in a 10 s window */
#endif
#include <cz/kernel.h>
#include <cz/mem.h>
#include <string.h>
#include "../arch/arch.h"
#include "sched_priv.h"

#ifdef CZ_SCHED_TRACE
/* What the scheduler did, for formal/side/Replay.lean; the letters are explained in schedtrace.c. */
cz_sched_step_t cz__sched_steps[CZ_SCHED_TRACE];
u32 cz__sched_nsteps;
static u64 looked_at;
static void note(char what, const void *who, u64 n)
{
    cz_sched_step_t *s = cz__sched_steps;
    u32 i = cz__sched_nsteps;
    if (i >= CZ_ARRAY_SIZE(cz__sched_steps))
        return;
    if (what == 'y' && i > 1 && s[i - 1].what == 'l' && s[i - 2].what == 'y') {   /* a thread that spins: once is enough */
        cz__sched_nsteps--;
        return;
    }
    if (what == 'y' && i && s[i - 1].what == 'y')
        return;
    s[cz__sched_nsteps++] = (cz_sched_step_t){ .n = n, .who = (u32)(uintptr_t)who, .what = what };
}
#define NOTE(what, who, n) note(what, who, n)
#define LOOKED_AT(now)     (looked_at = (now))
#define NOTE_TIME()        (looked_at = cz_time_us())
#endif
#include "runq.h"

#define THREAD_MAGIC  0x54485244u   /* "THRD" */
#define GRAVE_MAGIC   0x44454144u   /* "DEAD" */
#define STACK_FILL    0xCDu
#define STACK_CANARY  0x5AFEC0DE5AFEC0DEull
#define STACK_CANARY_WORDS 8        /* 64 bytes */
#define STACK_MIN     2048u
#define GRAVEYARD_MAX 32

/* the guard's check (guard.c): how long a thread may run without yielding
 * before it is looked at, and the time slice of one that was stopped */
#define GUARD_MS      100
#define GUARD_HOG_MS  10

static bool guard_armed;
static bool thread_alive(cz_thread_t *t);
static cz_list_t all_threads;
static cz_list_t zombies;
static cz_list_t graveyard;
static int graveyard_n;
/* TCBs live here, not in the heap: one that is kept in the graveyard would
 * stay wherever there was room when its thread was made, in the middle of
 * what was a large program's memory a moment later.  More threads than this
 * get theirs from the heap. */
#define TCBS 96
static cz_thread_t tcbs[TCBS];
static bool tcb_taken[TCBS];
static cz_thread_t boot_thread;
static u64 idle_us;
static cz_idle_hook_t idle_hook;
static int irq_depth;
static u64 ctx_switches;
#ifdef CZ_OXIDE_METRICS
static u64 max_ready_us[NPRIO];
#endif
static u64 timer_irqs;
static u32 nthreads;
/* CPU load window */
static u64 win_start_us, win_idle_start;
static u32 last_load_permille;
static u64 *exc_stack_canary;

/* ------------------------------------------------------------------------ */
cz_irqflags_t cz__irq_save_worker(void)
{
    u64 f;
    /* leave FIQs on: the guard (or the stall check) must see masked sections
     * that hang too.  Its handler only reads there. */
    __asm__ volatile("mrs %0, daif\n msr daifset, #2" : "=r"(f) :: "memory");
    return f;
}

/* It locks nothing out but core 0: a kernel for tests looks whether anybody else relies on it. */
cz_irqflags_t cz_irq_save(void)
{
#if defined(CZ_SELFTEST) || defined(CZ_CORECHECK)
    if (cz_read_mpidr() & 3) {
        static u32 once;
        if (!__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL))
            cz_panic("cz_irq_save() on a worker core, from %p", __builtin_return_address(0));
    }
#endif
    return cz__irq_save_worker();
}

void cz_irq_restore(cz_irqflags_t f)
{
    __asm__ volatile("msr daif, %0" :: "r"(f) : "memory");
}

bool cz_in_irq(void) { return irq_depth > 0; }
void cz__irq_enter(void) { irq_depth++; }
void cz__irq_exit(void) { irq_depth--; }

cz_thread_t *cz_thread_self(void) { return current; }
void *cz_thread_context(void) { return current->runtime_context; }
void *cz_thread_swap_context(void *next)
{
    void *previous = current->runtime_context;
    current->runtime_context = next;
    return previous;
}
const char *cz_thread_name(cz_thread_t *t) { return t ? t->name : "?"; }

void *cz_thread_local(int slot)
{
    if (slot < 0 || slot >= CZ_TLS_SLOTS || !current)
        return NULL;
    return current->local[slot];
}

void cz_thread_set_local(cz_thread_t *t, int slot, void *v)
{
    if (!t)
        t = current;
    if (t && slot >= 0 && slot < CZ_TLS_SLOTS)
        t->local[slot] = v;
}
int cz_thread_local_replace(int slot, void *old, void *v)
{
    if (slot < 0 || slot >= CZ_TLS_SLOTS)
        return 0;
    int n = 0;
    cz_irqflags_t f = cz_irq_save();
    cz_list_t *pos;
    cz_list_for_each(pos, &all_threads) {
        cz_thread_t *t = CZ_CONTAINER_OF(pos, cz_thread_t, all_node);
        if (t->local[slot] == old) {
            t->local[slot] = v;
            n++;
        }
    }
    cz_irq_restore(f);
    return n;
}

void cz_set_idle_hook(cz_idle_hook_t hook) { idle_hook = hook; }
u64 cz_idle_time_us(void) { return idle_us; }
u64 cz_ctx_switches(void) { return ctx_switches; }

/* ---- stack canaries ------------------------------------------------------- */
static void canary_write(u8 *bottom)
{
    u64 *c = (u64 *)bottom;
    for (int i = 0; i < STACK_CANARY_WORDS; i++)
        c[i] = STACK_CANARY;
}

static bool canary_ok(const u8 *bottom)
{
    const u64 *c = (const u64 *)bottom;
    u64 bad = 0;
    for (int i = 0; i < STACK_CANARY_WORDS; i++)
        bad |= c[i] ^ STACK_CANARY;
    return bad == 0;
}

static void check_thread_stack(cz_thread_t *t)
{
    if (CZ_UNLIKELY(t->magic != THREAD_MAGIC))
        cz_panic("thread control block %p corrupted (magic %08x)", t, t->magic);
    if (t->stack && CZ_UNLIKELY(!canary_ok(t->stack)))
        cz_panic("stack overflow in thread '%s' (stack %zu bytes at %p)", t->name, t->stack_size, t->stack);
    if (exc_stack_canary && CZ_UNLIKELY(!canary_ok((const u8 *)exc_stack_canary)))
        cz_panic("exception stack overflow (IRQ handler using too much stack?)");
}

void cz_stack_check(void)
{
    cz_irqflags_t f = cz_irq_save();
    cz_list_t *pos;
    cz_list_for_each(pos, &all_threads)
        check_thread_stack(CZ_CONTAINER_OF(pos, cz_thread_t, all_node));
    cz_irq_restore(f);
}

void cz_thread_set_prio(cz_thread_t *t, int prio)
{
    if (!t)
        return;
    cz_irqflags_t f = cz_irq_save();
    set_base(t, CZ_CLAMP(prio, 0, NPRIO - 1));
    cz_irq_restore(f);
}

int cz_thread_get_prio(cz_thread_t *t) { return t ? t->prio : -1; }

/* Called from the scheduler (IRQs masked). */
void cz_sched_timer_expired(void) { expire_sleepers(); }

/* CNTV interrupt */
void cz_sched_timer_irq(void)
{
    timer_irqs++;
    timer_fired();
}

static cz_thread_t *tcb_new(void)
{
    static int last;                     /* round and round: the one freed last is taken last */
    cz_irqflags_t f = cz_irq_save();
    cz_thread_t *t = NULL;
    for (int i = 0; i < TCBS && !t; i++) {
        last = (last + 1) % TCBS;
        if (!tcb_taken[last]) {
            tcb_taken[last] = true;
            t = &tcbs[last];
        }
    }
    cz_irq_restore(f);
    if (!t)
        return cz_calloc(1, sizeof(*t));
    memset(t, 0, sizeof(*t));
    return t;
}

static bool tcb_static(const cz_thread_t *t) { return t >= tcbs && t < tcbs + TCBS; }

static void tcb_free(cz_thread_t *t)
{
    if (tcb_static(t))
        tcb_taken[t - tcbs] = false;
    else
        cz_free(t);
}

/* A fixed number of retained TCBs can occupy different amounts of heap.
 * TLSF absorbs a 32-byte remainder when it cannot split off a free block.
 * Count the actual payload including padding, without touching the hot path. */
size_t cz__sched_retired_bytes(void)
{
    size_t bytes = 0;
    cz_irqflags_t flags = cz_irq_save();
    cz_list_t *pos;
    cz_list_for_each(pos, &graveyard) {
        cz_thread_t *t = CZ_CONTAINER_OF(pos, cz_thread_t, all_node);
        if (!tcb_static(t))
            bytes += cz_malloc_usable_size(t);
    }
    cz_irq_restore(flags);
    return bytes;
}

/* Free the stacks of exited threads.  TCBs go to a FIFO graveyard so that a
 * late cz_thread_join() on a recently exited thread cannot match a new
 * thread that happens to reuse the same allocation. */
static void reap_zombies(void)
{
    cz_list_t *pos, *tmp;
    cz_list_for_each_safe(pos, tmp, &zombies) {
        cz_thread_t *t = CZ_CONTAINER_OF(pos, cz_thread_t, node);
        if (t == current)
            continue;
        cz_list_del(&t->node);
        cz_list_del(&t->all_node);
        nthreads--;
        t->magic = GRAVE_MAGIC;
        if (!t->static_stack && t->stack)
            cz_free(t->stack);
        t->stack = NULL;
        if (t == &boot_thread)
            continue;
        cz_list_add_tail(&graveyard, &t->all_node);
        if (++graveyard_n > GRAVEYARD_MAX) {
            cz_thread_t *old = CZ_CONTAINER_OF(graveyard.next, cz_thread_t, all_node);
            cz_list_del(&old->all_node);
            graveyard_n--;
            old->magic = 0;
            tcb_free(old);
        }
    }
}

static void load_window_roll(u64 now)
{
    u64 span = now - win_start_us;
    if (span < 1000000)
        return;
    u64 idle = idle_us - win_idle_start;
    if (idle > span)
        idle = span;
    last_load_permille = (u32)(1000 - idle * 1000 / span);
    win_start_us = now;
    win_idle_start = idle_us;
}

/* IRQs masked.  Sleep until an interrupt is pending, then let it run. */
static void idle_wait(void)
{
    u64 t0 = cz_time_us();
    if (current)
        current->cpu_us += t0 - current->run_start;
    if (guard_armed) {
        cz__guard_off();
        guard_armed = false;
    }
    if (idle_hook)
        idle_hook(cz_list_empty(&sleepers) ? NO_DEADLINE
                  : CZ_CONTAINER_OF(sleepers.next, cz_thread_t, sleep_node)->wake_us);
    __asm__ volatile("dsb sy\n wfi" ::: "memory");
    u64 t1 = cz_time_us();
    idle_us += t1 - t0;
    /* let the pending interrupt(s) run */
    __asm__ volatile("msr daifclr, #2\n isb\n nop\n msr daifset, #2" ::: "memory");
    t1 = cz_time_us();
    if (current)
        current->run_start = t1;
    load_window_roll(t1);
}

/* IRQs must be masked. The current thread's state must already be set
 * (and it must already be queued if it is T_READY). */
#ifdef CZ_STALLCHECK
volatile u64 cz__sched_entries;   /* read by the stall check's FIQ */
#endif

volatile u32 cz__progress;

/* The current thread gives the CPU away by itself: no hog any more. */
static inline void hog_end(void)
{
    if (CZ_UNLIKELY(current->hog)) {
        set_hog(false);
    }
    if (current->user)
        current->gave_us = ~0ull;             /* counts from when it is back in EL0 */
}

#ifdef RUNQ_LOOK
/* Now and then, the state itself: the steps alone are what the code says about itself. */
static void look_all(cz_thread_t *runs)
{
    static u32 last;
    if (cz__sched_nsteps - last < 1024 || cz__sched_nsteps >= CZ_SCHED_TRACE)
        return;
    cz_list_t *pos;
    u32 n = 0;
    cz_list_for_each(pos, &all_threads) {
        cz_thread_t *t = CZ_CONTAINER_OF(pos, cz_thread_t, all_node);
        if (t->state != T_DEAD) {
            look_thread(t, t == runs);
            n++;
        }
    }
    NOTE('N', NULL, n);
    look_queues();
    last = cz__sched_nsteps;
}
#endif

static void schedule(void)
{
    cz__core0_only("scheduler (a blocking call)");
    cz__progress++;
#ifdef CZ_STALLCHECK
    cz__sched_entries++;
#endif
    if (CZ_UNLIKELY(irq_depth))
        cz_panic("scheduler called from IRQ context (blocking call in an IRQ handler?)");
    for (;;) {
        cz_thread_t *next = next_thread();
        if (next) {
#ifdef RUNQ_LOOK
            look_all(next);
#endif
            if (CZ_UNLIKELY(next->hog) || !guard_armed) {
                cz__guard_arm(next->hog ? GUARD_HOG_MS : GUARD_MS);
                guard_armed = true;
            }
            if (next != current) {
                cz_thread_t *prev = current;
                u64 now = cz_time_us();
#ifdef CZ_OXIDE_METRICS
                u64 wait = now - next->ready_since;
                if (wait > max_ready_us[next->prio]) max_ready_us[next->prio] = wait;
#endif
                check_thread_stack(prev);
                prev->cpu_us += now - prev->run_start;
                next->run_start = now;
                ctx_switches++;
                load_window_roll(now);
                current = next;
                cz_arch_switch(&prev->ctx, &next->ctx);
                /* resumed as prev */
                if (!cz_list_empty(&zombies))
                    reap_zombies();
            }
            return;
        }
        idle_wait();
    }
}

/* ---- threads that run at EL0 (ELF apps) ------------------------------------ */
bool cz__thread_is_hog(void) { return current && current->hog; }

void cz_thread_set_user(void *user)
{
    cz_irqflags_t f = cz_irq_save();
    current->user = user;
    current->gave_us = ~0ull;
    current->abort = false;
    cz_irq_restore(f);
}

/* What a worker computes for a thread that waits for it is that thread's CPU time. */
void cz__thread_far(bool on)
{
    const u64 now = cz_time_us();
    if (!on)
        current->cpu_us += now - current->far_since;
    current->far_since = on ? now : 0;
}

static u64 cpu_of(const cz_thread_t *t, u64 now)
{
    return t->cpu_us + (t == current ? now - t->run_start : t->far_since ? now - t->far_since : 0);
}

void *cz_thread_user(void) { return current ? current->user : NULL; }

bool cz_thread_set_intr(bool on)
{
    current->intr = on;
    return !current->abort;
}

/* Before a thread goes (back) to EL0.  It can be stopped anywhere there, no
 * kernel state is half changed: let a thread of a higher priority go first,
 * and one that has not given the CPU away for GUARD_MS shares it from then
 * on, at the lowest priority. */
bool cz_thread_user_resched(void)
{
    cz_irqflags_t f = cz_irq_save();
    u64 now = cz_time_us();
    expire_sleepers();
    if (current->gave_us == ~0ull)
        current->gave_us = now;
    bool sw = false;
    if (!current->hog && now - current->gave_us >= GUARD_MS * 1000u) {
        set_hog(true);
        sw = true;
    }
    if (current->hog && now - current->run_start >= GUARD_HOG_MS * 1000u)
        sw = true;
    for (int p = NPRIO - 1; p > current->prio && !sw; p--)
        sw = !cz_list_empty(&ready_q[p]);
    if (sw && !current->abort) {
        NOTE('k', NULL, 0);
        make_ready(current);
        schedule();
        now = cz_time_us();
        if (current->hog && now > current->run_start) {   /* nobody else ran: a new slice */
            current->cpu_us += now - current->run_start;
            current->run_start = now;
        }
    }
    cz_irq_restore(f);
    return !current->abort;
}

bool cz_thread_abort(cz_thread_t *t, bool hogs_only)
{
    cz_irqflags_t f = cz_irq_save();
    bool ok = thread_alive(t) && t->user && (t->hog || !hogs_only);
    if (ok) {
        t->abort = true;
        if (t->intr)
            wake_aborted(t);
    }
    cz_irq_restore(f);
    return ok;
}

void cz_yield(void)
{
    cz__core0_only("cz_yield()");
    cz_irqflags_t f = cz_irq_save();
    hog_end();
    cz__progress++;
    check_thread_stack(current);   /* long computations yield: good checkpoint */
    expire_sleepers();
    if (somebody_else()) {
        make_ready(current);
        schedule();
    }
    cz_irq_restore(f);
}

bool cz_should_yield(void)
{
    return somebody_better();
}

/* The caller of every sleep / timed wait is kept, so that `wakeups` can say
 * where a thread the timer keeps waking waits (resolve with symbolize.py). */
#define WAIT_PC ((uintptr_t)__builtin_return_address(0))

static void sleep_us_from(u64 us, uintptr_t pc)
{
    cz_irqflags_t f = cz_irq_save();
    hog_end();
    current->wait_pc = pc;
    sleep_until(cz_deadline_add(cz_time_us(), us));
    schedule();
    cz_irq_restore(f);
}

void cz_sleep_us(u64 us) { sleep_us_from(us, WAIT_PC); }
void cz_sleep_ms(u32 ms) { sleep_us_from((u64)ms * 1000, WAIT_PC); }

/* ---- wait queues ----------------------------------------------------------- */
void cz_waitq_init(cz_waitq_t *wq) { cz_list_init(&wq->waiters); }

/* IRQs masked. */
static int waitq_block(cz_waitq_t *wq, u64 deadline_us)
{
    hog_end();
    block(wq, deadline_us);
    schedule();
    return current->timed_out ? -CZ_ETIMEDOUT : 0;
}

int cz_waitq_wait_until(cz_waitq_t *wq, u64 deadline_us)
{
    cz_irqflags_t f = cz_irq_save();
    int r;
    if (deadline_us != NO_DEADLINE && cz_time_us() >= deadline_us) {
        r = -CZ_ETIMEDOUT;
    } else {
        current->wait_pc = WAIT_PC;
        r = waitq_block(wq, deadline_us);
    }
    cz_irq_restore(f);
    return r;
}

int cz_waitq_wait(cz_waitq_t *wq, int timeout_ms)
{
    if (timeout_ms == 0)
        return -CZ_ETIMEDOUT;
    cz_irqflags_t f = cz_irq_save();
    u64 dl = timeout_ms < 0 ? NO_DEADLINE : cz_time_us() + (u64)timeout_ms * 1000;
    current->wait_pc = WAIT_PC;
    int r = waitq_block(wq, dl);
    cz_irq_restore(f);
    return r;
}

void cz_waitq_wake_one(cz_waitq_t *wq)
{
    cz_irqflags_t f = cz_irq_save();
    wake_one(wq);
    cz_irq_restore(f);
}

void cz_waitq_wake_all(cz_waitq_t *wq)
{
    cz_irqflags_t f = cz_irq_save();
    wake_all(wq);
    cz_irq_restore(f);
}

/* ---- mutex / semaphore ----------------------------------------------------- */
void cz_mutex_init(cz_mutex_t *m) { m->owner = NULL; m->depth = 0; cz_waitq_init(&m->wq); }

void cz_mutex_lock(cz_mutex_t *m)
{
    cz_irqflags_t f = cz_irq_save();
    if (!mutex_try(m)) {
        hog_end();
        mutex_wait(m);
        schedule();                /* comes back as the owner: mutex_give() */
    }
    cz_irq_restore(f);
}

bool cz_mutex_trylock(cz_mutex_t *m)
{
    cz_irqflags_t f = cz_irq_save();
    bool ok = mutex_try(m);
    if (!ok)
        NOTE('#', &m->wq, 0);
    cz_irq_restore(f);
    return ok;
}

void cz_mutex_unlock(cz_mutex_t *m)
{
    cz_irqflags_t f = cz_irq_save();
    if (CZ_UNLIKELY(m->owner != current || m->depth <= 0))
        cz_panic("mutex %p unlocked by '%s' but owned by '%s'", m, current->name,
                 m->owner ? m->owner->name : "nobody");
    mutex_give(m);
    cz_irq_restore(f);
}

void cz_sem_init(cz_sem_t *s, int initial) { s->count = initial; cz_waitq_init(&s->wq); }

int cz_sem_wait(cz_sem_t *s, int timeout_ms)
{
    cz_irqflags_t f = cz_irq_save();
    u64 dl = timeout_ms < 0 ? NO_DEADLINE : cz_time_us() + (u64)timeout_ms * 1000;
    int r = 0;
    while (s->count <= 0) {
        if (timeout_ms == 0 || irq_depth || (dl != NO_DEADLINE && cz_time_us() >= dl)) {
            r = -CZ_ETIMEDOUT;
            break;
        }
        current->wait_pc = WAIT_PC;
        waitq_block(&s->wq, dl);   /* re-check count even after a timeout */
    }
    if (r == 0)
        s->count--;
    cz_irq_restore(f);
    return r;
}

void cz_sem_post(cz_sem_t *s)
{
    cz_irqflags_t f = cz_irq_save();
    s->count++;
    wake_one(&s->wq);
    cz_irq_restore(f);
}

/* ---- threads ------------------------------------------------------------------ */
static cz_thread_t *create(const char *name, cz_thread_fn fn, void *arg, size_t stack_size, int prio,
                           struct cz_proc *proc)
{
    if (!stack_size)
        stack_size = CZ_STACK_DEFAULT;
    if (stack_size < STACK_MIN)
        stack_size = STACK_MIN;
    stack_size = CZ_ALIGN_UP(stack_size, 16);
    cz_thread_t *t = tcb_new();
    if (!t)
        return NULL;
    t->stack = cz_memalign(16, stack_size);
    if (!t->stack) {
        tcb_free(t);
        return NULL;
    }
    memset(t->stack, STACK_FILL, stack_size);
    canary_write(t->stack);
    t->stack_size = stack_size;
    t->magic = THREAD_MAGIC;
    t->prio = t->base_prio = CZ_CLAMP(prio, 0, NPRIO - 1);
    cz_list_init(&t->owned);
    strncpy(t->name, name ? name : "thread", sizeof(t->name) - 1);
    if (current)
        memcpy(t->local, current->local, sizeof(t->local));
    cz_waitq_init(&t->joiners);
    cz_list_init(&t->sleep_node);
    t->ctx.x19_x30[0] = (u64)(uintptr_t)fn;          /* x19 */
    t->ctx.x19_x30[1] = (u64)(uintptr_t)arg;         /* x20 */
    t->ctx.x19_x30[10] = 0;                          /* x29 */
    t->ctx.x19_x30[11] = (u64)(uintptr_t)cz_arch_thread_start; /* x30 */
    t->ctx.sp = (u64)(uintptr_t)(t->stack + stack_size);

    cz_irqflags_t f = cz_irq_save();
    t->proc = proc;
    if (proc)
        cz__proc_thread_added(proc);
    cz_list_add_tail(&all_threads, &t->all_node);
    nthreads++;
    new_thread(t);
    cz_irq_restore(f);
    return t;
}

cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack_size, int prio)
{
    return create(name, fn, arg, stack_size, prio, NULL);
}

/* A helper never outranks its creator: a LOW background job whose command
 * starts a NORMAL worker (python) must not compete with the foreground. */
cz_thread_t *cz_proc_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack_size, int prio)
{
    struct cz_proc *p = current ? current->proc : NULL;
    return create(name, fn, arg, stack_size, p ? CZ_MIN(prio, current->base_prio) : prio, p);
}

void cz_thread_exit(void)
{
    cz_irq_save();
    if (irq_depth)
        cz_panic("cz_thread_exit from IRQ context");
    cz_waitq_wake_all(&current->joiners);
    sleep_list_del(current);
    if (current->proc) {
        u64 now = cz_time_us();
        cz__proc_thread_exited(current->proc, current->cpu_us + (now - current->run_start), current->timer_wakes);
        current->proc = NULL;
    }
    current->state = T_DEAD;
    NOTE('x', NULL, 0);
    cz_list_add_tail(&zombies, &current->node);
    schedule();
    cz_panic("dead thread resumed");
}

/* IRQs masked */
static bool thread_alive(cz_thread_t *t)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &all_threads) {
        if (CZ_CONTAINER_OF(pos, cz_thread_t, all_node) == t)
            return t->magic == THREAD_MAGIC && t->state != T_DEAD;
    }
    return false;
}

void cz_thread_join(cz_thread_t *t)
{
    if (!t)
        return;
    cz_irqflags_t f = cz_irq_save();
    if (t == current) {
        cz_irq_restore(f);
        CZ_LOGW("sched", "thread '%s' tried to join itself", current->name);
        return;
    }
    while (thread_alive(t))
        waitq_block(&t->joiners, NO_DEADLINE);
    cz_irq_restore(f);
}

/* High-water mark: first byte above the canary that is not the fill pattern
 * (stacks are 16-byte aligned: scan 8 bytes at a time). */
static size_t stack_used(const u8 *stack, size_t size)
{
    if (!stack)
        return 0;
    const u64 fill = 0x0101010101010101ull * STACK_FILL;
    size_t i = STACK_CANARY_WORDS * 8;
    while (i + 8 <= size && *(const u64 *)(stack + i) == fill)
        i += 8;
    while (i < size && stack[i] == STACK_FILL)
        i++;
    return size - i;
}

int cz_thread_list(cz_thread_info_t *out, int max)
{
    int n = 0;
    struct { const u8 *stack; size_t size; } st[64];
    cz_irqflags_t f = cz_irq_save();
    cz_list_t *pos;
    cz_list_for_each(pos, &all_threads) {
        if (n >= max)
            break;
        cz_thread_t *t = CZ_CONTAINER_OF(pos, cz_thread_t, all_node);
        cz_thread_info_t *i = &out[n];
        memset(i, 0, sizeof(*i));
        strncpy(i->name, t->name, sizeof(i->name) - 1);
        i->state = t->state == T_READY ? 0 : t->state;
        i->prio = t->prio;
        i->base_prio = t->base_prio;
        i->pid = t->proc ? cz__proc_pid(t->proc) : 0;
        i->cpu_us = cpu_of(t, cz_time_us());
        i->stack_size = t->stack_size;
        i->timer_wakes = t->timer_wakes;
        i->timer_wake_pc = t->timer_pc;
        if (n < (int)CZ_ARRAY_SIZE(st)) {
            st[n].stack = t->stack;
            st[n].size = t->stack_size;
        }
        n++;
    }
    cz_irq_restore(f);
    /* Measure the stacks with IRQs enabled (tens of KB to scan; keeps IRQ
     * latency low).  Safe: stacks are only freed by the scheduler, and this
     * code does not yield. */
    for (int k = 0; k < n && k < (int)CZ_ARRAY_SIZE(st); k++)
        out[k].stack_used_max = stack_used(st[k].stack, st[k].size);
    return n;
}

/* ---- processes (kernel/core/proc.c) ----------------------------------------------- */
struct cz_proc *cz__thread_proc(cz_thread_t *t) { return t ? t->proc : NULL; }

void cz__thread_set_proc(cz_thread_t *t, struct cz_proc *p)
{
    cz_irqflags_t f = cz_irq_save();
    if (t && t->magic == THREAD_MAGIC && t->state != T_DEAD && t->proc != p) {
        if (t->proc)
            cz__proc_thread_moved_out(t->proc, t->cpu_us, t->timer_wakes);
        t->proc = p;
        if (p)
            cz__proc_thread_added(p);
    }
    cz_irq_restore(f);
}

/* CPU time and timer wakeups of p's live threads. */
void cz__sched_proc_usage(struct cz_proc *p, u64 *cpu_us, u32 *timer_wakes, int *threads)
{
    u64 cpu = 0;
    u32 wakes = 0;
    int n = 0;
    cz_irqflags_t f = cz_irq_save();
    u64 now = cz_time_us();
    cz_list_t *pos;
    cz_list_for_each(pos, &all_threads) {
        cz_thread_t *t = CZ_CONTAINER_OF(pos, cz_thread_t, all_node);
        if (t->proc != p || t->state == T_DEAD)
            continue;
        cpu += cpu_of(t, now);
        wakes += t->timer_wakes;
        n++;
    }
    cz_irq_restore(f);
    *cpu_us = cpu;
    *timer_wakes = wakes;
    *threads = n;
}

/* ---- statistics ------------------------------------------------------------- */
int cz_cpu_load(void)
{
    cz_irqflags_t f = cz_irq_save();
    u64 now = cz_time_us();
    load_window_roll(now);
    u32 r = last_load_permille;
    if (now < 1000000) {               /* first second: partial window */
        u64 span = now - win_start_us;
        u64 idle = idle_us - win_idle_start;
        r = span ? (u32)(1000 - CZ_MIN(idle, span) * 1000 / span) : 0;
    }
    cz_irq_restore(f);
    return (int)r;
}

#ifdef CZ_OXIDE_METRICS
void cz_sched_ready_max(u64 out[4])
{
    cz_irqflags_t f = cz_irq_save();
    for (int i = 0; i < NPRIO; i++) out[i] = max_ready_us[i];
    cz_irq_restore(f);
}
#endif

void cz_sched_stats(cz_sched_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    st->load_permille = (u32)cz_cpu_load();
    cz_irqflags_t f = cz_irq_save();
    st->uptime_us = cz_time_us();
    st->idle_us = idle_us;
    st->ctx_switches = ctx_switches;
    st->timer_irqs = timer_irqs;
    st->threads = nthreads;
    cz_irq_restore(f);
    st->irqs = cz_irq_total();
    st->spurious_irqs = cz_irq_spurious();
    cz_console_stats(&st->console_rx_overruns, &st->console_tx_dropped);
}

/* ---- init --------------------------------------------------------------------- */
void cz_sched_init(void)
{
    cz_list_init(&all_threads);
    cz_list_init(&zombies);
    cz_list_init(&graveyard);
    extern u8 __stack_bottom[];
    boot_thread.magic = THREAD_MAGIC;
    boot_thread.prio = boot_thread.base_prio = CZ_PRIO_NORMAL;
    cz_list_init(&boot_thread.owned);
    boot_thread.static_stack = true;
    boot_thread.stack = __stack_bottom + CZ_BOOT_STACK_OFF;
    boot_thread.stack_size = CZ_BOOT_STACK_SIZE;
    /* fill the unused part of the boot stack (below our frame) so that its
     * high-water mark can be measured, and arm its canary */
    u8 *sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    if (sp > boot_thread.stack + 1024 && sp <= boot_thread.stack + CZ_BOOT_STACK_SIZE)
        memset(boot_thread.stack, STACK_FILL, (size_t)(sp - 512 - boot_thread.stack));
    canary_write(boot_thread.stack);
    exc_stack_canary = (u64 *)(__stack_bottom + CZ_EXC_STACK_OFF);
    canary_write((u8 *)exc_stack_canary);
    strcpy(boot_thread.name, "init");
    cz_waitq_init(&boot_thread.joiners);
    cz_list_init(&boot_thread.sleep_node);
    cz_list_add_tail(&all_threads, &boot_thread.all_node);
    nthreads = 1;
    boot_thread.state = T_READY;
    boot_thread.run_start = cz_time_us();
    win_start_us = boot_thread.run_start;
    runq_init(&boot_thread);
}
