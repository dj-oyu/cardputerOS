/* cz/fiber.h */
#include <cz/fiber.h>
#ifdef CZ_POOL_RESIDENT
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/smp.h>
#include <string.h>
#include "../arch/arch.h"

#define CANARY 0x5AFEF1BE5AFEF1BEull

/* Saves what a call keeps (AAPCS64) on this stack and takes it from the other one.  The ISB: on this core the
 * instructions may have been made by another one since. */
void cz__fiber_switch(u64 *save, u64 to);
void cz__fiber_first(void);
__asm__(".text\n.align 4\n.globl cz__fiber_switch\ncz__fiber_switch:\n"
        "sub sp, sp, #160\n"
        "stp x19, x20, [sp]\nstp x21, x22, [sp, #16]\nstp x23, x24, [sp, #32]\nstp x25, x26, [sp, #48]\n"
        "stp x27, x28, [sp, #64]\nstp x29, x30, [sp, #80]\n"
        "stp d8, d9, [sp, #96]\nstp d10, d11, [sp, #112]\nstp d12, d13, [sp, #128]\nstp d14, d15, [sp, #144]\n"
        "mov x9, sp\nstr x9, [x0]\nmov sp, x1\n"
        "ldp x19, x20, [sp]\nldp x21, x22, [sp, #16]\nldp x23, x24, [sp, #32]\nldp x25, x26, [sp, #48]\n"
        "ldp x27, x28, [sp, #64]\nldp x29, x30, [sp, #80]\n"
        "ldp d8, d9, [sp, #96]\nldp d10, d11, [sp, #112]\nldp d12, d13, [sp, #128]\nldp d14, d15, [sp, #144]\n"
        "add sp, sp, #160\nisb\nret\n"
        ".globl cz__fiber_first\ncz__fiber_first:\nmov x0, x19\nb cz__fiber_main\n");

CZ_NORETURN void cz__fiber_main(cz_fiber_t *f)
{
    f->fn(f->arg);
    f->done = true;
    cz_fiber_pause(f);
    cz_panic("fiber %p goes on after its end", (void *)f->fn);
}

void cz_fiber_init(cz_fiber_t *f, void *stack, size_t size, void (*fn)(void *), void *arg)
{
    CZ_ASSERT(size >= CZ_FIBER_MIN);
    *f = (cz_fiber_t){ .fn = fn, .arg = arg, .stack = stack, .size = size };
    *(u64 *)stack = CANARY;
    u64 *sp = (u64 *)(((uintptr_t)stack + size) & ~(uintptr_t)15) - 20;
    memset(sp, 0, 160);
    sp[0] = (u64)(uintptr_t)f;                          /* x19 */
    sp[11] = (u64)(uintptr_t)cz__fiber_first;           /* x30 */
    f->sp = (u64)(uintptr_t)sp;
}

/* ---- stopping one that does not ask ------------------------------------------- */
#define TICK_US   5000
#define AGAIN_US  50                     /* it was where it may not stop */
#define FRAME     (528 + sizeof(struct cz_regs))        /* what vectors.S saves: FP, then the rest */
#define ROOM      8192                   /* stack for the frame and fn */
#define TIMER_CTL(n) (CZ_LOCAL_BASE + 0x40u + 4u * (u32)(n))
#define MBOX_CTL(n)  (CZ_LOCAL_BASE + 0x50u + 4u * (u32)(n))
static cz_fiber_t *watched[CZ_FIBERS_WATCHED];  /* core 0's */
static cz_fiber_t *visitor[CZ_MAX_CORES];       /* a worker's own; it may not look at others, which may be gone */
void cz__fiber_bent(void);               /* vectors.S */

