/* The part of the scheduler that decides: queues, sleepers, mutexes, who is next.  Included by sched.c and, with a clock and a
 * timer of its own, by tests/host/sched, which compares every step with the specification formal/side/Sched.lean.
 *
 * All with IRQs masked, unless it says otherwise.  Nothing here blocks or switches; from outside it needs only
 * cz_time_us() and cz_timer_hw_set_deadline().  NOTE() tells what was done, before its consequences. */
#pragma once
#include <cz/kernel.h>

#ifdef NOTE
#define RUNQ_LOOK
#else
#define NOTE(what, who, n) ((void)0)
#define LOOKED_AT(now)     (now)
#define NOTE_TIME()        ((void)0)
#endif

enum { T_READY = 0, T_BLOCKED = 1, T_SLEEPING = 2, T_DEAD = 3 };
#define NPRIO 4
#define NO_DEADLINE   (~0ULL)
#define PI_CHAIN_MAX  8             /* priority inheritance: owners followed */

struct cz_thread {
    struct cz_ctx ctx;
    u32        magic;
    int        state;
    int        prio;        /* effective priority (base or inherited) */
    int        base_prio;
    cz_mutex_t *blocked_on; /* mutex this thread waits for */
    cz_list_t  owned;       /* mutexes held (cz_mutex_t.owned_node) */
    struct cz_proc *proc;   /* NULL = kernel (PID 0) */
    bool       timed_out;
    bool       in_sleep_list;
    bool       static_stack;
    cz_list_t  node;        /* ready queue, wait queue or zombies */
    cz_list_t  sleep_node;  /* sleepers (sorted by wake_us) */
    cz_list_t  all_node;    /* all_threads, then graveyard */
    u64        ready_since;
    u64        wake_us;
    cz_waitq_t *wq;
    u8        *stack;
    size_t     stack_size;
    void       *runtime_context;
    cz_waitq_t joiners;
    u64        cpu_us;
    u64        far_since;    /* not 0: a worker core computes for it since then */
    u32        timer_wakes;  /* woken by the timer (sleep / wait timeout end) */
    uintptr_t  wait_pc;      /* caller of the sleep / timed wait it is in */
    uintptr_t  timer_pc;     /* wait_pc of the last timer wakeup (`wakeups`) */
    u64        run_start;
    void      *local[CZ_TLS_SLOTS];  /* cz_thread_local(); inherited at create */
    char       name[24];
    /* a thread that runs an ELF app at EL0 (services/elf) */
    void      *user;         /* cz_thread_set_user(); not inherited */
    bool       hog;          /* did not yield: preempted, at the lowest priority */
    bool       abort;        /* to end instead of going back to EL0 */
    bool       intr;         /* in a wait that abort may cut short */
    u64        gave_us;      /* when it last gave the CPU away by itself */
};

static cz_list_t ready_q[NPRIO];
static cz_list_t sleepers;
static cz_thread_t *current;

static void runq_init(cz_thread_t *running)
{
    for (int i = 0; i < NPRIO; i++)
        cz_list_init(&ready_q[i]);
    cz_list_init(&sleepers);
    current = running;
    NOTE('i', current, (u64)current->prio);
}

/* ---- sleepers ------------------------------------------------------------------ */
static void sleep_list_reprogram(void)
{
    NOTE('A', NULL, cz_list_empty(&sleepers) ? NO_DEADLINE : CZ_CONTAINER_OF(sleepers.next, cz_thread_t, sleep_node)->wake_us);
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
    t->ready_since = cz_time_us();
    NOTE('r', t, t->ready_since << 1 | t->timed_out);
    cz_list_add_tail(&ready_q[t->prio], &t->node);
}

static void new_thread(cz_thread_t *t)
{
    NOTE('n', t, (u64)t->prio);
    make_ready(t);
}

