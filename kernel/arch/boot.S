/* CardputerOS AArch64 entry point.
 *
 * The Raspberry Pi firmware (or QEMU -kernel) jumps here on core 0 at EL2
 * (or EL3) with the MMU off, x0 = DTB address.  Cores 1-3 stay in the
 * firmware spin-table loop (WFE), which costs almost nothing, until the
 * worker pool needs them (kernel/core/smp.c); they then enter at
 * cz_secondary_start and share the EL3/EL2 code.  We:
 *   1. drop to EL1h,
 *   2. enable FP/SIMD,
 *   3. set SP_EL1 = exception stack, then switch to SP_EL0 for thread code
 *      (exceptions therefore always run on their own stack),
 *   4. clear .bss and call cz_kernel_main(dtb).
 */
    .section ".text.boot", "ax"
    .global _start
_start:
    mrs     x19, mpidr_el1
    and     x19, x19, #0xFF
    cbz     x19, 1f
0:  wfe                         /* unexpected secondary core: park */
    b       0b

1:  mov     x20, x0             /* DTB pointer */
enter_el1:                      /* x19 = core number */
    mrs     x1, CurrentEL
    ubfx    x1, x1, #2, #2
    cmp     x1, #3
    b.ne    2f

    /* ---- EL3 -> EL2 ---- */
    ldr     x2, =0x30C50830     /* SCTLR_EL2 RES1, MMU off */
    msr     sctlr_el2, x2
    mov     x2, #0x5b1          /* SCR_EL3: RW | HCE | SMD | RES1 | NS */
    msr     scr_el3, x2
    mov     x2, #0x3c9          /* DAIF masked, EL2h */
    msr     spsr_el3, x2
    adr     x2, 2f
    msr     elr_el3, x2
    eret

2:  mrs     x1, CurrentEL
    ubfx    x1, x1, #2, #2
    cmp     x1, #2
    b.ne    3f

    /* ---- EL2 -> EL1 ---- */
    mov     x2, #(1 << 31)      /* HCR_EL2.RW: EL1 is AArch64 */
    msr     hcr_el2, x2
    mrs     x2, cnthctl_el2
    orr     x2, x2, #3          /* EL1PCTEN | EL1PCEN: EL1 may use the physical timer */
    msr     cnthctl_el2, x2
    msr     cntvoff_el2, xzr
    mov     x2, #0x33ff         /* CPTR_EL2: do not trap FP/SIMD */
    msr     cptr_el2, x2
    msr     hstr_el2, xzr
    mrs     x2, midr_el1
    msr     vpidr_el2, x2
    mrs     x2, mpidr_el1
    msr     vmpidr_el2, x2
    ldr     x2, =0x30D00800     /* SCTLR_EL1 RES1, MMU/caches off */
    msr     sctlr_el1, x2
    mov     x2, #0x3c5          /* DAIF masked, EL1h */
    msr     spsr_el2, x2
    adr     x2, 3f
    msr     elr_el2, x2
    eret

3:  /* ---- EL1 ---- */
    mov     x2, #(3 << 20)      /* CPACR_EL1.FPEN = 0b11 */
    msr     cpacr_el1, x2
    isb
    cbnz    x19, secondary_el1

    /* exception stack (SP_EL1): top of core-0 boot stack area */
    ldr     x2, =__stack_top_all
    mov     sp, x2
    /* boot thread stack (SP_EL0): 64 KiB below that */
    sub     x3, x2, #0x10000
    msr     sp_el0, x3
    msr     spsel, #0           /* threads run on SP_EL0 */

    ldr     x2, =vectors
    msr     vbar_el1, x2
    isb

    /* clear .bss */
    ldr     x2, =__bss_start
    ldr     x3, =__bss_end
4:  cmp     x2, x3
    b.hs    5f
    stp     xzr, xzr, [x2], #16
    b       4b

5:  mov     x0, x20
    bl      cz_kernel_main
6:  wfe
    b       6b

/* Cores 1-3, sent here through the firmware spin table: MMU and caches off, no
 * stack.  Only registers until the MMU is on; cz_smp_boot was cleaned to RAM.
 * The A53 invalidates its L1 caches at reset, and the firmware enabled
 * coherency (CPUECTLR.SMPEN) on every core. */
    .global cz_secondary_start
cz_secondary_start:
    mrs     x19, mpidr_el1
    and     x19, x19, #0xFF
    b       enter_el1

secondary_el1:
    ldr     x3, =cz_smp_boot
    ldp     x4, x5, [x3]        /* MAIR, TCR */
    ldp     x6, x7, [x3, #16]   /* TTBR0, SCTLR: the values core 0 uses */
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

    msr     fpcr, xzr
    msr     cntkctl_el1, xzr    /* no timer event stream: it would end WFE */
    ldr     x2, =vectors_worker
    msr     vbar_el1, x2

    /* stacks: CZ_WORKER_STACK_SIZE per core, exception stack at the bottom */
    ldr     x2, =__stack_bottom
    mov     x3, #0xA000
    sub     x4, x19, #1
    madd    x2, x4, x3, x2
    add     x4, x2, #0x2000
    mov     sp, x4              /* SP_EL1 */
    add     x4, x2, x3
    msr     sp_el0, x4
    msr     spsel, #0
    isb
    mov     x29, xzr
    mov     x30, xzr
    mov     x0, x19
    bl      cz_smp_main
    b       .
