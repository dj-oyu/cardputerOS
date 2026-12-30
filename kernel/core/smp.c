/* Cores 1-3 as compute workers (cz/smp.h).
 *
 * The kernel's locking is "mask the IRQs of core 0", so nothing of it may run
 * elsewhere but the heap, which has a lock of its own.  The workers therefore
 * only run items (cz_parallel_for(), cz_offload()) and residents (resident.c), and talk to core 0 through this file alone:
 *
 *   - They are started at the first use, not at boot: until then they sit in
 *     the firmware's WFE loop, and a system that never needs them boots and
 *     runs exactly as before.
 *   - Idle, a worker sleeps in WFI with everything masked; its local mailbox
 *     interrupt is its only wakeup source.  Core 0 rings that mailbox once per
 *     computation, and the last worker to finish rings core 0's, which wakes
 *     the caller.  Nobody polls.
 *   - Several computations at a time: their jobs are in a queue, and a free
 *     worker joins the one with the fewest cores.  cz_parallel_for() returns
 *     when no worker is in its job any more and none can join.
 *     formal/side/Jobs.lean has the rules of joining, waking and counting.
 *   - A worker that faults or panics stores the message, tells core 0 and
 *     stops; core 0 panics with it (screen, record, restart as always).  An
 *     item that never ends panics after HANG_S, as the guard does for core 0. */
#include <cz/kernel.h>
#include <cz/smp.h>
#include <cz/board.h>
#include <cz/mmio.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../arch/arch.h"
#include "../arch/smp_layout.h"
#include "smp_lend.h"

#define TAG        "smp"
#define HANG_S     10
#define START_US   20000            /* the workers answer within a few 100 us */
#define SPIN_TABLE 0xd8u            /* armstub8: spin_cpu0, 8 bytes per core */
#define MBOX_CTL(n) (CZ_LOCAL_BASE + 0x50u + 4u * (u32)(n))
#define MBOX_SET(n) (CZ_LOCAL_BASE + 0x80u + 0x10u * (u32)(n))   /* mailbox 0 */
#define MBOX_CLR(n) (CZ_LOCAL_BASE + 0xC0u + 0x10u * (u32)(n))
#define MSG_WORK   1u
#define MSG_DONE   1u
#define MSG_FAULT  2u
#define CANARY     0x5AFEC0DE5AFEC0DEull

_Static_assert(3 * SMP_STACK_STRIDE <= CZ_BOOT_STACK_OFF, "worker stacks overlap the init thread's");

extern u8 __stack_bottom[];
extern void cz__smp_entry(void);

u64 cz__smp_regs[8] CZ_ALIGNED(64); /* read by the workers before their MMU is on */

/* One computation, on the stack of the thread that waits for it. */
typedef struct job {
    int next CZ_ALIGNED(64);        /* atomic: the next item to take */
    cz_par_fn fn;
    void *arg;
    int n;
    int out;                        /* workers in it; changes under the lock */
    struct job *link;
} job_t;
static job_t *queue;                /* those that a worker may join; under the lock, like `ganged` and `mine` */
static u32 ganged;                  /* bit per worker that is in a job */

static struct worker {
    job_t *mine;                    /* given to this core and no other (cz_offload) */
    cz_par_fn fn;                   /* for the message of a panic */
    int  item;                      /* the one it is in, -1: none */
    u32  items, wakes;
    u64  busy_us;
} CZ_ALIGNED(64) w[CZ_MAX_CORES];   /* a cache line each */

static u32 online = 1;              /* atomic: bit per core that answered */
static bool started, stop;
static int limit = CZ_MAX_CORES;
static u32 jobs, solo;
static cz_waitq_t done_wq = CZ_WAITQ_INIT(done_wq);
static struct { int core; bool regs_ok; struct cz_regs regs; char msg[200]; } fault;
static int fault_taken;
static u32 pool_lock;                /* also resident.c's: who has which core */

static inline int core_id(void) { return (int)(cz_read_mpidr() & 3); }

/* ---- the lock ------------------------------------------------------------------- */
static void mbox_isr(int irq, void *arg);

