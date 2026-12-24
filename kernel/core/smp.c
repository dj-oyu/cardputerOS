/* Cores 1-3: start, sleep, notification and faults.  The work they do is
 * pool.c's; nothing else in the kernel runs there.
 *
 * Start: the firmware's armstub8 (and QEMU's copy of it) keeps each core in a
 * WFE loop that reads a "spin table" entry in page 0 (0xd8 + 8 * core).  We
 * store the address of cz_secondary_start (boot.S) there and send an event.
 * boot.S drops to EL1, takes over core 0's translation tables and caches, and
 * calls cz_smp_main.  A started core never goes back to the firmware loop.
 *
 * Notification: mailbox 0 of each core in the BCM2836 local peripherals.  A
 * pending mailbox ends WFI even with IRQs masked. Only resident jobs
 * unmask worker IRQs while running. Core 0 gets a
 * normal interrupt (CZ_IRQ_LOCAL_MBOX0).
 *
 * Faults: any exception on a worker stores its registers and notifies core 0,
 * which panics: a worker must not touch the console or the display. */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/mmio.h>
#include <cz/pool.h>
#include "../arch/arch.h"
#include "smp_priv.h"

#define MBOX_CTL(core)   (CZ_LOCAL_BASE + 0x50 + 4u * (u32)(core))   /* bit 0: mailbox 0 -> IRQ */
#define MBOX_SET(core)   (CZ_LOCAL_BASE + 0x80 + 16u * (u32)(core))
#define MBOX_CLR(core)   (CZ_LOCAL_BASE + 0xC0 + 16u * (u32)(core))  /* read, write 1 to clear */
#define START_TIMEOUT_MS 100
#define STACK_MAGIC      0x5AFEC0DE5AFEC0DEull

extern u8 __stack_bottom[];
extern void cz_secondary_start(void);

/* Read by boot.S with the MMU off: own cache line, cleaned to RAM. */
struct cz_smp_boot cz_smp_boot CZ_ALIGNED(64);

static u32 lock_word CZ_ALIGNED(64);
static cz_waitq_t waitq = CZ_WAITQ_INIT(waitq);
static u32 online = 1;                          /* written with the lock held */
static u32 fault_core;
static struct cz_regs fault_regs;

/* Store v if *p is 0.  Returns the old value.  Acquire; arms the monitor, so
 * a WFE after a failure ends when the owner writes *p. */
static u32 claim(u32 *p, u32 v)
{
    u32 old, fail;
    __asm__ volatile(
        "1: ldaxr %w0, [%2]\n"
        "   cbnz  %w0, 2f\n"
        "   stxr  %w1, %w3, [%2]\n"
        "   cbnz  %w1, 1b\n"
        "2:"
        : "=&r"(old), "=&r"(fail) : "r"(p), "r"(v) : "memory");
    return old;
}

static void check_fault(void)                   /* core 0 */
{
    u32 c = *(volatile u32 *)&fault_core;
    if (CZ_UNLIKELY(c))
        cz_exception_fatal_core(&fault_regs, (int)c);
}

u64 cz_smp_lock(void)
{
    u64 f;
    __asm__ volatile("mrs %0, daif\n msr daifset, #3" : "=r"(f) :: "memory");
    while (claim(&lock_word, 1)) {
        __asm__ volatile("wfe");
        /* a worker that faults inside succs() never releases the lock */
        if (!cz_core_id())
            check_fault();
    }
    return f;
}

void cz_smp_unlock(u64 flags)
{
    __asm__ volatile("stlr wzr, [%0]\n msr daif, %1" :: "r"(&lock_word), "r"(flags) : "memory");
}

void cz_smp_notify(int core)
{
    __asm__ volatile("dsb ish" ::: "memory");
    mmio_write32(MBOX_SET(core), 1);
}

int cz_pool_core(void) { return (int)cz_core_id(); }

/* ---- workers -------------------------------------------------------------- */
static u8 *stack_base(int core) { return __stack_bottom + (size_t)(core - 1) * CZ_WORKER_STACK_SIZE; }

void cz_smp_idle(int core)
{
    while (!mmio_read32(MBOX_CLR(core)))
        __asm__ volatile("dsb sy\n wfi" ::: "memory");
    mmio_write32(MBOX_CLR(core), ~0u);
    __asm__ volatile("dsb sy" ::: "memory");
}

void cz_smp_check_stack(int core)
{
    if (CZ_UNLIKELY(*(volatile u64 *)(void *)(stack_base(core) + CZ_WORKER_EXC_SIZE) != STACK_MAGIC))
        __asm__ volatile("brk #1");
}

#ifdef CZ_POOL_RESIDENT
static u32 received[CZ_POOL_CORES];

