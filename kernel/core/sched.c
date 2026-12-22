/* Cooperative scheduler, wait queues, mutexes, semaphores, sleep.
 *
 * Single core (core 0), no preemption.  The scheduler state is protected by
 * masking IRQs, because IRQ handlers may wake threads.  When nothing is
 * runnable the scheduler idles in place with WFI (tickless: the generic timer
 * is programmed for the earliest sleeper, or switched off if there is none).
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
#include <setjmp.h>
#include <string.h>
#include "../arch/arch.h"

enum { T_READY = 0, T_BLOCKED = 1, T_SLEEPING = 2, T_DEAD = 3 };
#define THREAD_MAGIC  0x54485244u   /* "THRD" */
#define GRAVE_MAGIC   0x44454144u   /* "DEAD" */
#define STACK_FILL    0xCDu
#define STACK_CANARY  0x5AFEC0DE5AFEC0DEull
#define STACK_CANARY_WORDS 8        /* 64 bytes */
#define STACK_MIN     2048u
#define NPRIO 4
#define GRAVEYARD_MAX 32
#define NO_DEADLINE   (~0ULL)

struct cz_thread {
    struct cz_ctx ctx;
    u32        magic;
    int        state;
    int        prio;
    bool       timed_out;
    bool       in_sleep_list;
    bool       static_stack;
    cz_list_t  node;        /* ready queue, wait queue or zombies */
    cz_list_t  sleep_node;  /* sleepers (sorted by wake_us) */
    cz_list_t  all_node;    /* all_threads, then graveyard */
    u64        wake_us;
    cz_waitq_t *wq;
    u8        *stack;
    size_t     stack_size;
    cz_waitq_t joiners;
    u64        cpu_us;
    u32        timer_wakes;  /* woken by the timer (sleep / wait timeout end) */
    uintptr_t  wait_pc;      /* caller of the sleep / timed wait it is in */
    uintptr_t  timer_pc;     /* wait_pc of the last timer wakeup (`wakeups`) */
    u64        run_start;
    void      *local[CZ_TLS_SLOTS];  /* cz_thread_local(); inherited at create */
    char       name[24];
    /* an ELF app's thread: its image, and where to go when the app is ended */
    uintptr_t  img_lo, img_hi;
    void      *unwind;
    bool       hog;          /* did not yield: preempted, at the lowest priority */
    bool       abort;
    int        base_prio;    /* prio to go back to when it yields (hog) */
    int        locks;        /* kernel mutexes it holds */
};

/* the guard's check (guard.c): how long a thread may run without yielding
 * before it is looked at, and the time slice of one that was stopped */
#define GUARD_MS      100
#define GUARD_HOG_MS  10

static bool guard_armed;
static bool thread_alive(cz_thread_t *t);
static cz_list_t ready_q[NPRIO];
static cz_list_t sleepers;
static cz_list_t all_threads;
static cz_list_t zombies;
static cz_list_t graveyard;
static int graveyard_n;
static cz_thread_t boot_thread;
static cz_thread_t *current;
static u64 idle_us;
static cz_idle_hook_t idle_hook;
static int irq_depth;
static u64 ctx_switches;
static u64 timer_irqs;
static u32 nthreads;
/* CPU load window */
static u64 win_start_us, win_idle_start;
static u32 last_load_permille;
static u64 *exc_stack_canary;

/* ------------------------------------------------------------------------ */
cz_irqflags_t cz_irq_save(void)
{
    u64 f;
    /* leave FIQs on: the guard (or the stall check) must see masked sections
     * that hang too.  Its handler only reads there. */
    __asm__ volatile("mrs %0, daif\n msr daifset, #2" : "=r"(f) :: "memory");
    return f;
}

void cz_irq_restore(cz_irqflags_t f)
{
    __asm__ volatile("msr daif, %0" :: "r"(f) : "memory");
}

bool cz_in_irq(void) { return irq_depth > 0; }
void cz__irq_enter(void) { irq_depth++; }
void cz__irq_exit(void) { irq_depth--; }

cz_thread_t *cz_thread_self(void) { return current; }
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

/* ---- sleepers (IRQs masked) --------------------------------------------- */
static void sleep_list_reprogram(void)
{
    if (cz_list_empty(&sleepers)) {
        cz_timer_hw_set_deadline(NO_DEADLINE);
    } else {
        cz_thread_t *t = CZ_CONTAINER_OF(sleepers.next, cz_thread_t, sleep_node);
        cz_timer_hw_set_deadline(t->wake_us);
    }
}

static void sleep_list_add(cz_thread_t *t, u64 wake_us)
{
    t->wake_us = wake_us;
    cz_list_t *pos;
    cz_list_for_each(pos, &sleepers) {
        cz_thread_t *o = CZ_CONTAINER_OF(pos, cz_thread_t, sleep_node);
        if (o->wake_us > wake_us)
            break;
    }
    cz_list_add_tail(pos, &t->sleep_node);   /* insert before pos */
    t->in_sleep_list = true;
    if (sleepers.next == &t->sleep_node)
        sleep_list_reprogram();
}