cz_irqflags_t cz__spin_lock(u32 *word)
{
    cz_irqflags_t f = cz__irq_save_worker();
    for (u32 n = 1; __atomic_exchange_n(word, 1, __ATOMIC_ACQUIRE); n++) {
        if (n % 1024 || core_id())
            continue;
        if (__atomic_load_n(&stop, __ATOMIC_RELAXED))
            break;                          /* a panic: whoever has it may never give it back */
        if (__atomic_load_n(&fault_taken, __ATOMIC_ACQUIRE) && mmio_read32(MBOX_CLR(0)) & MSG_FAULT)
            mbox_isr(0, NULL);              /* does not return */
    }
    return f;
}

void cz__spin_unlock(u32 *word, cz_irqflags_t f)
{
    __atomic_store_n(word, 0, __ATOMIC_RELEASE);
    cz_irq_restore(f);
}

cz_irqflags_t cz__smp_lock(void) { return cz__spin_lock(&pool_lock); }
void cz__smp_unlock(cz_irqflags_t f) { cz__spin_unlock(&pool_lock, f); }
bool cz__smp_ganged(int core) { return ganged & (1u << core); }

/* ---- on the workers ----------------------------------------------------------- */
static void run_items(struct worker *me, job_t *j, int core)
{
    int i;
    while (!__atomic_load_n(&stop, __ATOMIC_RELAXED) && !(core && j->n > 1 && cz__smp_lent_pending(core)) &&
           (i = __atomic_fetch_add(&j->next, 1, __ATOMIC_ACQ_REL)) < j->n) {
        u64 t0 = cz_time_us();
        me->fn = j->fn;
        me->item = i;
        j->fn(j->arg, i, core);
        me->item = -1;
        me->items++;
        me->busy_us += cz_time_us() - t0;
        if (core == 0)
            cz_yield();
    }
}

/* Free workers that answered; the others compute, or are about to.  Under the lock. */
static u32 idle(void)
{
    u32 m = __atomic_load_n(&online, __ATOMIC_RELAXED) & ~ganged & ~1u;
    for (int c = 1; c < CZ_MAX_CORES; c++)
        if (cz__smp_lent_core(c))
            m &= ~(1u << c);
    return m;
}

/* How many more workers may compute; under the lock.  One can be lent already and still be in an item: it counts once
 * (formal/side/Jobs.lean, bad_twice). */
static int room(void) { return limit - __builtin_popcount(online) + __builtin_popcount(idle()); }

/* Wakes n of the free ones, who look at the queue.  Under the lock. */
static void ring(int n)
{
    CZ_DSB();                               /* before the mailbox writes */
    for (u32 m = idle(); m && n > 0; m &= m - 1, n--)
        mmio_write32(MBOX_SET(__builtin_ctz(m)), MSG_WORK);
}

/* What a free worker does next: the job with the fewest cores.  Under the lock. */
static job_t *pick(int core)
{
    job_t *j = w[core].mine;
    w[core].mine = NULL;
    if (j || cz__smp_lent_core(core) || room() <= 0)
        return j;
    for (job_t *q = queue; q; q = q->link)
        if (__atomic_load_n(&q->next, __ATOMIC_RELAXED) < q->n && (!j || q->out < j->out))
            j = q;
    return j;
}

static void gang(int core)
{
    for (;;) {
        cz_irqflags_t f = cz__smp_lock();
        job_t *j = pick(core);
        if (j && !(ganged & (1u << core))) {            /* else cz_offload() has counted it */
            j->out++;
            ganged |= 1u << core;
        }
        cz__smp_unlock(f);
        if (!j)
            return;
        run_items(&w[core], j, core);
        f = cz__smp_lock();
        ganged &= ~(1u << core);
        const bool last = --j->out == 0;    /* j may be gone after the unlock */
        cz__smp_unlock(f);
        if (last) {
            CZ_DSB();
            mmio_write32(MBOX_SET(0), MSG_DONE);
        }
    }
}