#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
/* Called with IRQ delivery masked. CNTV is local to this PE. A pending
 * timer or mailbox wakes WFI without entering the mailbox-only vector.
 * Leave the mailbox pending for the normal IRQ path after unmasking. */
void cz_smp_timed_idle(int core, u64 deadline)
{
    uintptr_t ctl=CZ_LOCAL_BASE+0x40+4u*(u32)core;
    u32 saved=mmio_read32(ctl);
    mmio_write32(ctl,saved|(1u<<3));
    cz_timer_hw_set_deadline(deadline);
    while (!mmio_read32(MBOX_CLR(core)) && cz_time_us()<deadline)
        __asm__ volatile("dsb sy\n wfi" ::: "memory");
    cz_timer_hw_set_deadline(~0ULL);
    mmio_write32(ctl,saved);
    __asm__ volatile("dsb sy\n isb" ::: "memory");
}
#endif

void cz_smp_ipi_enable(bool enable)
{
    if (enable) __asm__ volatile("msr daifclr, #2; isb" ::: "memory");
    else __asm__ volatile("msr daifset, #2; isb" ::: "memory");
}

u32 cz_smp_ipi_count(int core)
{
    return __atomic_load_n(&received[core], __ATOMIC_RELAXED);
}

/* Only local mailbox 0 is routed here. Shared state under the pool lock
 * is authoritative, even if multiple doorbells coalesce. Never take the
 * pool lock, touch the Go stack or invoke a scheduler from an IRQ. */
void cz_smp_worker_irq(void)
{
    int core = cz_pool_core();
    mmio_write32(MBOX_CLR(core), 1);
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_fetch_add(&received[core], 1, __ATOMIC_RELAXED);
}
#endif

/* From boot.S, on the worker's stack, IRQs initially masked. */
CZ_NORETURN void cz_smp_main(int core)
{
    *(u64 *)(void *)(stack_base(core) + CZ_WORKER_EXC_SIZE) = STACK_MAGIC;
    mmio_write32(MBOX_CTL(core), 1);
    u64 f = cz_smp_lock();
    online |= 1u << core;
    cz_smp_unlock(f);
    cz_smp_notify(0);
    cz_pool_worker(core);
}

/* From the worker's vectors, on its exception stack. */
void cz_smp_fault(struct cz_regs *r)
{
    static u32 first;
    /* The faulting core may hold the pool lock, so do not take it. */
    if (!claim(&first, 1)) {                    /* the first fault counts */
        fault_regs = *r;
        __asm__ volatile("dmb ish" ::: "memory");
        *(volatile u32 *)&fault_core = (u32)cz_core_id();
        cz_smp_notify(0);
        __asm__ volatile("sev");                /* core 0 may be waiting for the lock */
    }
    for (;;)
        __asm__ volatile("wfe");
}

/* ---- core 0 ---------------------------------------------------------------- */
static void mbox_irq(int irq, void *arg)
{
    mmio_write32(MBOX_CLR(0), ~0u);
    __asm__ volatile("dsb sy" ::: "memory");
    check_fault();
    cz_waitq_wake_all(&waitq);
}

void cz_smp_wait(bool (*cond)(void *arg), void *arg, int ms)
{
    cz_wait_event(&waitq, cond(arg), ms);
}

u32 cz_smp_online(void)
{
    u64 f = cz_smp_lock();
    u32 m = online;
    cz_smp_unlock(f);
    return m;
}

u32 cz_smp_start(void)
{
    static cz_mutex_t mu = CZ_MUTEX_INIT(mu);
    static bool tried;
    const u32 all = (1u << CZ_POOL_CORES) - 1;
    cz_mutex_lock(&mu);
    if (!tried) {
        tried = true;
        u64 t0 = cz_time_us();
        cz_irq_register(CZ_IRQ_LOCAL_MBOX0, mbox_irq, NULL);
        __asm__ volatile("mrs %0, mair_el1" : "=r"(cz_smp_boot.mair));
        __asm__ volatile("mrs %0, tcr_el1" : "=r"(cz_smp_boot.tcr));
        __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(cz_smp_boot.ttbr0));
        __asm__ volatile("mrs %0, sctlr_el1" : "=r"(cz_smp_boot.sctlr));
        cz_dcache_clean(&cz_smp_boot, sizeof cz_smp_boot);
        cz_mmu_release_cores((u64)(uintptr_t)cz_secondary_start, CZ_POOL_CORES);
        cz_wait_event(&waitq, cz_smp_online() == all, START_TIMEOUT_MS);
        u32 m = cz_smp_online();
        if (m == all)
            CZ_LOGI("smp", "cores 1-3 started in %llu us", (unsigned long long)(cz_time_us() - t0));
        else
            CZ_LOGW("smp", "not all cores started (mask %x), going on without", (unsigned)m);
    }
    cz_mutex_unlock(&mu);
    return cz_smp_online();
}
