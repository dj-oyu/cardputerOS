/* Cores 1-3 as compute workers (cz/smp.h).
 *
 * The kernel's locking is "mask the IRQs of core 0", so nothing of it may run
 * elsewhere.  The workers therefore only ever run the items of a
 * cz_parallel_for(), and talk to core 0 through this file alone:
 *
 *   - They are started at the first use, not at boot: until then they sit in
 *     the firmware's WFE loop, and a system that never needs them boots and
 *     runs exactly as before.
 *   - Idle, a worker sleeps in WFI with everything masked; its local mailbox
 *     interrupt is its only wakeup source.  Core 0 rings that mailbox once per
 *     computation, and the last worker to finish rings core 0's, which wakes
 *     the caller.  Nobody polls.
 *   - One computation at a time.  Every worker that was rung reports back
 *     before cz_parallel_for() returns, so `job` is never reused under a
 *     worker that woke up late.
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

static struct {
    cz_par_fn fn;
    void *arg;
    int n;
    int next;                       /* atomic: the next item to take */
    int out;                        /* atomic: workers that have not reported back */
} job CZ_ALIGNED(64);

static struct worker {
    int  item;                      /* the one it is in, -1: none */
    u32  items, wakes;
    u64  busy_us;
} CZ_ALIGNED(64) w[CZ_MAX_CORES];   /* a cache line each */

static u32 online = 1;              /* atomic: bit per core that answered */
static bool started, busy, stop;
static int limit = CZ_MAX_CORES;
static u32 jobs, solo;
static cz_waitq_t done_wq = CZ_WAITQ_INIT(done_wq);
static struct { int core; bool regs_ok; struct cz_regs regs; char msg[200]; } fault;
static int fault_taken;

static inline int core_id(void) { return (int)(cz_read_mpidr() & 3); }

/* ---- on the workers ----------------------------------------------------------- */
static void run_items(struct worker *me, int core)
{
    int i;
    while (!__atomic_load_n(&stop, __ATOMIC_RELAXED) &&
           (i = __atomic_fetch_add(&job.next, 1, __ATOMIC_ACQ_REL)) < job.n) {
        u64 t0 = cz_time_us();
        me->item = i;
        job.fn(job.arg, i, core);
        me->item = -1;
        me->items++;
        me->busy_us += cz_time_us() - t0;
        if (core == 0)
            cz_yield();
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
        if (!(m & MSG_WORK))
            goto lent;
        run_items(me, core);
        if (__atomic_sub_fetch(&job.out, 1, __ATOMIC_ACQ_REL) == 0) {
            CZ_DSB();
            mmio_write32(MBOX_SET(0), MSG_DONE);
        }
lent:
        cz__smp_lent(core, m);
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
        cz_panic("core %d: %s (item %d of %p)", fault.core, fault.msg, w[fault.core].item, (void *)job.fn);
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
    cz__smp_lend_limit(limit - 1);
}

void cz__smp_start(void)
{
    if (!started)
        start_workers();
}

void cz_parallel_for(int n, cz_par_fn fn, void *arg)
{
    cz__core0_only("cz_parallel_for()");
    if (n <= 0)
        return;
    if (n == 1 || limit < 2 || busy) {
        solo++;
        for (int i = 0; i < n; i++) {
            fn(arg, i, 0);
            cz_yield();
        }
        return;
    }
    busy = true;                            /* cooperative: no other thread since the check */
    cz__smp_start();
    u32 on = __atomic_load_n(&online, __ATOMIC_ACQUIRE);
    int want = CZ_MIN(limit, n) - 1, rung[CZ_MAX_CORES], k = 0;
    const cz_irqflags_t f = cz__smp_lend_lock();
    cz__smp_lend_adjust(&on, &want, limit);
    for (int c = 1; c < CZ_MAX_CORES && k < want; c++)
        if (on & (1u << c))
            rung[k++] = c;
    job.fn = fn;
    job.arg = arg;
    job.n = n;
    job.next = 0;
    job.out = k;
    CZ_DSB();                               /* before the mailbox writes */
    for (int i = 0; i < k; i++)
        mmio_write32(MBOX_SET(rung[i]), MSG_WORK);
    cz__smp_lend_unlock(f);
    k ? jobs++ : solo++;
    run_items(&w[0], 0);
    /* counted in waits of 1 s: a suspended emulator is no hang */
    for (int s = 0; cz_wait_event(&done_wq, __atomic_load_n(&job.out, __ATOMIC_ACQUIRE) == 0, 1000) != 0;) {
        if (++s < HANG_S)
            continue;
        for (int c = 1; c < CZ_MAX_CORES; c++)
            if (w[c].item >= 0)
                cz_panic("core %d hung: item %d of %p for %d s", c, w[c].item, (void *)fn, HANG_S);
        cz_panic("a worker core does not answer (%d of %d)", job.out, k);
    }
    for (int i = 0; i < k; i++)
        if (CZ_UNLIKELY(*canary(rung[i]) != CANARY))
            cz_panic("stack overflow on core %d in %p", rung[i], (void *)fn);
    busy = false;
}

void cz_smp_stats(cz_smp_stats_t *o)
{
    memset(o, 0, sizeof(*o));
    o->online = __builtin_popcount(__atomic_load_n(&online, __ATOMIC_ACQUIRE));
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
    else if (*what == 'm')
        cz_free(cz_malloc(16));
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
        cz_tty_printf(t, "usage: cores [reset | bench | load CORES [SECONDS] | test fault|malloc|yield|hang (panics)]\n");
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