CZ_NORETURN void cz__smp_worker(int core)
{
    struct worker *me = &w[core];
    mmio_write32(MBOX_CLR(core), 0xFFFFFFFFu);
    mmio_write32(MBOX_CTL(core), 1);        /* mailbox 0 -> IRQ, which stays masked: it only ends WFI */
    CZ_DSB();
    __atomic_fetch_or(&online, 1u << core, __ATOMIC_RELEASE);
    for (;;) {
        __asm__ volatile("dsb sy\n wfi" ::: "memory");
        me->wakes++;
        u32 m = mmio_read32(MBOX_CLR(core));
        if (!m)
            continue;
        mmio_write32(MBOX_CLR(core), m);
        CZ_DSB();                           /* cleared, and the job is read after the message */
        if (m & MSG_WORK)
            gang(core);
        if (cz__smp_lent(core, m))
            gang(core);                     /* others may have waited for a core meanwhile */
    }
}

/* cz_panic() and CPU exceptions on a worker: core 0 does the rest. */
static CZ_NORETURN void worker_stop(int core)
{
    fault.core = core;
    CZ_DSB();
    mmio_write32(MBOX_SET(0), MSG_FAULT);
    for (;;)
        __asm__ volatile("dsb sy\n wfi" ::: "memory");
}

static void take_fault(void)                /* the first one counts */
{
    if (__atomic_exchange_n(&fault_taken, 1, __ATOMIC_ACQ_REL))
        for (;;)
            __asm__ volatile("wfi");
}

void cz__smp_panic(const char *fmt, va_list ap)
{
    int core = core_id();
    if (!core)
        return;
    take_fault();
    vsnprintf(fault.msg, sizeof(fault.msg), fmt, ap);
    worker_stop(core);
}

void cz__smp_fault(const struct cz_regs *r, const char *what)
{
    int core = core_id();
    if (!core)
        return;
    take_fault();
    fault.regs = *r;
    fault.regs_ok = true;
    snprintf(fault.msg, sizeof(fault.msg), "CPU exception %s at PC=%llx FAR=%llx", what,
             (unsigned long long)r->elr, (unsigned long long)r->far);
    worker_stop(core);
}

bool cz_on_worker(void) { return core_id() != 0; }

void cz__core0_only(const char *what)
{
    if (CZ_UNLIKELY(core_id() != 0))
        cz_panic("%s on a worker core", what);
}

/* ---- on core 0 ------------------------------------------------------------------ */
static void mbox_isr(int irq, void *arg)
{
    u32 m = mmio_read32(MBOX_CLR(0));
    mmio_write32(MBOX_CLR(0), m);
    CZ_DSB();
    if (m & MSG_FAULT) {
        if (fault.regs_ok) {
            cz_printk("\n\n*** core %d: %s ***\n", fault.core, fault.msg);
            cz_dump_regs(&fault.regs);
        }
        cz_panic("core %d: %s (item %d of %p)", fault.core, fault.msg, w[fault.core].item, (void *)w[fault.core].fn);
    }
    if (m & MSG_DONE)
        cz_waitq_wake_all(&done_wq);
    cz__smp_lent_isr(m);
}

/* No new items: the caller is panicking. */
void cz__smp_stop(void) { __atomic_store_n(&stop, true, __ATOMIC_RELAXED); }

static u64 *canary(int core) { return (u64 *)(__stack_bottom + (core - 1) * SMP_STACK_STRIDE); }

static void start_workers(void)
{
    started = true;
    __asm__ volatile("mrs %0, mair_el1" : "=r"(cz__smp_regs[0]));
    __asm__ volatile("mrs %0, tcr_el1" : "=r"(cz__smp_regs[1]));
    cz__smp_regs[2] = (u64)(uintptr_t)cz_mmu_kernel_l1();
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(cz__smp_regs[3]));
    cz_dcache_clean(cz__smp_regs, sizeof(cz__smp_regs));
    for (int c = 0; c < CZ_MAX_CORES; c++) {
        w[c].item = -1;
        if (c)
            *canary(c) = CANARY;
    }
    if (cz_irq_register(CZ_IRQ_LOCAL_MBOX0, mbox_isr, NULL) < 0)
        return;
    u64 t0 = cz_time_us();
    cz_mmu_release_cores(SPIN_TABLE, (u64)(uintptr_t)cz__smp_entry);
    while (__atomic_load_n(&online, __ATOMIC_ACQUIRE) != (1u << CZ_MAX_CORES) - 1 && cz_time_us() - t0 < START_US)
        cz_sleep_us(50);
    u32 on = __atomic_load_n(&online, __ATOMIC_ACQUIRE);
    if (on == (1u << CZ_MAX_CORES) - 1)
        CZ_LOGI(TAG, "cores 1-3 started in %llu us", (unsigned long long)(cz_time_us() - t0));
    else
        CZ_LOGW(TAG, "only cores %x answered", on);
}

