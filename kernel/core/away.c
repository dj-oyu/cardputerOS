/* cz/away.h.  lib/web/beside.c does the same for a page's scripts, which also leave work for core 0 without waiting for it. */
#include <cz/away.h>
#ifdef CZ_POOL_RESIDENT
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/mmio.h>
#include <cz/smp.h>
#include <cz/uspace.h>
#include "../arch/arch.h"

#define LONG_US  300                     /* at home, without a call for so long: work */
#define SHORT_US 100                     /* on a worker: this was not worth it */
#define SHORTS   2                       /* so often in a row */

static cz_away_t *here[CZ_MAX_CORES];    /* what ran last there, for cz_breathe() */
static cz_away_t *of(cz_fiber_t *f) { return (cz_away_t *)((u8 *)f - offsetof(cz_away_t, f)); }
static void arrive(cz_away_t *a)
{
    here[cz_read_mpidr() & 3] = a;
    if (a->arrive)
        a->arrive(a);
}

static void rest(cz_away_t *a)
{
    if (a->rest)
        a->rest(a);
    else
        cz_yield();
    arrive(a);
}

/* On a worker: does somebody else need it?  At home: is there a core now? */
static void move(cz_away_t *a)
{
    if (cz_on_worker()) {
        if (cz_res_wanted(&a->r)) {
            a->stay = true;
            cz_fiber_pause(&a->f);
        }
        return;
    }
    if (a->here)
        return;
    const u64 now = cz_time_us();
    if (a->calls != a->seen) {
        a->seen = a->calls;
        a->since = now;
    } else if (now - a->since >= LONG_US) {
        a->since = now;
        if (cz_group_room(a->group) > 0) {
            a->stay = false;
            cz_fiber_pause(&a->f);
        }
    }
}

/* From an interrupt in its code. */
static bool wanted(cz_fiber_t *f)
{
    cz_away_t *a = of(f);
    return cz_on_worker() ? cz_res_wanted(&a->r) : !a->serving && cz_should_yield();
}
static void bent(cz_fiber_t *f)
{
    cz_away_t *a = of(f);
    if (cz_on_worker()) {                /* wanted() has said so, and that counts */
        a->stay = true;
        cz_fiber_pause(f);
        return;
    }
    rest(a);
    move(a);
}

void cz_away_look(cz_away_t *a)
{
    if (!cz_on_worker()) {
        if (a->serving)                  /* it is the thread that works for it */
            return;
        if (cz_should_yield())
            rest(a);
    }
    move(a);
}

static void serve(cz_away_t *a, void (*fn)(void *), void *arg)
{
    a->serving = true;
    fn(arg);
    a->serving = false;
    a->calls++;
}

void cz_away_call(cz_away_t *a, void (*fn)(void *), void *arg)
{
    if (!cz_on_worker()) {
        serve(a, fn, arg);
        if (cz_should_yield())           /* fn woke somebody: no interrupt will say so */
            rest(a);
        else
            arrive(a);
        return;
    }
    a->call_arg = arg;
    a->call = fn;
    cz_fiber_pause(&a->f);               /* and it goes on when that is done */
}

static int visit(void *arg)              /* on the worker */
{
    cz_away_t *a = arg;
    const u64 t = cz_time_us();
    arrive(a);
    cz_fiber_run(&a->f);
    here[cz_read_mpidr() & 3] = NULL;
    a->visit_us = (u32)(cz_time_us() - t);
    return 0;
}

static int until_back(cz_resident_t *r)
{
    cz__thread_far(true);
    const int result = cz_res_join(r, NULL);
    cz__thread_far(false);
    return result;
}

/* True: it was on a worker and is back. */
static bool travel(cz_away_t *a)
{
    if (a->here || a->stay || cz_res_start_in(a->group, &a->r, visit, a))
        return false;
    const int result = until_back(&a->r);
    if (result == -CZ_ECANCELED)      /* it never began */
        return false;
    a->trips++;
    a->shorts = a->visit_us < SHORT_US ? a->shorts + 1 : 0;
    if (a->shorts == SHORTS) {
        a->shorts = 0;
        a->stay = true;
    }
    return true;
}

static void begin(void *arg)
{
    cz_away_t *a = arg;
    a->rc = a->fn(a->arg);
}

int cz_away_run(cz_away_t *a, void *stack, size_t size, int (*fn)(void *), void *arg)
{
    a->fn = fn;
    a->arg = arg;
    a->stay = true;                      /* until it has computed for a while */
    cz_fiber_init(&a->f, stack, size, begin, a);
    const bool watched = a->from && cz_fiber_watch(&a->f, a->from, a->to, wanted, bent);
    while (!a->f.done) {
        if (a->call) {
            void (*call)(void *) = a->call;
            a->call = NULL;
            serve(a, call, a->call_arg);
        }
        if (!travel(a)) {
            a->since = cz_time_us();
            a->home++;
            arrive(a);
            cz_fiber_run(&a->f);
        }
    }
    here[0] = NULL;
    if (watched)
        cz_fiber_unwatch(&a->f);
    return a->rc;
}

