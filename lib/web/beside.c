/* The scripts of a page on a core of their own.
 *
 * They are a fiber (cz/fiber.h) with a stack and a heap of their own (lib/oxide/shell.c).  A worker core runs it while it
 * computes; whatever it needs of the system core 0 does, on the thread `webjs`, which also looks for the next core.
 * side.c has the way between the two.  For a call the fiber leaves its core, so nobody waits on a core: one that rests
 * can parse a script, draw, or sleep.  If there is no core to be had, `webjs` runs the fiber itself, as it always was
 * before; it tries again soon.
 *
 * A call from another core costs two messages and two switches more than one from core 0, so only work is worth the way:
 * scripts that come back at once a few times stay here until they have computed for a while without a call.
 *
 * A single call into the engine can take seconds (a sort, a regular expression).  So an interrupt looks as well who waits, and
 * the scripts give way in the middle of it, on core 0 to its other threads (cz_fiber_watch).
 *
 * So everything that js.c, load.c, state.c and gl.c keep belongs to core 0, and they need no locks.  On the scripts'
 * side of the fence are the engine, its heap, `B.answer` between two calls, and what js.c says so of. */
#if defined(CZ_WEB) && defined(CZ_OXIDE_SHELL)
#include <cz/fiber.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/resident.h>
#include <cz/smp.h>
#include <string.h>
#include "beside.h"
#include "side.h"

#define LONG_US  300                     /* at home, without a call for so long: work */
#define SHORT_US 150                     /* on a worker: this was not worth it */
#define SHORTS   2                       /* so often in a row */

/* The scripts and those who parse for them (ahead.inc): and the renderer; of three workers one is left to everybody else. */
cz_group_t web_cores = { .quota = 2 };
uintptr_t web_side_stack;

static struct {
    side_t *q;
    cz_fiber_t f;
    cz_resident_t r;
    int (*entry)(void);
    int rc;
    cz_thread_t *thread;
    bool wanted;                         /* a core, by the setting */
    bool away;                           /* a worker has the fiber, or has not said yet that it is back */
    bool serving, calling;               /* core 0 does something for it; and it waits for that */
    bool stay;                           /* at home for now */
    u32 calls, seen;                     /* the calls so far, and when web_side_move() last looked */
    u64 since;                           /* at home: a call was seen, or there was no core */
    u32 visit_us, shorts;
    u32 trips, home;                     /* times that it went to a worker, and that it ran here */
} B;

/* ---- what side.c needs ---- */
void side_leave(side_t *q) { (void)q; cz_fiber_pause(&B.f); }
bool side_at_home(void) { return !cz_res_on_worker(); }
void side_kick(side_t *q) { (void)q; cz_res_checkpoint(&B.r, true); }

void side_do(side_t *q, const side_item_t *i, const u8 *s, const u8 *t)
{
    (void)q;
    B.serving = true;
    if (i->op == SIDE_CALL) {
        B.calling = true;
        i->fn(i->arg);
        B.calling = false;
        B.calls++;
    } else {
        web_js_posted(i->op, i->a, (const char *)s, i->sn, (const char *)t, i->tn);
    }
    B.serving = false;
}

/* ---- for the scripts ---- */
bool web_side_post(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn)
{
    return side_post(B.q, op, a, s, sn, t, tn);
}

void web_side_kick(void) { side_kick(B.q); }
void web_side_call(void (*fn)(void *), void *arg) { side_call(B.q, fn, arg); }

/* At home there is nobody to wait for and nothing in the queue (web_side_run() empties it first): what the scripts want is
 * done at once, without a copy.  Between the two, core 0 works for them. */
bool web_side_enter(void)
{
    if (cz_res_on_worker() || B.serving || !B.thread || cz_thread_self() != B.thread)
        return false;
    B.serving = B.calling = true;
    return true;
}
void web_side_leave(void)
{
    B.serving = B.calling = false;
    B.calls++;
}

bool web_side_scripts(void) { return cz_res_on_worker() || (B.thread && cz_thread_self() == B.thread && !B.serving); }

