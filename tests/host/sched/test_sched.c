/* Random calls of the scheduler's deciding part (kernel/core/runq.h) as interrupts and threads would make them, with a clock
 * and a timer of our own.  Every step is a line of the trace that formal/side/Replay.lean compares with the specification.
 *   test_sched SEED STEPS
 *   test_sched chain          a chain of owners longer than priorities are passed on */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/types.h>

struct cz_ctx { u64 x; };
static u64 clock_us = 1000, armed = ~0ull, looked_at;
static void note(char what, const void *who, u64 n);
u64 cz_time_us(void) { return clock_us; }
void cz_timer_hw_set_deadline(u64 us) { armed = us; }
#define NOTE(what, who, n) note(what, who, n)
#define LOOKED_AT(now)     (looked_at = (now))
#define NOTE_TIME()        (looked_at = cz_time_us())
#include "../../../kernel/core/runq.h"

#define THREADS 10
#define QUEUES  4
#define MUTEXES 5
static cz_thread_t th[THREADS];
static cz_waitq_t wq[QUEUES];
static cz_mutex_t mx[THREADS];

static const char *name(const void *p)
{
    static char b[16];
    const cz_thread_t *t = p;
    const cz_mutex_t *m = CZ_CONTAINER_OF((cz_waitq_t *)p, cz_mutex_t, wq);
    if (t >= th && t < th + THREADS)
        sprintf(b, "t%d", (int)(t - th));
    else if (m >= mx && m < mx + THREADS)
        sprintf(b, "m%d", (int)(m - mx));
    else
        sprintf(b, "q%d", (int)((const cz_waitq_t *)p - wq));
    return b;
}
/* a queue by the lower half of its address */
static const char *whole(u32 low)
{
    for (int i = 0; i < QUEUES; i++)
        if ((u32)(uintptr_t)&wq[i] == low)
            return name(&wq[i]);
    for (int i = 0; i < THREADS; i++)
        if ((u32)(uintptr_t)&mx[i].wq == low)
            return name(&mx[i].wq);
    return "?";
}
static const char *date(u64 n)
{
    static char b[24];
    return n == ~0ull ? "-" : (sprintf(b, "%llu", (unsigned long long)n), b);
}
static void note(char what, const void *who, u64 n)
{
    const unsigned long long v = n;
    switch (what) {
    case 'i': printf("boot %s %llu\n", name(who), v); break;
    case 'n': printf("new %s %llu\n", name(who), v); break;
    case 'r': printf("ready %s %llu %d\n", name(who), v >> 1, (int)(v & 1)); break;
    case 'b': printf("block %s %s\n", name(who), date(n)); break;
    case 's': printf("sleep %llu\n", v); break;
    case 'x': printf("exit\n"); break;
    case '1': printf("one %s\n", name(who)); break;
    case 'a': printf("all %s\n", name(who)); break;
    case 'B': printf("abort %s\n", name(who)); break;
    case 'l': printf("late %llu\n", v); break;
    case 'g': printf("give %llu\n", v); break;
    case 'y': printf("stay %llu\n", v); break;
    case 'k': printf("kick\n"); break;
    case 'p': printf("prio %s %llu\n", name(who), v); break;
    case 'h': printf("hog %llu\n", v); break;
    case 'K': printf("pick %llu %s\n", v, who ? name(who) : "-"); break;
    case 'A': printf("arm %s\n", date(n)); break;
    case 'f': printf("fired\n"); break;
    case 'o': printf("base %s %llu\n", name(who), v); break;
    case 't': printf("take %s\n", name(who)); break;
    case '+': printf("again %s\n", name(who)); break;
    case '#': printf("busy %s\n", name(who)); break;
    case 'w': printf("wait %s\n", name(who)); break;
    case 'u': printf("unlock %s\n", name(who)); break;
    case 'T': printf("is %s %llu\n", name(who), v); break;
    case 'D': printf("until %s %llu\n", name(who), v); break;
    case 'v': printf("in %s", name(who)); printf(" %u %s\n", (unsigned)(v >> 32), whole((u32)v)); break;
    case 'V': printf("for %s", name(who)); printf(" %s\n", v ? whole((u32)v) : "-"); break;
    case 'O': printf("owns %s", name(who)); printf(" %u %s\n", (unsigned)(v >> 32), whole((u32)v)); break;
    case 'H': printf("holds %s %llu\n", name(who), v); break;
    case 'N': printf("threads %llu\n", v); break;
    case 'Q': printf("queue %u %u\n", (unsigned)(v >> 32), (unsigned)v); break;
    case 'q': printf("place %s %u %u\n", name(who), (unsigned)(v >> 32), (unsigned)v); break;
    default: abort();
    }
}

static u32 seed;
static u32 below(u32 n)
{
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8) % n;
}
/* often the same moment, sometimes long enough for a thread to be overdue */
static u64 some_time(void) { return below(3) == 0 ? 0 : below(8) == 0 ? 15000 + below(3) * 500 : below(6) * 500; }

/* round: several threads often wait for the same moment */
static u64 later(void) { return (clock_us + some_time()) / 4000 * 4000 + 4000; }

static bool alive(const cz_thread_t *t) { return t->magic && t->state != T_DEAD; }

static void time_passes(u64 us)
{
    clock_us += us;
    if (clock_us >= armed || below(12) == 0) {       /* the interrupt; also early: a fiber sets the timer for itself (fiber.c) */
        armed = ~0ull;
        timer_fired();
    }
}

