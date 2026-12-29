/* The guard: what happens to code that never gives the CPU away.
 *
 * Threads are cooperative, so one that loops would freeze everything.  The
 * non-secure physical timer (CNTP; the scheduler uses CNTV) raises a FIQ
 * after 100 ms in which the CPU neither idled nor went through cz_yield() or
 * the scheduler.  It is off while the CPU idles, so an idle system never
 * wakes for it.  FIQs also arrive in sections that mask IRQs; they do not
 * inside IRQ handlers.
 *
 *  - An ELF app runs at EL0 (services/elf): the FIQ brings the CPU back into
 *    the thread's loop in the kernel, and cz_thread_user_resched() (sched.c)
 *    lets the others run.  The app goes on in 10 ms slices at the lowest priority
 *    until it waits by itself, so the UI, the network and the music keep
 *    running and HOME can end it.
 *  - Kernel code (built-in apps too) cannot be interrupted safely.  After
 *    HANG_MS without progress the system panics with the place where it hung, and
 *    restarts as after any panic (panicrec.c).
 *
 * With -D CZ_STALLCHECK the timer belongs to stallcheck.c instead.  */
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include "../arch/arch.h"

#define HANG_MS     10000
#define CHECK_MS    100
#define HOG_MS      10

#define LOCAL_TIMER_CTL0 (CZ_LOCAL_BASE + 0x40)
#define CTL_CNTPNS_FIQ   (1u << 5)

#ifndef CZ_STALLCHECK
static u32 period_ms;
static u32 last;
static u32 stalled_ms;
#ifdef CZ_SAMPLE                        /* sample.c: a look every ms, of which every period_ms-th is the guard's */
extern bool cz__sampling;
void cz__sample(const struct cz_regs *r);
static u32 looks;
#endif

void cz__guard_arm(u32 ms)
{
    u64 frq = cz_read_cntfrq();
    period_ms = ms;
    last = cz__progress;
    stalled_ms = 0;
#ifdef CZ_SAMPLE
    looks = 0;
    ms = cz__sampling ? 1 : ms;
#endif
    __asm__ volatile("msr cntp_tval_el0, %0\n msr cntp_ctl_el0, %1\n isb" :: "r"(frq * ms / 1000), "r"(1ull));
}

void cz__guard_off(void)
{
    __asm__ volatile("msr cntp_ctl_el0, xzr\n isb");
}

void cz__guard_fiq(struct cz_regs *r)
{
    u64 ctl;
    __asm__ volatile("mrs %0, cntp_ctl_el0" : "=r"(ctl));
    if ((ctl & 5) != 5)                    /* enabled and due? */
        return;
#ifdef CZ_SAMPLE
    if (cz__sampling) {
        cz__sample(r);
        if (++looks < period_ms) {
            __asm__ volatile("msr cntp_tval_el0, %0\n isb" :: "r"(cz_read_cntfrq() / 1000));
            return;
        }
    }
#endif
    if (cz__progress != last) {
        cz__guard_arm(cz__thread_is_hog() ? HOG_MS : CHECK_MS);
        return;
    }
    u32 waited = stalled_ms + period_ms;   /* counted in checks: a suspended emulator is no hang */
    if (waited >= HANG_MS) {
        cz_thread_t *t = cz_thread_self();
        cz_printk("\n\n*** HANG: no yield for %u s ***\n", waited / 1000);
        cz_dump_regs(r);
        cz_panic("thread '%s' hung: no yield for %u s at PC=%llx", t ? cz_thread_name(t) : "?", waited / 1000,
                 (unsigned long long)r->elr);
    }
    cz__guard_arm(CHECK_MS);
    stalled_ms = waited;
}

void cz_guard_init(void)
{
    cz_irqflags_t f = cz_irq_save();
    mmio_set32(LOCAL_TIMER_CTL0, CTL_CNTPNS_FIQ);
    cz__guard_arm(CHECK_MS);
    /* CPU state that cooperative switches keep and every eret restores */
    cz_irq_restore(f & ~(1ull << 6));
}
#else
void cz__guard_arm(u32 ms) { (void)ms; }
void cz__guard_off(void) {}
void cz__guard_fiq(struct cz_regs *r) { (void)r; }
void cz_guard_init(void) {}
#endif
