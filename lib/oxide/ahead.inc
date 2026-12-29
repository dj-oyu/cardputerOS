/* Scripts of a page are parsed ahead of time on the worker cores (shell.c).  Parsing is about 70 % of the time to
 * compile and needs nothing of the engine: it makes a tree of a text.  Every file that has arrived (lib/web/load.c) and
 * is not in use yet goes to a worker, with a heap of its own in one block.  The engine's thread asks for the
 * tree when it gets to the script (web_ahead_take), turns it into code, and the block goes.  It parses itself what
 * nobody has begun, what does not match to the byte, and what went wrong here (errors too, so they are always told the
 * same way): the only thing that can happen is that it takes longer.
 *
 * A thread on core 0 looks after each worker while there is something to do.  The lists belong to core 0.  When somebody
 * else needs the core, an interrupt stops the parser in the middle (it is a fiber: cz_fiber_watch).  It goes on when a core
 * is free, or on core 0 once the engine waits for the tree; nobody finishes it if the page has gone.  The worker
 * calls no part of the kernel (cz/resident.h): the allocator below and the stack's limit are all that Rust asks for. */
#include <cz/fiber.h>
#include <cz/resident.h>
#include <setjmp.h>
#include "../../kernel/arch/arch.h"
#include "../web/load.h"
#include "../web/beside.h"

#define AHEAD_CORES  2                   /* of 3: one is left for drawing, or for somebody else's resident */
#define AHEAD_MIN    1024u               /* a shorter file is parsed in 2 ms */
#define AHEAD_STACK  (640u << 10)        /* with AHEAD_ROOM the same limit as on the page's thread (page.rs) */
#define AHEAD_ROOM   (512u << 10)
#define AHEAD_ALL    (128u << 20)         /* for all that wait to be used */
/* Minified code needs up to 31 bytes for each of its own, thousands of tiny functions 95 (685 files measured); the cache of
 * tokens is there in any case, and lists that grow need room for the old and the new one.  What the tree does not take
 * goes back. */
#define AHEAD_HEAP(n) ((1u << 20) + (n) * 40 + CZ_MIN((size_t)(n), (size_t)96 << 10) * 130)

struct ahead {
    struct ahead *next;
    cz_resident_t res;
    cz_fiber_t f;
    int refs, waiting;
    u32 stops, us;
    bool module, done;
    void *tree;                          /* NULL: do it yourself */
    size_t floor, size, n, nname;
    small_t small;
    void *heap;
    jmp_buf out;                         /* for a panic */
    cz_sem_t sem;
    u8 *src;
    char name[WEB_URL_MAX];
    u8 rest[] __attribute__((aligned(16)));
};

static struct {
    ahead_t *first, *last;
    ahead_t *taken;                      /* the engine is making code of it */
    ahead_t *on[AHEAD_CORES];            /* at work, on any core: whoever runs on its stack is it */
    uintptr_t stack[AHEAD_CORES];
    bool busy[AHEAD_CORES];              /* the thread */
    int threads;
    size_t all;
    u32 used, missed, waits, wait_us;    /* for the log */
    size_t used_n, missed_n;
} ahead;

extern void *cz_private_heap_init(void *, size_t);
extern size_t cz_private_peak(void *), cz_private_trim(void *);
extern void *cz_private_resize(void *, void *, size_t);
extern void *oxide_ahead(int module, const char *name, size_t nname, const u8 *src, size_t n);

static ahead_t *ahead_self(void)
{
    const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    for (int i = 0; i < AHEAD_CORES; i++)
        if (sp - ahead.stack[i] < AHEAD_STACK)
            return ahead.on[i];
    return NULL;
}
static size_t *ahead_floor(void)
{
    ahead_t *a = ahead_self();
    return a ? &a->floor : NULL;
}
static void ahead_panic(void)
{
    ahead_t *a = ahead_self();
    if (a)
        longjmp(a->out, 1);
}

/* ---- memory: on the worker, or of the tree in use on core 0 */
static void *ahead_alloc(ahead_t *a, size_t n)
{
    return n <= SMALL ? small_take(&a->small, n) : cz_private_resize(a->heap, NULL, n);
}
static void ahead_give(ahead_t *a, void *p, size_t n)
{
    if (n <= SMALL)
        small_give(&a->small, p, n);
    else
        cz_private_resize(a->heap, p, 0);
}
static bool ahead_has(const void *p)
{
    return ahead.taken && (uintptr_t)p - (uintptr_t)ahead.taken < ahead.taken->size;
}

