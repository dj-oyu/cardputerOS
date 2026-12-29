/* cz/fiber.h */
#include <cz/fiber.h>
#ifdef CZ_POOL_RESIDENT
#include <cz/kernel.h>
#include <string.h>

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
    *f = (cz_fiber_t){ .fn = fn, .arg = arg, .stack = stack };
    *(u64 *)stack = CANARY;
    u64 *sp = (u64 *)(((uintptr_t)stack + size) & ~(uintptr_t)15) - 20;
    memset(sp, 0, 160);
    sp[0] = (u64)(uintptr_t)f;                          /* x19 */
    sp[11] = (u64)(uintptr_t)cz__fiber_first;           /* x30 */
    f->sp = (u64)(uintptr_t)sp;
}

void cz_fiber_run(cz_fiber_t *f)
{
    cz__fiber_switch(&f->back, f->sp);
    if (CZ_UNLIKELY(*(volatile u64 *)f->stack != CANARY))
        cz_panic("stack overflow in fiber %p", (void *)f->fn);
}

void cz_fiber_pause(cz_fiber_t *f) { cz__fiber_switch(&f->sp, f->back); }
#endif