static void set_effective(cz_thread_t *t, int prio)
{
    if (t->prio == prio)
        return;
    NOTE('p', t, (u64)prio);
    t->prio = prio;
    if (t->state == T_READY && t != current) {   /* move to the new queue */
        cz_list_del(&t->node);
        cz_list_add_tail(&ready_q[prio], &t->node);
    }
}

/* Wake every sleeper whose deadline passed.  IRQs masked.  Returns true if
 * the hardware deadline was reprogrammed. */
static bool expire_sleepers(void)
{
    if (cz_list_empty(&sleepers))
        return false;
    u64 now = cz_time_us();
    NOTE('l', NULL, now);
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

/* The timer's interrupt: the handler disabled the compare, so always re-arm. */
static void timer_fired(void)
{
    NOTE('f', NULL, 0);
    if (!expire_sleepers())
        sleep_list_reprogram();
}

/* ---- who is next ----------------------------------------------------------------- */
/* The next thread is the head of the highest queue, except that the thread of
 * a lower queue that waits the longest gets one turn once it is overdue.  Never
 * before realtime, and never a hog (cz_thread_user_resched): those only run when nobody
 * else wants to.  That thread, ready before `since` at a priority below `top`,
 * or NULL.  IRQ handlers only append to the queues: volatile loads suffice. */
#define READY_AGE_US 16000u
static cz_thread_t *overdue(int top, u64 since)
{
    cz_thread_t *old = NULL;
    if (top == CZ_PRIO_REALTIME)
        return NULL;
    for (int p = top - 1; p >= 0; p--) {
        cz_list_t *n = *(cz_list_t *volatile *)&ready_q[p].next;
        while (n != &ready_q[p] && CZ_CONTAINER_OF(n, cz_thread_t, node)->hog)
            n = *(cz_list_t *volatile *)&n->next;
        if (n == &ready_q[p])
            continue;
        cz_thread_t *t = CZ_CONTAINER_OF(n, cz_thread_t, node);
        if (t->ready_since < since) {
            old = t;
            since = t->ready_since;
        }
    }
    return old && LOOKED_AT(cz_time_us()) - since >= READY_AGE_US ? old : NULL;
}

static cz_thread_t *pick_ready(void)
{
    for (int p = NPRIO - 1; p >= 0; p--) {
        if (!cz_list_empty(&ready_q[p])) {
            cz_thread_t *t = CZ_CONTAINER_OF(ready_q[p].next, cz_thread_t, node);
            cz_thread_t *old = overdue(p, t->ready_since);
            if (old)
                t = old;
            cz_list_del(&t->node);
            return t;
        }
    }
    return NULL;
}

/* The next thread, off its queue; NULL: nobody wants to run. */
static cz_thread_t *next_thread(void)
{
    expire_sleepers();
    NOTE_TIME();
    cz_thread_t *t = pick_ready();
    NOTE('K', t, looked_at);
    return t;
}

/* Avoid rescheduling when no equal, higher or overdue peer is ready. */
static bool somebody_else(void)
{
    NOTE_TIME();
    bool other = overdue(current->prio, ~0ull) != NULL;
    for (int p = NPRIO - 1; p >= current->prio && !other; p--)
        other = !cz_list_empty(&ready_q[p]);
    NOTE(other ? 'g' : 'y', NULL, looked_at);
    return other;
}

/* The same without equals, and with IRQs enabled: their handlers add to the ready queues, so volatile loads, never cached */
static bool somebody_better(void)
{
    for (int p = NPRIO - 1; p > current->prio; p--)
        if (*(cz_list_t *volatile *)&ready_q[p].next != &ready_q[p])
            return true;
    return overdue(current->prio, ~0ull) != NULL;
}

/* ---- waiting --------------------------------------------------------------------- */
static inline void waitq_lazy_init(cz_waitq_t *wq)
{
    if (CZ_UNLIKELY(wq->waiters.next == NULL))
        cz_list_init(&wq->waiters);   /* zero-initialised waitq */
}

static void queue_up(char how, cz_waitq_t *wq, u64 deadline_us)
{
    waitq_lazy_init(wq);
    current->state = T_BLOCKED;
    current->timed_out = false;
    current->wq = wq;
    NOTE(how, wq, deadline_us);
    cz_list_add_tail(&wq->waiters, &current->node);
    if (deadline_us != NO_DEADLINE)
        sleep_list_add(current, deadline_us);
}

/* The current thread stops: next_thread() has to follow. */
static void block(cz_waitq_t *wq, u64 deadline_us) { queue_up('b', wq, deadline_us); }

static void sleep_until(u64 wake_us)
{
    current->state = T_SLEEPING;
    NOTE('s', NULL, wake_us);
    sleep_list_add(current, wake_us);
}

/* IRQs masked */
static void wake_thread(cz_thread_t *t)
{
    cz_list_del(&t->node);
    t->wq = NULL;
    sleep_list_del(t);
    make_ready(t);
}

/* End the sleep or wait of a thread, as if it had timed out.  Not while it waits for a mutex: it cannot go on without, and
 * if the owner let go before it is back in the queue, it would wait for a mutex that nobody has. */
static bool wake_aborted(cz_thread_t *t)
{
    if (t->blocked_on)
        return false;
    if (t->state == T_BLOCKED || t->state == T_SLEEPING)
        NOTE('B', t, 0);
    if (t->state == T_BLOCKED) {
        t->timed_out = true;
        wake_thread(t);
    } else if (t->state == T_SLEEPING) {
        sleep_list_del(t);
        make_ready(t);
    } else {
        return false;
    }
    return true;
}

/* The first that waits, or NULL */
static cz_thread_t *wake_one(cz_waitq_t *wq)
{
    NOTE('1', wq, 0);
    if (!wq->waiters.next || cz_list_empty(&wq->waiters))
        return NULL;
    cz_thread_t *t = CZ_CONTAINER_OF(wq->waiters.next, cz_thread_t, node);
    wake_thread(t);
    return t;
}

static void wake_all(cz_waitq_t *wq)
{
    NOTE('a', wq, 0);
    while (wq->waiters.next && !cz_list_empty(&wq->waiters))
        wake_thread(CZ_CONTAINER_OF(wq->waiters.next, cz_thread_t, node));
}

/* ---- mutexes and priority inheritance ---------------------------------------------- */
/* Base priority, raised to the highest waiter of any mutex t holds.  A hog stays at the lowest: it was
 * stopped at EL0, where the only mutex it holds is the one its app's other threads wait for (services/elf,
 * p->run), and those must not lend it their priority over the rest of the system. */
static int pi_compute(cz_thread_t *t)
{
    if (t->hog)
        return CZ_PRIO_LOW;
    int p = t->base_prio;
    cz_list_t *mp, *wp;
    if (!t->owned.next)
        return p;
    cz_list_for_each(mp, &t->owned) {
        cz_mutex_t *m = CZ_CONTAINER_OF(mp, cz_mutex_t, owned_node);
        if (!m->wq.waiters.next)
            continue;
        cz_list_for_each(wp, &m->wq.waiters) {
            int wpri = CZ_CONTAINER_OF(wp, cz_thread_t, node)->prio;
            if (wpri > p)
                p = wpri;
        }
    }
    return p;
}

/* Recompute t's effective priority and pass a change on to the owner of the
 * mutex t waits for, and so on (bounded). */
static void pi_update(cz_thread_t *t)
{
    for (int depth = 0; t && depth < PI_CHAIN_MAX; depth++) {
        int p = pi_compute(t);
        if (p == t->prio)
            return;
        set_effective(t, p);
        if (t->state != T_BLOCKED || !t->blocked_on)
            return;
        t = t->blocked_on->owner;
    }
}

static void set_base(cz_thread_t *t, int prio)
{
    NOTE('o', t, (u64)prio);
    t->base_prio = prio;
    pi_update(t);
}

static void set_hog(bool on)
{
    NOTE('h', NULL, on);
    current->hog = on;
    pi_update(current);
}

static void mutex_take(cz_mutex_t *m, cz_thread_t *t)
{
    m->owner = t;
    m->depth = 1;
    if (!t->owned.next)
        cz_list_init(&t->owned);
    cz_list_add_tail(&t->owned, &m->owned_node);
}

/* False: somebody else has it */
static bool mutex_try(cz_mutex_t *m)
{
    if (!m->owner) {
        NOTE('t', &m->wq, 0);
        mutex_take(m, current);
    } else if (m->owner == current) {
        NOTE('+', &m->wq, 0);
        m->depth++;
    } else {
        return false;
    }
    return true;
}

/* The current thread queues up and stops; who unlocks hands the mutex over (FIFO).  Meanwhile the owner inherits our
 * priority if it is lower. */
static void mutex_wait(cz_mutex_t *m)
{
    current->blocked_on = m;
    queue_up('w', &m->wq, NO_DEADLINE);
    pi_update(m->owner);
}

static void mutex_give(cz_mutex_t *m)
{
    NOTE('u', &m->wq, 0);
    if (--m->depth)
        return;
    cz_list_del(&m->owned_node);
    if (m->wq.waiters.next && !cz_list_empty(&m->wq.waiters)) {
        cz_thread_t *t = CZ_CONTAINER_OF(m->wq.waiters.next, cz_thread_t, node);
        wake_thread(t);
        t->blocked_on = NULL;
        mutex_take(m, t);
        pi_update(t);          /* the new owner inherits the remaining waiters */
    } else {
        m->owner = NULL;
    }
    pi_update(current);        /* drop what this mutex lent us */
}

/* ---- the real state, for the comparison ---------------------------------------------- */
#ifdef RUNQ_LOOK
#define LOOK_SLEEPERS NPRIO

/* Its length; -1 if it is not the same backwards */
static u32 look_length(const cz_list_t *l)
{
    u32 n = 0, back = 0;
    for (const cz_list_t *p = l->next; p != l; p = p->next)
        n++;
    for (const cz_list_t *p = l->prev; p != l; p = p->prev)
        back++;
    return n == back ? n : ~0u;
}

static void look_queues(void)
{
    cz_list_t *p;
    for (u64 q = 0; q <= NPRIO; q++) {
        cz_list_t *l = q == LOOK_SLEEPERS ? &sleepers : &ready_q[q];
        NOTE('Q', NULL, q << 32 | look_length(l));
        u64 i = 0;
        cz_list_for_each(p, l)
            NOTE('q', q == LOOK_SLEEPERS ? CZ_CONTAINER_OF(p, cz_thread_t, sleep_node) : CZ_CONTAINER_OF(p, cz_thread_t, node), q << 32 | i++);
    }
}

static void look_thread(cz_thread_t *t, bool runs)
{
    cz_list_t *p;
    NOTE('T', t, (u64)(runs ? 9 : t->state) | (u64)t->prio << 4 | (u64)t->base_prio << 8 | (u64)t->hog << 12 | (u64)t->timed_out << 16);
    if (t->in_sleep_list)
        NOTE('D', t, t->wake_us);
    if (!runs && t->state == T_BLOCKED) {
        u64 i = 0;
        cz_list_for_each(p, &t->wq->waiters) {
            if (p == &t->node)
                break;
            i++;
        }
        NOTE('v', t, i << 32 | (u32)(uintptr_t)t->wq);
        NOTE('V', t, t->blocked_on ? (u32)(uintptr_t)&t->blocked_on->wq : 0);
    }
    u32 n = 0;
    if (t->owned.next)
        cz_list_for_each(p, &t->owned) {
            cz_mutex_t *m = CZ_CONTAINER_OF(p, cz_mutex_t, owned_node);
            NOTE('O', m->owner, (u64)m->depth << 32 | (u32)(uintptr_t)&m->wq);
            n++;
        }
    NOTE('H', t, n);
}
#endif