void cz_breathe(void)
{
    cz_away_t *a = here[cz_read_mpidr() & 3];
    if (a && (uintptr_t)__builtin_frame_address(0) - (uintptr_t)a->f.stack < a->f.size)
        cz_away_look(a);
    else if (!cz_on_worker() && cz_should_yield())
        cz_yield();                      /* a plain thread, or another one of these ran since: it is found again then */
}

int cz_away(int (*fn)(void *), void *arg, size_t stack)
{
    static cz_group_t group = { .quota = 2 };
    cz__core0_only("cz_away()");
    u8 *m = cz_memalign(64, sizeof(cz_away_t) + 64 + stack);
    if (!m)
        return fn(arg);
    cz_away_t *a = (cz_away_t *)m;
    *a = (cz_away_t){ .group = &group };
    const int rc = cz_away_run(a, m + ((sizeof(cz_away_t) + 63) & ~63ul), stack, fn, arg);
    cz_free(m);
    return rc;
}

/* ---- threads at EL0 (cz/uspace.h) ----------------------------------------------- */
int cz__user_run_masked(cz_uctx_t *c);   /* uspace.c */
#define FIRST_LOOK_MS 1
#define NEXT_LOOK_MS  5                  /* no core was free */
#define TICK_US       5000               /* on a worker: does somebody else need it? */
#define TIMER_CTL(n) (CZ_LOCAL_BASE + 0x40u + 4u * (u32)(n))
#define MBOX_CLR(n)  (CZ_LOCAL_BASE + 0xC0u + 0x10u * (u32)(n))

/* The worker's interrupts are masked in the kernel and open at EL0: a mailbox (it is cancelled) or its timer brings it back. */
static int user_visit(void *arg)
{
    cz_user_trip_t *t = arg;
    const int core = (int)(cz_read_mpidr() & 3);
    t->why = CZ_UEXIT_IRQ;
    mmio_set32(TIMER_CTL(core), 1u << 3);
    for (;;) {
        mmio_write32(MBOX_CLR(core), ~0u);          /* items of others wait until this core is free, then it looks */
        CZ_DSB();                                   /* cleared before the flags are read */
        if (!cz_res_checkpoint(&t->r, false) || cz_res_wanted(&t->r))
            break;
        cz_timer_hw_set_deadline(cz_time_us() + TICK_US);
        t->why = cz__user_run_masked(t->c);
        if (t->why == CZ_UEXIT_SYNC || t->why == CZ_UEXIT_SERROR)
            break;
    }
    cz_timer_hw_set_deadline(~0ull);
    mmio_clr32(TIMER_CTL(core), 1u << 3);
    CZ_DSB();
    return 0;
}

static void tick(cz_timer_t *timer, void *arg) { ((cz_user_trip_t *)arg)->armed = false; }

int cz_user_go(cz_user_trip_t *t, cz_uctx_t *c, cz_group_t *g)
{
    const u64 now = cz_time_us();
    if (!t->since)                                  /* the first time, or after a call */
        t->since = now;
    if (!t->busy)
        t->busy = now;
    if (now - t->since >= LONG_US)
        t->keen = true;
    if (t->keen && !t->cancel && cz_group_room(g) > 0) {
        t->c = c;
        t->away = true;
        if (cz_res_start_in(g, &t->r, user_visit, t) == 0) {
            if (t->cancel)                          /* while the cores started */
                cz_res_signal(&t->r, CZ_RES_CANCEL);
            const int result = until_back(&t->r);
            t->away = false;
            t->trips++;
            if (result < 0 || t->why == CZ_UEXIT_IRQ || t->why == CZ_UEXIT_FIQ) {
                t->since = cz_time_us();            /* somebody else needs the core */
                t->keen = false;
                return CZ_UEXIT_IRQ;
            }
            return t->why;
        }
        t->away = false;
    }
    if (!t->armed) {
        t->armed = true;
        cz_timer_start(&t->tick, t->keen ? NEXT_LOOK_MS : FIRST_LOOK_MS, 0, tick, t);
    }
    return cz_user_run(c);
}

void cz_user_call(cz_user_trip_t *t, bool blocks, bool sleeps)
{
    const u64 us = cz_time_us() - t->since;
    if (us >= LONG_US) {
        t->keen = true;
        t->shorts = 0;
    } else if (us < SHORT_US && ++t->shorts >= SHORTS) {
        t->keen = false;
    }
    t->since = 0;
    if (blocks)
        t->busy = 0;
    if (sleeps && t->armed) {
        cz_timer_stop(&t->tick);
        t->armed = false;
    }
}

void cz_user_cancel(cz_user_trip_t *t)
{
    t->cancel = true;
    if (t->away)
        cz_res_signal(&t->r, CZ_RES_CANCEL);
}

bool cz_user_hog(const cz_user_trip_t *t, u32 ms) { return t->away && cz_time_us() - t->busy >= ms * 1000ull; }

void cz_user_end(cz_user_trip_t *t)
{
    cz_timer_stop(&t->tick);
    t->armed = false;
}
#else
#include <cz/kernel.h>
int cz_away(int (*fn)(void *), void *arg, size_t stack) { (void)stack; return fn(arg); }
void cz_breathe(void) { if (!cz_on_worker() && cz_should_yield()) cz_yield(); }
#endif