/* ---- the parser, on a worker or on core 0 */
static void ahead_parse(void *arg)
{
    ahead_t *a = arg;
    if (!setjmp(a->out))
        a->tree = oxide_ahead(a->module, a->name, a->nname, a->src, a->n);
    else
        a->tree = NULL;                  /* Rust gave up, for want of memory most likely */
}
static int ahead_run(void *arg)
{
    cz_fiber_run(&((ahead_t *)arg)->f);
    return 0;
}
/* From an interrupt: does somebody need this core more? */
static bool ahead_others(cz_fiber_t *f)
{
    return cz_res_on_worker() ? cz_res_wanted(&CZ_CONTAINER_OF(f, ahead_t, f)->res) : cz_should_yield();
}
static void ahead_give_way(cz_fiber_t *f)
{
    if (!cz_res_on_worker()) {
        cz_yield();
        if (cz_group_room(&web_cores) <= 0)
            return;
    }
    cz_fiber_pause(f);
}

/* ---- on core 0 */
static void ahead_kick(void);
static void ahead_unref(ahead_t *a)
{
    if (--a->refs)
        return;
    ahead.all -= a->size;
    cz_free(a);
}
static void ahead_unlink(ahead_t *a)
{
    for (ahead_t **p = &ahead.first, *before = NULL; *p; before = *p, p = &(*p)->next)
        if (*p == a) {
            *p = a->next;
            if (ahead.last == a)
                ahead.last = before;
            ahead_unref(a);
            cz_group_wake();             /* ahead_called() */
            return;
        }
}

/* The next file, copied: the original may be used and freed while the worker reads. */
static ahead_t *ahead_next(void)
{
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    size_t limit = CZ_MIN((size_t)AHEAD_ALL, heap.free / 2), most = 0;
    if (ahead.all < limit)
        most = limit - ahead.all;
    if (most < sizeof(ahead_t) + AHEAD_HEAP(AHEAD_MIN) * 2)
        return NULL;                     /* web_ahead_done() goes on */
    web_arrived_t f;
    most -= sizeof(ahead_t) + (1u << 20);
    size_t longest = most / 171, big = (size_t)96 << 10;      /* AHEAD_HEAP the other way round, with the text */
    if (longest > big)
        longest = (most - big * 130) / 41;
    if (!web_load_arrived(&f, AHEAD_MIN, longest - 16))
        return NULL;
    size_t text = CZ_ALIGN_UP(f.n, (size_t)16), size = sizeof(ahead_t) + text + AHEAD_HEAP(f.n);
    ahead_t *a = cz_malloc(size);
    if (!a)
        return NULL;
    memset(a, 0, sizeof *a);
    a->refs = 2;                         /* the list, and who called */
    a->module = f.module;
    a->size = size;
    a->n = f.n;
    a->nname = strlen(f.name);
    memcpy(a->name, f.name, a->nname + 1);
    a->src = a->rest;
    memcpy(a->src, f.data, f.n);
    a->heap = a->small.heap = cz_private_heap_init(a->rest + text, size - sizeof(ahead_t) - text);
    cz_sem_init(&a->sem, 0);
    ahead.all += size;
    if (ahead.last)
        ahead.last->next = a;
    else
        ahead.first = a;
    ahead.last = a;
    return a;
}

/* It stands still; the engine waits for it, or nobody will ask for it any more. */
static bool ahead_called(void *arg)
{
    const ahead_t *a = arg;
    return a->waiting || a->refs == 1 || cz_proc_stopping();
}

/* Parses a.  False: there is no core. */
static bool ahead_work(ahead_t *a, int slot, u8 *stack)
{
    extern const u8 __engine_start[], __engine_end[];        /* linker.ld */
    cz_fiber_init(&a->f, stack, AHEAD_STACK, ahead_parse, a);
    if (!cz_fiber_watch(&a->f, __engine_start, __engine_end, ahead_others, ahead_give_way))
        return false;
    ahead.on[slot] = a;
    ahead.stack[slot] = (uintptr_t)stack;
    bool ran = false;
    while (!a->f.done) {
        if (!cz_res_start_in(&web_cores, &a->res, ahead_run, a)) {
            cz_res_status_t st = { 0 };
            while (st.state != CZ_RES_EXITED)
                cz_res_wait(&a->res, &st, -1);
            a->us += (u32)st.run_us;
            ran = true;
        } else if (!ran || (a->refs == 1 && !a->waiting) || cz_proc_stopping()) {
            break;
        } else if (a->waiting) {
            cz_fiber_run(&a->f);
        } else {
            cz_group_wait(&web_cores, ahead_called, a);
            continue;
        }
        a->stops += !a->f.done;
    }
    cz_fiber_unwatch(&a->f);
    ahead.stack[slot] = 0;
    ahead.on[slot] = NULL;
    if (!a->f.done)
        a->tree = NULL;
    return ran;
}