int cz_smp_cores(void)
{
    return started ? CZ_MIN(limit, __builtin_popcount(__atomic_load_n(&online, __ATOMIC_ACQUIRE))) : limit;
}

void cz_smp_set_limit(int cores)
{
    limit = CZ_CLAMP(cores, 1, CZ_MAX_CORES);
    cz__smp_lend_limit(limit - 1);          /* those who wait for a core of their own come first */
    cz_irqflags_t f = cz__smp_lock();
    if (queue)
        ring(room());
    cz__smp_unlock(f);
}

void cz__smp_start(void)
{
    if (!started)
        start_workers();
}

static void check_stacks(void)
{
    for (int c = 1; c < CZ_MAX_CORES; c++)
        if (CZ_UNLIKELY(*canary(c) != CANARY))
            cz_panic("stack overflow on core %d in %p", c, (void *)w[c].fn);
}

/* Until no worker is in it.  Counted in waits of 1 s: a suspended emulator is no hang. */
static void join(job_t *j)
{
    for (int s = 0; cz_wait_event(&done_wq, __atomic_load_n(&j->out, __ATOMIC_ACQUIRE) == 0, 1000) != 0;) {
        if (++s < HANG_S)
            continue;
        for (int c = 1; c < CZ_MAX_CORES; c++)
            if (w[c].item >= 0 && w[c].fn == j->fn)
                cz_panic("core %d hung: item %d of %p for %d s", c, w[c].item, (void *)j->fn, HANG_S);
        cz_panic("a worker core does not answer (%d in %p)", j->out, (void *)j->fn);
    }
    /* the last one gives the lock back after `out`: until then j is in use */
    cz__smp_unlock(cz__smp_lock());
    check_stacks();
}

void cz_parallel_for(int n, cz_par_fn fn, void *arg)
{
    cz__core0_only("cz_parallel_for()");
    if (n <= 0)
        return;
    job_t j = { .fn = fn, .arg = arg, .n = n };
    if (n == 1 || limit < 2) {
        solo++;
        run_items(&w[0], &j, 0);
        return;
    }
    cz__smp_start();
    cz_irqflags_t f = cz__smp_lock();
    job_t **p = &queue;
    while (*p)
        p = &(*p)->link;
    *p = &j;
    ring(CZ_MIN(room(), n - 1));
    cz__smp_unlock(f);
    const u32 before = w[0].items;
    run_items(&w[0], &j, 0);
    f = cz__smp_lock();
    for (p = &queue; *p != &j; p = &(*p)->link)
        ;
    *p = j.link;
    cz__smp_unlock(f);
    w[0].items - before == (u32)n ? solo++ : jobs++;
    join(&j);
}

typedef struct { void (*fn)(void *); void *arg; } offload_t;
static void offload_item(void *arg, int i, int core) { ((offload_t *)arg)->fn(((offload_t *)arg)->arg); }

bool cz_offload(void (*fn)(void *), void *arg)
{
    cz__core0_only("cz_offload()");
    offload_t o = { fn, arg };
    job_t j = { .fn = offload_item, .arg = &o, .n = 1 };
    int core = 0;
    if (limit > 1) {
        cz__smp_start();
        cz_irqflags_t f = cz__smp_lock();
        const u32 free = idle();
        if (free && room() > 0) {
            core = 31 - __builtin_clz(free);
            j.out = 1;
            ganged |= 1u << core;
            w[core].mine = &j;
            CZ_DSB();
            mmio_write32(MBOX_SET(core), MSG_WORK);
        }
        cz__smp_unlock(f);
    }
    if (!core) {
        fn(arg);
        return false;
    }
    jobs++;
    join(&j);
    return true;
}

