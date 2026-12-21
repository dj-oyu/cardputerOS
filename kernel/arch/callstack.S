/* void cz_call_on_stack(void (*fn)(void *), void *arg, void *stack_top)
 *
 * Runs fn(arg) on another stack, in the calling thread (include/cz/kernel.h).
 * Threads run on SP_EL0 and exceptions switch to SP_EL1, so interrupts
 * taken meanwhile do not touch the borrowed stack.  The frame record stays
 * on the caller's stack and x29 chains to it, so backtraces cross over.
 */
    .text
    .global cz_call_on_stack
    .type   cz_call_on_stack, %function
    .balign 4
cz_call_on_stack:
    stp     x29, x30, [sp, #-32]!
    str     x19, [sp, #16]
    mov     x29, sp
    mov     x19, sp             /* the caller's stack, callee-saved */
    and     x2, x2, #~15
    mov     sp, x2
    mov     x3, x0
    mov     x0, x1
    blr     x3
    mov     sp, x19
    ldr     x19, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret
    .size   cz_call_on_stack, . - cz_call_on_stack