static void sleep_list_del(cz_thread_t *t)
{
    if (!t->in_sleep_list)
        return;
    bool was_head = sleepers.next == &t->sleep_node;
    cz_list_del(&t->sleep_node);
    t->in_sleep_list = false;
    if (was_head)
        sleep_list_reprogram();
}

static void make_ready(cz_thread_t *t)
{
    t->state = T_READY;
    cz_list_add_tail(&ready_q[t->prio], &t->node);
}

/* Wake every sleeper whose deadline passed.  IRQs masked.  Returns true if
 * the hardware deadline was reprogrammed. */
static bool expire_sleepers(void)
{
    if (cz_list_empty(&sleepers))
        return false;
    u64 now = cz_time_us();
    bool changed = false;
    while (!cz_list_empty(&sleepers)) {
        cz_thread_t *t = CZ_CONTAINER_OF(sleepers.next, cz_thread_t, sleep_node);
        if (t->wake_us > now)
            break;
        cz_list_del(&t->sleep_node);
        t->in_sleep_list = false;
        changed = true;
        t->timer_wakes++;
        t->timer_pc = t->wait_pc;
#ifdef CZ_WAKE_TRACE
        if (now > CZ_WAKE_TRACE_FROM && now < CZ_WAKE_TRACE_FROM + 10000000)
            cz_printk("[wake] thread %s\n", t->name);
#endif
        if (t->state == T_BLOCKED) {      /* timed wait */
            cz_list_del(&t->node);
            t->wq = NULL;
            t->timed_out = true;
        }
        make_ready(t);
    }
    if (changed)
        sleep_list_reprogram();
    return changed;
}

/* Called from the scheduler (IRQs masked). */
void cz_sched_timer_expired(void) { expire_sleepers(); }

/* CNTV interrupt: the handler disabled the compare, so always re-arm. */
void cz_sched_timer_irq(void)
{
    timer_irqs++;
    if (!expire_sleepers())
        sleep_list_reprogram();
}

static cz_thread_t *pick_ready(void)
{
    for (int p = NPRIO - 1; p >= 0; p--) {
        if (!cz_list_empty(&ready_q[p])) {
            cz_list_t *n = ready_q[p].next;
            cz_list_del(n);
            return CZ_CONTAINER_OF(n, cz_thread_t, node);
        }
    }
    return NULL;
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
            cz_free(old);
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
        current->hog = false;
        current->prio = current->base_prio;
    }
}

