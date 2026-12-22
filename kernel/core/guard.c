/* The guard: what happens to code that never gives the CPU away.
 *
 * Threads are cooperative, so one that loops would freeze everything.  The
 * non-secure physical timer (CNTP; the scheduler uses CNTV) raises a FIQ
 * after 100 ms in which the CPU neither idled nor went through cz_yield() or
 * the scheduler.  It is off while the CPU idles, so an idle system never
 * wakes for it.  FIQs also arrive in sections that mask IRQs; they do not
 * inside IRQ handlers.
 *
 *  - In the code of an ELF app (its image, cz_thread_image_enter()) the
 *    thread is preempted: kernel data cannot be half changed there.  It goes on
 *    in 10 ms slices at the lowest priority until it yields by itself, so
 *    the UI, the network and the music keep running and HOME can end it.
 *  - Kernel code (built-in apps too) cannot be interrupted safely.  After
 *    HANG_MS without progress the system panics with the place where it hung, and
 *    restarts as after any panic (panicrec.c).
 *
 * A CPU fault in an ELF app's code also ends the app only
 * (cz__guard_contain()).  This is containment, not isolation: everything
 * shares one address space, and an app that wrote over kernel memory has done
 * so.  With -D CZ_STALLCHECK the timer belongs to stallcheck.c instead.  */
#include <cz/kernel.h>
#include <cz/elfapp.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <stdio.h>
#include <string.h>
#include "../arch/arch.h"

#define HANG_MS     10000
#define CHECK_MS    100
#define PROBE_MS    2                      /* an app's thread seen in kernel code: look again */
#define STACK_ROOM  2048                   /* left for cz__preempted() below the saved frame */
#define SPSR_I      (1u << 7)

#define LOCAL_TIMER_CTL0 (CZ_LOCAL_BASE + 0x40)
#define CTL_CNTPNS_FIQ   (1u << 5)

/* ---- a fault in an ELF app ---------------------------------------------------- */
static void unwind_fault(void) { cz__thread_unwind(CZ_UNWIND_FAULT); }

/* On the exception stack, registers already printed. */
bool cz__guard_contain(struct cz_regs *r)
{
    u32 ec = (u32)(r->esr >> 26) & 0x3f;
    /* its own code, or a kernel function it called directly (x30: nothing was
     * called from there yet, so no lock is held) with a bad argument, or a
     * call through a bad pointer */
    if (ec == 0x2f || !cz__thread_unwindable() || (r->spsr & SPSR_I) ||
        (!cz__thread_in_image(r->elr) && !cz__thread_in_image(r->x[30])))
        return false;
    uintptr_t sp = r->sp_el0 & ~15ull;
    if (!cz__thread_room(sp, STACK_ROOM))
        return false;
    r->sp_el0 = sp;
    r->elr = (u64)(uintptr_t)unwind_fault;
    return true;
}

#ifndef CZ_STALLCHECK
static u32 period_ms;
static u32 last;
static u32 stalled_ms;

void cz__guard_arm(u32 ms)
{
    u64 frq = cz_read_cntfrq();
    period_ms = ms;
    last = cz__progress;
    stalled_ms = 0;
    __asm__ volatile("msr cntp_tval_el0, %0\n msr cntp_ctl_el0, %1\n isb" :: "r"(frq * ms / 1000), "r"(1ull));
}

void cz__guard_off(void)
{
    __asm__ volatile("msr cntp_ctl_el0, xzr\n isb");
}

/* Leave the exception into cz_arch_preempted() with the interrupted state
 * (the whole frame of vectors.S) saved on the thread's own stack. */
static bool preempt(struct cz_regs *r)
{
    uintptr_t sp = r->sp_el0;
    if (!cz__thread_in_image(r->elr) || (r->spsr & (SPSR_I | 0xF)) != 4 || (sp & 15) ||
        !cz__thread_room(sp, CZ_FAULT_FRAME + STACK_ROOM))
        return false;
    sp -= CZ_FAULT_FRAME;
    memcpy((void *)sp, (const u8 *)r - (CZ_FAULT_FRAME - sizeof(*r)), CZ_FAULT_FRAME);
    r->sp_el0 = sp;
    r->elr = (u64)(uintptr_t)cz_arch_preempted;
    return true;
}

void cz__guard_fiq(struct cz_regs *r)
{
    u64 ctl;
    __asm__ volatile("mrs %0, cntp_ctl_el0" : "=r"(ctl));
    if ((ctl & 5) != 5)                    /* enabled and due? */
        return;
    bool hog = cz__thread_is_hog();
    u32 waited = stalled_ms + period_ms;   /* counted in checks: a suspended emulator is no hang */
    if (cz__progress != last && !hog) {
        cz__guard_arm(CHECK_MS);
        return;
    }
    if (cz__progress != last)
        waited = 0;
    if (preempt(r)) {
        cz__guard_arm(10);
        return;
    }
    if (waited >= HANG_MS) {
        cz_thread_t *t = cz_thread_self();
        char where[48];
        cz_printk("\n\n*** HANG: no yield for %u s ***\n", waited / 1000);
        cz_dump_regs(r);
        bool app = cz_elfapp_where((uintptr_t)r->elr, where, sizeof where);
        cz_panic("thread '%s' hung: no yield for %u s at PC=%llx%s%s", t ? cz_thread_name(t) : "?", waited / 1000,
                 (unsigned long long)r->elr, app ? " " : "", app ? where : "");
    }
    cz__guard_arm(cz__thread_has_image() ? PROBE_MS : CHECK_MS);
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