bool cz_fiber_watch(cz_fiber_t *f, const void *from, const void *to, bool (*wanted)(cz_fiber_t *), void (*fn)(cz_fiber_t *))
{
    for (int i = 0; i < CZ_FIBERS_WATCHED; i++)
        if (!watched[i]) {
            f->from = (uintptr_t)from;
            f->to = (uintptr_t)to;
            f->bend = fn;
            f->wanted = wanted;
            __atomic_store_n(&watched[i], f, __ATOMIC_RELEASE);     /* an interrupt finds all of it */
            return true;
        }
    return false;
}

void cz_fiber_unwatch(cz_fiber_t *f)
{
    for (int i = 0; i < CZ_FIBERS_WATCHED; i++)
        if (watched[i] == f)
            __atomic_store_n(&watched[i], NULL, __ATOMIC_RELEASE);
    f->wanted = NULL;
}

static bool on_stack(const cz_fiber_t *f, uintptr_t sp) { return f && sp - (uintptr_t)f->stack < f->size; }

/* The watched one whose stack this is. */
static cz_fiber_t *whose(int core, uintptr_t sp)
{
    if (core)
        return on_stack(visitor[core], sp) ? visitor[core] : NULL;
    for (int i = 0; i < CZ_FIBERS_WATCHED; i++)
        if (on_stack(watched[i], sp))
            return watched[i];
    return NULL;
}

void cz__fiber_bend(cz_fiber_t *f) { f->bend(f); }

/* A worker has its interrupts masked, except here: its own timer, and not the mailbox, whose messages wait. */
static void ticks(int core, bool on)
{
    if (on) {
        mmio_write32(MBOX_CTL(core), 0);
        mmio_set32(TIMER_CTL(core), 1u << 3);
        CZ_DSB();
        cz_timer_hw_set_deadline(cz_time_us() + TICK_US);
        __asm__ volatile("msr daifclr, #2" ::: "memory");
    } else {
        __asm__ volatile("msr daifset, #2" ::: "memory");
        cz_timer_hw_set_deadline(~0ull);
        mmio_clr32(TIMER_CTL(core), 1u << 3);
        mmio_write32(MBOX_CTL(core), 1);
        CZ_DSB();
    }
}

/* The end of every interrupt from a thread or a fiber, on any core; r is what it interrupted.  To bend the fiber's way, the
 * registers go on its own stack: it may go on on another core. */
void cz__fiber_irq(struct cz_regs *r)
{
    const int core = (int)(cz_read_mpidr() & 3);
    cz_fiber_t *f = whose(core, r->sp_el0);
    u32 next = core ? TICK_US : 0;
    if (f && f->wanted(f)) {
        if (r->elr >= f->from && r->elr < f->to && r->sp_el0 - (uintptr_t)f->stack >= ROOM) {
            r->sp_el0 -= FRAME;
            memcpy((void *)r->sp_el0, (u8 *)(r + 1) - FRAME, FRAME);
            ((struct cz_regs *)(r->sp_el0 + FRAME) - 1)->sp_el0 += FRAME;
            r->elr = (uintptr_t)cz__fiber_bent;
            r->x[0] = (uintptr_t)f;
        } else {
            next = AGAIN_US;             /* core 0's timer too: its interrupt sets it anew from who sleeps */
        }
    }
    if (next)
        cz_timer_hw_set_deadline(cz_time_us() + next);
}

void cz_fiber_run(cz_fiber_t *f)
{
    const int core = f->wanted ? (int)(cz_read_mpidr() & 3) : 0;
    if (core) {
        visitor[core] = f;
        ticks(core, true);
    } else if (f->wanted && f->wanted(f)) {  /* already, so no interrupt will come to say so */
        cz_timer_hw_set_deadline(cz_time_us() + AGAIN_US);
    }
    cz__fiber_switch(&f->back, f->sp);
    if (core)
        ticks(core, false);
    if (CZ_UNLIKELY(*(volatile u64 *)f->stack != CANARY))
        cz_panic("stack overflow in fiber %p", (void *)f->fn);
}

void cz_fiber_pause(cz_fiber_t *f) { cz__fiber_switch(&f->sp, f->back); }
#endif