static void make_one(void)
{
    cz_thread_t *t = &th[below(THREADS)];
    if (t == current || alive(t))
        return;
    int prio = (int)below(4);
    if (prio == CZ_PRIO_REALTIME && below(3))
        prio = CZ_PRIO_LOW;
    *t = (cz_thread_t){ .magic = 1, .prio = prio, .base_prio = prio };
    new_thread(t);
}

/* What an interrupt or the running thread does for others */
static void somebody_wakes(void)
{
    cz_thread_t *t = &th[below(THREADS)];
    switch (below(5)) {
    case 0: wake_all(&wq[below(QUEUES)]); break;
    case 1: if (alive(t) && t != current) wake_aborted(t); break;
    case 2: make_one(); break;
    default: wake_one(&wq[below(QUEUES)]); break;
    }
}

static void next(void)
{
    cz_thread_t *t;
    for (int i = 0; i < THREADS; i++)
        if (alive(&th[i]) && th[i].state == T_BLOCKED && th[i].blocked_on && !th[i].blocked_on->owner) {
            printf("%s waits for a mutex that nobody has\n", name(&th[i]));
            exit(1);
        }
    while (!(t = next_thread())) {
        if (armed == ~0ull || below(3) == 0)
            somebody_wakes();
        else
            time_passes(armed > clock_us ? armed - clock_us + below(2) : 0);
    }
    if (t->state != T_READY) {
        printf("a thread that is not ready runs\n");
        exit(1);
    }
    current = t;
}

static void look(void)
{
    u64 n = 0;
    for (int i = 0; i < THREADS; i++)
        if (alive(&th[i])) {
            look_thread(&th[i], &th[i] == current);
            n++;
        }
    note('N', NULL, n);
    look_queues();
}

/* cz_mutex_lock() */
static void lock(cz_mutex_t *m)
{
    if (!mutex_try(m)) {
        mutex_wait(m);
        next();
    }
}
static int highest(void)
{
    for (int i = MUTEXES - 1; i >= 0; i--)
        if (mx[i].owner == current)
            return i;
    return -1;
}

static void chain(void)
{
    th[0].base_prio = CZ_PRIO_NORMAL;
    for (int i = 1; i < THREADS; i++) {
        th[i] = (cz_thread_t){ .magic = 1, .prio = CZ_PRIO_HIGH, .base_prio = CZ_PRIO_HIGH };
        new_thread(&th[i]);
        NOTE_TIME();
        if (somebody_else())
            make_ready(current);
        next();                              /* the new one: takes its own, waits for that of the one before */
        mutex_try(&mx[i]);
        if (i > 1)
            lock(&mx[i - 1]);
        else {
            block(&wq[0], NO_DEADLINE);
            next();
        }
        set_base(&th[i], CZ_PRIO_LOW);
    }
    set_base(&th[THREADS - 1], CZ_PRIO_HIGH);
    wake_one(&wq[0]);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);        /* a crash keeps what was before it */
    seed = (u32)atoi(argv[1]);
    int steps = argc > 2 ? atoi(argv[2]) : 0;
    th[0] = (cz_thread_t){ .magic = 1, .prio = CZ_PRIO_NORMAL, .base_prio = CZ_PRIO_NORMAL };
    runq_init(&th[0]);
    if (!steps)
        chain();
    look();
    while (steps--) {
        if (steps % 16 == 0)
            look();
        time_passes(some_time());
        if (current->hog && below(2)) {      /* gives the CPU away by itself */
            set_hog(false);
        }
        int top = highest();
        switch (below(22)) {
        case 0: case 1: case 2: case 3:
            expire_sleepers();
            if (somebody_else()) {
                make_ready(current);
                next();
            }
            break;
        case 4: case 5:
            block(&wq[below(QUEUES)], below(2) ? NO_DEADLINE : later());
            next();
            break;
        case 6: case 7:
            sleep_until(later());
            next();
            break;
        case 8:
            if (below(3))
                break;
            for (; top >= 0; top = highest())
                mutex_give(&mx[top]);
            note('x', NULL, 0);
            current->state = T_DEAD;
            next();
            break;
        case 9: {
            cz_thread_t *t = &th[below(THREADS)];
            if (alive(t))
                set_base(t, (int)below(4));
            break;
        }
        case 10: {
            LOOKED_AT(clock_us);
            bool r = somebody_better();
            printf("ask %llu %d\n", (unsigned long long)clock_us, r);
            break;
        }
        case 11:                             /* stopped at EL0 */
            if (!current->hog) {
                set_hog(true);
            }
            note('k', NULL, 0);
            make_ready(current);
            next();
            break;
        case 12: case 13: case 14:           /* always upwards: no deadlock */
            if (top < MUTEXES - 1) {
                set_hog(false);
                lock(&mx[top + 1 + (int)below((u32)(MUTEXES - 1 - top))]);
            }
            break;
        case 15:
            if (top >= 0)
                mutex_try(&mx[top]);
            else if (!mutex_try(&mx[1]))
                note('#', &mx[1].wq, 0);
            break;
        case 16: case 17: case 18:
            if (top >= 0)
                mutex_give(&mx[top]);
            break;
        default:
            somebody_wakes();
        }
    }
    return 0;
}