int cz__smp_online(void) { return __builtin_popcount(__atomic_load_n(&online, __ATOMIC_ACQUIRE)); }

void cz_smp_stats(cz_smp_stats_t *o)
{
    memset(o, 0, sizeof(*o));
    o->online = cz__smp_online();
    o->limit = limit;
    o->jobs = jobs;
    o->solo = solo;
    for (int c = 0; c < CZ_MAX_CORES; c++) {
        o->items[c] = w[c].items;
        o->wakes[c] = w[c].wakes;
        o->busy_us[c] = w[c].busy_us;
    }
    cz__smp_lent_busy(o->busy_us);
}

/* ---- shell: cores ----------------------------------------------------------------- */
#define B_ITEMS 64
#define B_SIZE  (64 * 1024)
typedef struct { const u8 *src; u8 *dst; u32 sum[B_ITEMS]; } bench_t;

/* integer work that stays in the registers and the L1 cache */
static void bench_compute(void *arg, int i, int core)
{
    bench_t *b = arg;
    u32 h = 2166136261u + (u32)i;
    for (int r = 0; r < 24; r++)
        for (int k = 0; k < 8192; k++)
            h = (h ^ b->src[k]) * 16777619u;
    b->sum[i] = h;
}

static void bench_copy(void *arg, int i, int core)
{
    bench_t *b = arg;
    memcpy(b->dst + i * B_SIZE, b->src + i * B_SIZE, B_SIZE);
}

static void bench_nothing(void *arg, int i, int core) {}

static int bench(cz_tty_t *t)
{
    bench_t *b = cz_calloc(1, sizeof(*b));
    u8 *src = cz_memalign(64, B_ITEMS * B_SIZE), *dst = cz_memalign(64, B_ITEMS * B_SIZE);
    int rc = 1, was = limit;
    if (!b || !src || !dst)
        goto out;
    for (u32 i = 0; i < B_ITEMS * B_SIZE; i++)
        src[i] = (u8)(i * 7 + (i >> 9));
    b->src = src;
    b->dst = dst;
    rc = 0;
    static u32 ref[B_ITEMS];
    u64 one[2] = { 1, 1 };
    cz_tty_printf(t, "cores  compute          copy 4 MiB       hand-over  result\n");
    for (int c = 1; c <= was && !rc; c++) {
        cz_smp_set_limit(c);
        cz_parallel_for(B_ITEMS, bench_nothing, NULL);          /* starts the cores */
        u64 us[3];
        memset(b->sum, 0, sizeof(b->sum));
        memset(dst, 0, B_ITEMS * B_SIZE);
        u64 t0 = cz_time_us();
        cz_parallel_for(B_ITEMS, bench_compute, b);
        us[0] = CZ_MAX(cz_time_us() - t0, 1ull);
        t0 = cz_time_us();
        for (int r = 0; r < 8; r++)
            cz_parallel_for(B_ITEMS, bench_copy, b);
        us[1] = CZ_MAX((cz_time_us() - t0) / 8, 1ull);
        t0 = cz_time_us();
        for (int r = 0; r < 200; r++)
            cz_parallel_for(c, bench_nothing, NULL);
        us[2] = (cz_time_us() - t0) * 10 / 200;
        if (c == 1) {
            memcpy(ref, b->sum, sizeof(ref));
            one[0] = us[0];
            one[1] = us[1];
        }
        bool ok = !memcmp(ref, b->sum, sizeof(ref)) && !memcmp(src, dst, B_ITEMS * B_SIZE);
        cz_tty_printf(t, "%d  %8llu us %llu.%02llux %8llu us %llu.%02llux %5llu.%llu us  %s\n", c,
                      (unsigned long long)us[0], (unsigned long long)(one[0] / us[0]),
                      (unsigned long long)(one[0] * 100 / us[0] % 100), (unsigned long long)us[1],
                      (unsigned long long)(one[1] / us[1]), (unsigned long long)(one[1] * 100 / us[1] % 100),
                      (unsigned long long)(us[2] / 10), (unsigned long long)(us[2] % 10), ok ? "ok" : "WRONG");
        rc = !ok;
        if (cz_shell_interrupted(t))
            rc = 130;
    }
    cz_smp_set_limit(was);
out:
    cz_free(b);
    cz_free(src);
    cz_free(dst);
    return rc;
}

