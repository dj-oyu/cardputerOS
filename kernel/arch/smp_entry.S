/* Entry of the worker cores 1-3 (kernel/core/smp.c).
 *
 * The firmware stub (armstub8; QEMU's the same) parks them in WFE and jumps
 * here once their spin-table slot is set: EL2, MMU and caches off, SMPEN set.
 * The first part mirrors boot.S.  Then the core takes over core 0's
 * translation tables, which are complete, so it switches the MMU on at once.
 *
 * Stacks (the unused half of the boot stacks, arch.h): thread code on SP_EL0,
 * exceptions on SP_EL1, as on core 0.  All interrupts stay masked for good. */
#include "smp_layout.h"
    .section ".text.smp", "ax"
    .global cz__smp_entry
cz__smp_entry:
    msr     daifset, #0xf
    mrs     x1, CurrentEL
    ubfx    x1, x1, #2, #2
    cmp     x1, #2
    b.ne    1f
    mov     x2, #(1 << 31)          /* HCR_EL2.RW */
    msr     hcr_el2, x2
    mrs     x2, cnthctl_el2
    orr     x2, x2, #3
    msr     cnthctl_el2, x2
    msr     cntvoff_el2, xzr
    mov     x2, #0x33ff             /* no FP/SIMD trap */
    msr     cptr_el2, x2
    msr     hstr_el2, xzr
    mrs     x2, midr_el1
    msr     vpidr_el2, x2
    mrs     x2, mpidr_el1
    msr     vmpidr_el2, x2
    ldr     x2, =0x30D00800         /* SCTLR_EL1 RES1, MMU/caches off */
    msr     sctlr_el1, x2
    mov     x2, #0x3c5              /* DAIF masked, EL1h */
    msr     spsr_el2, x2
    adr     x2, 1f
    msr     elr_el2, x2
    eret

1:  mov     x2, #(3 << 20)          /* FP/SIMD on */
    msr     cpacr_el1, x2
    msr     cntkctl_el1, xzr        /* no event stream: it would end WFE, and nothing for EL0 */
    msr     pmuserenr_el0, xzr
    isb
    msr     fpcr, xzr
    msr     fpsr, xzr
    ldr     x2, =vectors
    msr     vbar_el1, x2

    /* cz__smp_regs: MAIR, TCR, TTBR0, SCTLR of core 0, cleaned to RAM */
    ldr     x3, =cz__smp_regs
    ldp     x4, x5, [x3]
    ldp     x6, x7, [x3, #16]
    msr     mair_el1, x4
    msr     tcr_el1, x5
    msr     ttbr0_el1, x6
    isb
    tlbi    vmalle1
    ic      iallu
    dsb     nsh
    isb
    msr     sctlr_el1, x7
    isb

    mrs     x0, mpidr_el1
    and     x0, x0, #3
    ldr     x3, =__stack_bottom
    mov     x4, #SMP_STACK_STRIDE
    madd    x3, x0, x4, x3          /* the end of this core's part (core 1 has the first) */
    mov     sp, x3
    sub     x3, x3, #SMP_EXC_STACK
    msr     sp_el0, x3
    msr     spsel, #0
    mov     x29, xzr
    mov     x30, xzr
    b       cz__smp_worker