/* On the worker, now and then: does somebody wait for a core past the deadline?  Then the scripts go on at home. */
static void make_room(void)
{
    if (cz_res_wanted(&B.r)) {
        B.stay = true;
        cz_fiber_pause(&B.f);
    }
}

/* At home: is there a core now?  One that is free is wanted by nobody else: who waits for one gets it first. */
void web_side_move(void)
{
    if (cz_res_on_worker()) {
        make_room();
        return;
    }
    if (!B.wanted)
        return;
    const u64 now = cz_time_us();
    if (B.calls != B.seen) {
        B.seen = B.calls;
        B.since = now;
        return;
    }
    if (now - B.since < LONG_US)
        return;
    B.since = now;
    if (cz_group_room(&web_cores) > 0) {
        B.stay = false;
        cz_fiber_pause(&B.f);
    }
}

/* From an interrupt: should the scripts give way?  And then, in the engine's code: they do. */
static bool others(cz_fiber_t *f)
{
    (void)f;
    return cz_res_on_worker() ? cz_res_wanted(&B.r) : !B.serving && cz_should_yield();
}
static void give_way(cz_fiber_t *f)
{
    (void)f;
    if (cz_res_on_worker()) {            /* others() has said so, and that counts */
        B.stay = true;
        cz_fiber_pause(&B.f);
        return;
    }
    if (B.serving)
        return;
    web_js_yield();
    web_side_move();
}

/* ---- on core 0 ---- */
bool web_side_away(void) { return B.away && !B.calling; }

static int visit(void *arg)              /* on the worker */
{
    const u64 t = cz_time_us();
    cz_fiber_run(arg);
    B.visit_us = (u32)(cz_time_us() - t);
    return 0;
}

static void begin(void *arg)
{
    (void)arg;
    B.rc = B.entry();
}

/* True: the fiber was on a worker and is back. */
static bool travel(void)
{
    if (!B.wanted || B.stay || cz_res_start_in(&web_cores, &B.r, visit, &B.f))
        return false;
    B.away = true;
    cz_res_status_t st = { 0 };
    for (;;) {
        cz_res_wait(&B.r, &st, -1);
        if (st.state == CZ_RES_EXITED)
            break;
        side_drain(B.q);                 /* it goes on meanwhile */
    }
    B.away = false;
    B.trips++;
    B.shorts = B.visit_us < SHORT_US ? B.shorts + 1 : 0;
    if (B.shorts == SHORTS) {
        B.shorts = 0;
        B.stay = true;
    }
    return st.result != -CZ_ECANCELED;   /* else it never began */
}

int web_side_run(int (*entry)(void), bool wanted)
{
    u8 *stack = cz_memalign(16, WEB_SIDE_STACK);
    memset(&B, 0, sizeof B);
    B.q = cz_memalign(64, sizeof *B.q);
    B.entry = entry;
    B.rc = 1;
    B.wanted = wanted;
    B.thread = cz_thread_self();
    if (stack && B.q) {
        memset(B.q, 0, sizeof *B.q);
        web_side_stack = (uintptr_t)stack;
        cz_fiber_init(&B.f, stack, WEB_SIDE_STACK, begin, NULL);
        extern const u8 __engine_start[], __engine_end[];        /* linker.ld */
        cz_fiber_watch(&B.f, __engine_start, __engine_end, others, give_way);
        while (!B.f.done) {
            side_drain(B.q);             /* first, or it might find its answer missing and leave again */
            if (!travel()) {
                B.since = cz_time_us();
                B.home++;
                cz_fiber_run(&B.f);
            }
        }
        cz_fiber_unwatch(&B.f);
        side_drain(B.q);
        CZ_LOGI("web", "scripts ran %u times on a core of their own, %u times on core 0", (unsigned)B.trips, (unsigned)B.home);
    }
    web_side_stack = 0;
    cz_free(B.q);
    cz_free(stack);
    B.q = NULL;
    B.thread = NULL;
    return B.rc;
}
#endif