/* All allowed cores busy for a while (to measure current and temperature). */
static int load(cz_tty_t *t, int cores, int secs)
{
    bench_t *b = cz_calloc(1, sizeof(*b));
    u8 *src = cz_calloc(1, 8192);
    int rc = 0, was = limit;
    if (b && src) {
        b->src = src;
        u64 t0 = cz_time_us(), n = 0;
        while (!rc && cz_time_us() - t0 < (u64)secs * 1000000u) {
            cz_smp_set_limit(CZ_MIN(cores, was));
            cz_parallel_for(B_ITEMS, bench_compute, b);
            cz_smp_set_limit(was);
            n += B_ITEMS;
            if (cz_shell_interrupted(t))
                rc = 130;
        }
        cz_tty_printf(t, "%d cores, %d s: %llu items/s\n", CZ_MIN(cores, was), secs,
                      (unsigned long long)(n * 1000000u / CZ_MAX(cz_time_us() - t0, 1ull)));
    }
    cz_free(b);
    cz_free(src);
    return rc;
}

static void test_item(void *arg, int i, int core)
{
    const char *what = arg;
    if (!core) {                            /* leave the rest to a worker */
        cz_delay_ms(2);
        return;
    }
    if (*what == 'f')
        *(volatile u32 *)(uintptr_t)(16 + 4 * core) = 1;
    else if (*what == 'm') {                /* it stops in the heap, with the lock */
        void *p = cz_malloc(16);
        cz_free(p);
        cz_free(p);
    }
    else if (*what == 'y')
        cz_yield();
    else
        for (;;)
            __asm__ volatile("nop");
}

static int cmd_cores(cz_tty_t *t, int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "bench"))
        return bench(t);
    if (!strcmp(c, "load") && argc > 2)
        return load(t, CZ_CLAMP(atoi(argv[2]), 1, CZ_MAX_CORES), argc > 3 ? CZ_CLAMP(atoi(argv[3]), 1, 600) : 10);
    if (!strcmp(c, "test") && argc > 2 && strchr("fmyh", argv[2][0])) {
        cz_parallel_for(64, test_item, argv[2]);
        cz_tty_printf(t, "no panic: no worker core took part\n");
        return 1;
    }
#ifdef CZ_POOL_RESIDENT
    cz_res_waits_t v;
    const bool reset = !strcmp(c, "reset");
    cz__smp_lend_waits(&v, reset);
    if (reset)
        return 0;
#endif
    if (*c) {
        cz_tty_printf(t, "usage: cores [reset | bench | load CORES [SECONDS] | test fault|memory|yield|hang (panics)]\n");
        return 2;
    }
    cz_smp_stats_t s;
    cz_smp_stats(&s);
    cz_tty_printf(t, "workers   %s, limit %d of %d cores\n",
                  s.online > 1 ? "started" : started ? "did not answer" : "not started (no use yet)", s.limit,
                  CZ_MAX_CORES);
    cz_tty_printf(t, "jobs      %u shared, %u by the caller alone\n", s.jobs, s.solo);
    for (int i = 0; i < CZ_MAX_CORES; i++)
        cz_tty_printf(t, "core %d    %u items, %llu ms busy, %u wakeups\n", i, s.items[i],
                      (unsigned long long)(s.busy_us[i] / 1000), s.wakes[i]);
#ifdef CZ_POOL_RESIDENT
    cz_tty_printf(t, "waits     %u of %u starts, %u us at most, %u us past the deadline\n", v.waited, v.starts, v.longest, v.late);
    cz_tty_printf(t, "pages     had a core for %u us between two looks at who waits, %u us without any (parsing, short visits)\n", v.look, v.blind);
#endif
    return 0;
}
CZ_SHELL_CMD(cores, "cores [reset | bench | load CORES [S]] - worker cores 1-3: state, waits, speed, load", cmd_cores);