static void schedule(void)
{
    cz__progress++;
#ifdef CZ_STALLCHECK
    cz__sched_entries++;
#endif
    if (CZ_UNLIKELY(irq_depth))
        cz_panic("scheduler called from IRQ context (blocking call in an IRQ handler?)");
    for (;;) {
        expire_sleepers();
        cz_thread_t *next = pick_ready();
        if (next) {
            if (CZ_UNLIKELY(next->hog) || !guard_armed) {
                cz__guard_arm(next->hog ? GUARD_HOG_MS : GUARD_MS);
                guard_armed = true;
            }
            if (next != current) {
                cz_thread_t *prev = current;
                u64 now = cz_time_us();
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

static inline bool in_image(const cz_thread_t *t, uintptr_t pc) { return pc >= t->img_lo && pc < t->img_hi; }

/* An app that is to end leaves here if it is about to go on in its own code. */
static void abort_check(uintptr_t pc)
{
    if (CZ_UNLIKELY(current->abort) && in_image(current, pc) && !current->locks && !irq_depth)
        cz__thread_unwind(CZ_UNWIND_ABORT);
}

void cz__thread_unwind(int why)
{
    cz_thread_t *t = current;
    t->abort = false;
    hog_end();
    /* the app's timers, before the stack they may live in is used again */
    cz__timers_purge(t->img_lo, t->img_hi);
    void *jb = t->unwind;
    t->unwind = NULL;
    __asm__ volatile("msr daifclr, #3" ::: "memory");
    if (jb)
        longjmp(*(jmp_buf *)jb, why);
    cz_thread_exit();                       /* a helper thread of the app */
}

/* A thread that was stopped in its app's code (cz_arch_preempted). */
void cz__preempted(void)
{
    cz_irqflags_t f = cz_irq_save();
    check_thread_stack(current);
    if (!current->hog) {
        current->hog = true;
        current->base_prio = current->prio;
        current->prio = CZ_PRIO_LOW;
    }
    if (!current->abort) {
        make_ready(current);
        schedule();
    }
    cz_irq_restore(f);
    if (current->abort && !current->locks)
        cz__thread_unwind(CZ_UNWIND_ABORT);
}

bool cz__thread_has_image(void) { return current && current->img_hi; }
bool cz__thread_is_hog(void) { return current && current->hog; }
bool cz__thread_in_image(uintptr_t pc) { return current && in_image(current, pc); }
bool cz__thread_room(uintptr_t sp, size_t n)
{
    uintptr_t lo = (uintptr_t)current->stack + STACK_CANARY_WORDS * 8;
    return current->stack && sp >= lo + n && sp <= (uintptr_t)current->stack + current->stack_size;
}
bool cz__thread_unwindable(void)
{
    return current && current->img_hi && !current->locks && !irq_depth && canary_ok(current->stack);
}

void cz_thread_image_enter(uintptr_t lo, uintptr_t hi, void *unwind)
{
    cz_irqflags_t f = cz_irq_save();
    current->img_lo = lo;
    current->img_hi = hi;
    current->unwind = unwind;
    current->abort = false;
    cz_irq_restore(f);
}

void cz_thread_image_leave(void) { cz_thread_image_enter(0, 0, NULL); }

bool cz_thread_abort(cz_thread_t *t, bool hogs_only)
{
    cz_irqflags_t f = cz_irq_save();
    bool ok = thread_alive(t) && t->img_hi && (t->hog || !hogs_only);
    if (ok)
        t->abort = true;
    cz_irq_restore(f);
    return ok;
}

int cz_image_abandon(uintptr_t lo, uintptr_t hi)
{
    int n = 0;
    cz_irqflags_t f = cz_irq_save();
    cz_list_t *pos;
    cz_list_for_each(pos, &all_threads) {
        cz_thread_t *t = CZ_CONTAINER_OF(pos, cz_thread_t, all_node);
        if (t != current && t->state != T_DEAD && t->img_lo == lo && t->img_hi == hi) {
            t->abort = true;
            n++;
        }
    }
    cz_irq_restore(f);
    return n;
}

void cz_yield(void)
{
    cz_irqflags_t f = cz_irq_save();
    hog_end();
    cz__progress++;
    check_thread_stack(current);   /* long computations yield: good checkpoint */
    expire_sleepers();
    /* fast path: nothing else ready at this or a higher priority, so the
     * scheduler would pick us again anyway */
    bool other = false;
    for (int p = NPRIO - 1; p >= current->prio && !other; p--)
        other = !cz_list_empty(&ready_q[p]);
    if (other) {
        make_ready(current);
        schedule();
    }
    cz_irq_restore(f);
    abort_check((uintptr_t)__builtin_return_address(0));
}

/* The caller of every sleep / timed wait is kept, so that `wakeups` can say
 * where a thread the timer keeps waking waits (resolve with symbolize.py). */
#define WAIT_PC ((uintptr_t)__builtin_return_address(0))

static void sleep_us_from(u64 us, uintptr_t pc)
{
    cz_irqflags_t f = cz_irq_save();
    hog_end();
    current->state = T_SLEEPING;
    current->wait_pc = pc;
    sleep_list_add(current, cz_deadline_add(cz_time_us(), us));
    schedule();
    cz_irq_restore(f);
    abort_check(pc);
}

void cz_sleep_us(u64 us) { sleep_us_from(us, WAIT_PC); }
void cz_sleep_ms(u32 ms) { sleep_us_from((u64)ms * 1000, WAIT_PC); }

/* ---- wait queues ----------------------------------------------------------- */
void cz_waitq_init(cz_waitq_t *wq) { cz_list_init(&wq->waiters); }

static inline void waitq_lazy_init(cz_waitq_t *wq)
{
    if (CZ_UNLIKELY(wq->waiters.next == NULL))
        cz_list_init(&wq->waiters);   /* zero-initialised waitq */
}

/* IRQs masked. */
static int waitq_block(cz_waitq_t *wq, u64 deadline_us)
{
    waitq_lazy_init(wq);
    hog_end();
    current->state = T_BLOCKED;
    current->timed_out = false;
    current->wq = wq;
    cz_list_add_tail(&wq->waiters, &current->node);
    if (deadline_us != NO_DEADLINE)
        sleep_list_add(current, deadline_us);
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
    if (!(f & (1u << 7)))                   /* not inside the caller's masked section */
        abort_check(WAIT_PC);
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
    if (!(f & (1u << 7)))
        abort_check(WAIT_PC);
    return r;
}

/* IRQs masked */
static void wake_thread(cz_thread_t *t)
{
    cz_list_del(&t->node);
    t->wq = NULL;
    sleep_list_del(t);
    make_ready(t);
}

void cz_waitq_wake_one(cz_waitq_t *wq)
{
    cz_irqflags_t f = cz_irq_save();
    if (wq->waiters.next && !cz_list_empty(&wq->waiters))
        wake_thread(CZ_CONTAINER_OF(wq->waiters.next, cz_thread_t, node));
    cz_irq_restore(f);
}

void cz_waitq_wake_all(cz_waitq_t *wq)
{
    cz_irqflags_t f = cz_irq_save();
    while (wq->waiters.next && !cz_list_empty(&wq->waiters))
        wake_thread(CZ_CONTAINER_OF(wq->waiters.next, cz_thread_t, node));
    cz_irq_restore(f);
}

/* ---- mutex / semaphore ----------------------------------------------------- */
void cz_mutex_init(cz_mutex_t *m) { m->owner = NULL; m->depth = 0; cz_waitq_init(&m->wq); }

/* mutexes an app keeps in its own image do not count: they go with it */
static inline int counted(const cz_thread_t *t, const cz_mutex_t *m) { return !in_image(t, (uintptr_t)m); }

void cz_mutex_lock(cz_mutex_t *m)
{
    cz_irqflags_t f = cz_irq_save();
    if (!m->owner) {
        m->owner = current;
        m->depth = 1;
        current->locks += counted(current, m);
    } else if (m->owner == current) {
        m->depth++;
    } else {
        /* the unlocker hands ownership over directly (FIFO) */
        while (m->owner != current)
            waitq_block(&m->wq, NO_DEADLINE);
    }
    cz_irq_restore(f);
}

bool cz_mutex_trylock(cz_mutex_t *m)
{
    cz_irqflags_t f = cz_irq_save();
    bool ok = true;
    if (!m->owner) {
        m->owner = current;
        m->depth = 1;
        current->locks += counted(current, m);
    } else if (m->owner == current) {
        m->depth++;
    } else {
        ok = false;
    }
    cz_irq_restore(f);
    return ok;
}

void cz_mutex_unlock(cz_mutex_t *m)
{
    cz_irqflags_t f = cz_irq_save();
    if (CZ_UNLIKELY(m->owner != current || m->depth <= 0))
        cz_panic("mutex %p unlocked by '%s' but owned by '%s'", m, current->name,
                 m->owner ? m->owner->name : "nobody");
    if (--m->depth == 0) {
        current->locks -= counted(current, m);
        waitq_lazy_init(&m->wq);
        if (!cz_list_empty(&m->wq.waiters)) {
            cz_thread_t *t = CZ_CONTAINER_OF(m->wq.waiters.next, cz_thread_t, node);
            m->owner = t;
            m->depth = 1;
            t->locks += counted(t, m);
            wake_thread(t);
        } else {
            m->owner = NULL;
        }
    }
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
    waitq_lazy_init(&s->wq);
    if (!cz_list_empty(&s->wq.waiters))
        wake_thread(CZ_CONTAINER_OF(s->wq.waiters.next, cz_thread_t, node));
    cz_irq_restore(f);
}

/* ---- threads ------------------------------------------------------------------ */
cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack_size, int prio)
{
    if (!stack_size)
        stack_size = CZ_STACK_DEFAULT;
    if (stack_size < STACK_MIN)
        stack_size = STACK_MIN;
    stack_size = CZ_ALIGN_UP(stack_size, 16);
    cz_thread_t *t = cz_calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    t->stack = cz_memalign(16, stack_size);
    if (!t->stack) {
        cz_free(t);
        return NULL;
    }
    memset(t->stack, STACK_FILL, stack_size);
    canary_write(t->stack);
    t->stack_size = stack_size;
    t->magic = THREAD_MAGIC;
    t->prio = CZ_CLAMP(prio, 0, NPRIO - 1);
    strncpy(t->name, name ? name : "thread", sizeof(t->name) - 1);
    if (current && (uintptr_t)fn >= current->img_lo && (uintptr_t)fn < current->img_hi) {
        t->img_lo = current->img_lo;
        t->img_hi = current->img_hi;
    }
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
    cz_list_add_tail(&all_threads, &t->all_node);
    nthreads++;
    make_ready(t);
    cz_irq_restore(f);
    return t;
}

void cz_thread_exit(void)
{
    cz_irq_save();
    if (irq_depth)
        cz_panic("cz_thread_exit from IRQ context");
    cz_waitq_wake_all(&current->joiners);
    sleep_list_del(current);
    current->state = T_DEAD;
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
        i->cpu_us = t->cpu_us + (t == current ? cz_time_us() - t->run_start : 0);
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
    for (int i = 0; i < NPRIO; i++)
        cz_list_init(&ready_q[i]);
    cz_list_init(&sleepers);
    cz_list_init(&all_threads);
    cz_list_init(&zombies);
    cz_list_init(&graveyard);
    extern u8 __stack_bottom[];
    boot_thread.magic = THREAD_MAGIC;
    boot_thread.prio = CZ_PRIO_NORMAL;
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
    current = &boot_thread;
}