static void ahead_thread(void *arg)
{
    const int slot = (int)(uintptr_t)arg;
    u8 *stack = cz_memalign(16, AHEAD_STACK);
    for (ahead_t *a; stack && cz_group_room(&web_cores) > 0 && (a = ahead_next()) != NULL; ) {
        a->floor = (size_t)stack + AHEAD_STACK - AHEAD_ROOM;
        ahead_kick();                    /* the next one, if there is more to do */
        bool ran = ahead_work(a, slot, stack);
        if (ran && a->tree) {            /* shrinks where it is */
            size_t keep = (size_t)((u8 *)a->heap - (u8 *)a) + cz_private_trim(a->heap);
            if (keep < a->size && cz_realloc(a, keep) == a) {
                ahead.all -= a->size - keep;
                a->size = keep;
            }
        }
        if (ran)
            CZ_LOGD("web", "a worker parsed %zu KB%s: %u ms, %zu KB, %zu KB kept, stopped %u times", a->n >> 10, a->tree ? "" : " (in vain)", (unsigned)(a->us / 1000),
                    cz_private_peak(a->heap) >> 10, a->size >> 10, (unsigned)a->stops);
        a->done = true;
        for (int i = a->waiting; i; i--)
            cz_sem_post(&a->sem);
        ahead_unref(a);
        if (!ran)
            break;                       /* no core to be had: the next file that arrives tries again */
    }
    cz_free(stack);
    ahead.busy[slot] = false;
    ahead.threads--;
}
static void ahead_kick(void)
{
    if (ahead.threads == AHEAD_CORES || cz_group_room(&web_cores) <= 0 || !web_load_arrived(NULL, AHEAD_MIN, SIZE_MAX))
        return;
    int slot = 0;
    while (ahead.busy[slot])
        slot++;
    ahead.busy[slot] = true;
    ahead.threads++;
    if (!cz_thread_create("webparse", ahead_thread, (void *)(uintptr_t)slot, 16u << 10, CZ_PRIO_LOW)) {
        ahead.busy[slot] = false;
        ahead.threads--;
    }
}
void web_ahead_arrived(void) { ahead_kick(); }

/* The tree for this text, or NULL; then web_ahead_done(). */
void *web_ahead_take(int module, const char *name, size_t nname, const u8 *src, size_t n)
{
    ahead_t *a = ahead.first;
    while (a && (a->module != !!module || a->n != n || a->nname != nname || memcmp(a->name, name, nname) || memcmp(a->src, src, n)))
        a = a->next;
    if (!a) {
        if (n >= AHEAD_MIN)
            CZ_LOGD("web", "parsed here: %zu KB of %.*s, %zu MB wait, %d at work", n >> 10, (int)CZ_MIN(nname, (size_t)90), name, ahead.all >> 20, ahead.threads);
        ahead.missed++;
        ahead.missed_n += n;
        return NULL;
    }
    a->refs++;
    ahead_unlink(a);
    if (!a->done) {
        u64 t = cz_time_us();
        a->waiting++;
        cz_group_wake();
        while (!a->done)
            cz_sem_wait(&a->sem, -1);
        a->waiting--;
        ahead.waits++;
        ahead.wait_us += (u32)(cz_time_us() - t);
    }
    if (!a->tree) {
        ahead.missed++;
        ahead.missed_n += n;
        ahead_unref(a);
        ahead_kick();
        return NULL;
    }
    ahead.used++;
    ahead.used_n += n;
    ahead.taken = a;
    return a->tree;
}
void web_ahead_done(void)
{
    ahead_t *a = ahead.taken;
    ahead.taken = NULL;
    ahead_unref(a);
    ahead_kick();                        /* there may be room again */
}

/* Another page: nobody will ask for these. */
void web_ahead_page(void)
{
    if (ahead.used || ahead.missed)
        CZ_LOGI("web", "scripts: %u (%zu KB) parsed on other cores, %u ms waited for %u, %u (%zu KB) here", (unsigned)ahead.used, ahead.used_n >> 10,
                (unsigned)(ahead.wait_us / 1000), (unsigned)ahead.waits, (unsigned)ahead.missed, ahead.missed_n >> 10);
    ahead.used = ahead.missed = ahead.waits = ahead.wait_us = 0;
    ahead.used_n = ahead.missed_n = 0;
    while (ahead.first)
        ahead_unlink(ahead.first);
}
