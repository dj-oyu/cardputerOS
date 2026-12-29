/* Exception vectors, IRQ entry/exit and the cooperative context switch.
 *
 * Threads run at EL1 using SP_EL0 ("EL1t").  Any exception switches to
 * SP_EL1 (the dedicated exception stack) and enters through the
 * "current EL with SP0" vectors.  Exceptions taken while already on SP_EL1
 * (a fault inside a handler) use the "SPx" vectors and panic.
 *
 * Frame layout (struct cz_regs in kernel/arch/arch.h):
 *   [0..30]  x0-x30      (31 * 8 = 248)
 *   [31]     sp_el0      (248)
 *   [32]     elr_el1     (256)
 *   [33]     spsr_el1    (264)
 *   [34]     esr_el1     (272)
 *   [35]     far_el1     (280)
 *   total 288 bytes, followed (IRQ only) by the FP/SIMD frame:
 *   q0-q31 (512) + fpcr + fpsr (16) = 528 bytes
 */
#define FRAME_GP  288
#define FRAME_FP  528

.macro SAVE_GP
    sub     sp, sp, #FRAME_GP
    stp     x0, x1, [sp, #0]
    stp     x2, x3, [sp, #16]
    stp     x4, x5, [sp, #32]
    stp     x6, x7, [sp, #48]
    stp     x8, x9, [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x19, [sp, #144]
    stp     x20, x21, [sp, #160]
    stp     x22, x23, [sp, #176]
    stp     x24, x25, [sp, #192]
    stp     x26, x27, [sp, #208]
    stp     x28, x29, [sp, #224]
    mrs     x0, sp_el0
    stp     x30, x0, [sp, #240]
    mrs     x0, elr_el1
    mrs     x1, spsr_el1
    stp     x0, x1, [sp, #256]
    mrs     x0, esr_el1
    mrs     x1, far_el1
    stp     x0, x1, [sp, #272]
.endm

.macro RESTORE_GP
    ldp     x0, x1, [sp, #256]
    msr     elr_el1, x0
    msr     spsr_el1, x1
    ldp     x30, x0, [sp, #240]
    msr     sp_el0, x0
    LOAD_GP
.endm

.macro LOAD_GP                      /* x0-x29 */
    ldp     x0, x1, [sp, #0]
    ldp     x2, x3, [sp, #16]
    ldp     x4, x5, [sp, #32]
    ldp     x6, x7, [sp, #48]
    ldp     x8, x9, [sp, #64]
    ldp     x10, x11, [sp, #80]
    ldp     x12, x13, [sp, #96]
    ldp     x14, x15, [sp, #112]
    ldp     x16, x17, [sp, #128]
    ldp     x18, x19, [sp, #144]
    ldp     x20, x21, [sp, #160]
    ldp     x22, x23, [sp, #176]
    ldp     x24, x25, [sp, #192]
    ldp     x26, x27, [sp, #208]
    ldp     x28, x29, [sp, #224]
    add     sp, sp, #FRAME_GP
.endm

.macro SAVE_FP
    sub     sp, sp, #FRAME_FP
    stp     q0, q1, [sp, #0]
    stp     q2, q3, [sp, #32]
    stp     q4, q5, [sp, #64]
    stp     q6, q7, [sp, #96]
    stp     q8, q9, [sp, #128]
    stp     q10, q11, [sp, #160]
    stp     q12, q13, [sp, #192]
    stp     q14, q15, [sp, #224]
    stp     q16, q17, [sp, #256]
    stp     q18, q19, [sp, #288]
    stp     q20, q21, [sp, #320]
    stp     q22, q23, [sp, #352]
    stp     q24, q25, [sp, #384]
    stp     q26, q27, [sp, #416]
    stp     q28, q29, [sp, #448]
    stp     q30, q31, [sp, #480]
    mrs     x0, fpcr
    mrs     x1, fpsr
    add     x2, sp, #512
    stp     x0, x1, [x2]
.endm

.macro RESTORE_FP
    add     x2, sp, #512
    ldp     x0, x1, [x2]
    msr     fpcr, x0
    msr     fpsr, x1
    ldp     q0, q1, [sp, #0]
    ldp     q2, q3, [sp, #32]
    ldp     q4, q5, [sp, #64]
    ldp     q6, q7, [sp, #96]
    ldp     q8, q9, [sp, #128]
    ldp     q10, q11, [sp, #160]
    ldp     q12, q13, [sp, #192]
    ldp     q14, q15, [sp, #224]
    ldp     q16, q17, [sp, #256]
    ldp     q18, q19, [sp, #288]
    ldp     q20, q21, [sp, #320]
    ldp     q22, q23, [sp, #352]
    ldp     q24, q25, [sp, #384]
    ldp     q26, q27, [sp, #416]
    ldp     q28, q29, [sp, #448]
    ldp     q30, q31, [sp, #480]
    add     sp, sp, #FRAME_FP
.endm

.macro VENTRY target
    .balign 0x80
    b       \target
.endm

    .section ".text.vectors", "ax"
    .balign 0x800
    .global vectors
vectors:
    /* current EL, SP0 (normal thread context) */
    VENTRY  el1t_sync
    VENTRY  el1t_irq
    VENTRY  el1t_fiq
    VENTRY  el1t_serror
    /* current EL, SPx (exception inside an exception handler) */
    VENTRY  el1h_sync
    VENTRY  el1h_irq
    VENTRY  el1h_fiq
    VENTRY  el1h_serror
    /* lower EL AArch64: ELF apps (cz_arch_user_run) */
    VENTRY  el0_sync
    VENTRY  el0_irq
    VENTRY  el0_fiq
    VENTRY  el0_serror
    /* lower EL AArch32: never used */
    VENTRY  bad_vector
    VENTRY  bad_vector
    VENTRY  bad_vector
    VENTRY  bad_vector

el1t_irq:
    SAVE_GP
    SAVE_FP
#ifdef CZ_POOL_RESIDENT
    mrs     x0, mpidr_el1
    tst     x0, #3
    b.ne    1f                      /* a worker has only its timer: cz/fiber.h */
    bl      cz_irq_dispatch
1:  add     x0, sp, #FRAME_FP       /* struct cz_regs */
    bl      cz__fiber_irq
#else
    bl      cz_irq_dispatch
#endif
    RESTORE_FP
    RESTORE_GP
    eret

#ifdef CZ_POOL_RESIDENT
/* An interrupt sent the fiber (x0) here, with what it was doing on its stack.  Maybe on another core afterwards, so the masks are
 * the ones of now; the rest of the flags is the fiber's. */
    .global cz__fiber_bent
cz__fiber_bent:
    bl      cz__fiber_bend
    mrs     x3, daif
    msr     daifset, #3             /* ELR and SPSR are ours until the eret */
    RESTORE_FP
    ldp     x0, x1, [sp, #256]
    msr     elr_el1, x0
    and     x1, x1, #0xf0000000
    orr     x1, x1, x3
    orr     x1, x1, #4              /* EL1t */
    msr     spsr_el1, x1
    ldr     x30, [sp, #240]
    LOAD_GP
    eret
#endif

el1t_fiq:
    SAVE_GP
    SAVE_FP
    add     x0, sp, #FRAME_FP   /* struct cz_regs */
    bl      cz_fiq_dispatch
    RESTORE_FP
    RESTORE_GP
    eret

el1t_sync:
    SAVE_GP
    mov     x0, sp
    mov     x1, #0
    bl      cz_exception_fatal
    b       .

el1t_serror:
    SAVE_GP
    mov     x0, sp
    mov     x1, #3
    bl      cz_exception_fatal
    b       .

el1h_sync:
    SAVE_GP
    mov     x0, sp
    mov     x1, #4
    bl      cz_exception_fatal
    b       .

el1h_irq:
    SAVE_GP
    mov     x0, sp
    mov     x1, #5
    bl      cz_exception_fatal
    b       .

el1h_fiq:
    SAVE_GP
    mov     x0, sp
    mov     x1, #6
    bl      cz_exception_fatal
    b       .

el1h_serror:
    SAVE_GP
    mov     x0, sp
    mov     x1, #7
    bl      cz_exception_fatal
    b       .

/* ------------------------------------------------------------------------
 * int cz_arch_user_run(cz_uctx_t *c)          (include/cz/uspace.h)
 *
 * Goes to EL0 with the state in *c.  The next exception from EL0 saves the
 * state there and returns from this function, on the thread's own stack (the
 * exception stack only holds two registers for a moment), IRQ and FIQ masked:
 * the caller unmasks them, and a pending one is then taken as usual.
 * TPIDR_EL1 = c while the CPU is in EL0.
 * The FP registers are saved and loaded whole, so an app never sees what the
 * kernel had in them. */
#define UC_SP     248
#define UC_PC     256
#define UC_ESR    272
#define UC_TPIDR  288
#define UC_TTBR   296
#define UC_KSP    304
#define UC_FPCR   312
#define UC_Q      336

    .global cz_arch_user_run
    .type   cz_arch_user_run, %function
cz_arch_user_run:
    msr     daifset, #3
    sub     sp, sp, #160
    stp     x19, x20, [sp, #0]
    stp     x21, x22, [sp, #16]
    stp     x23, x24, [sp, #32]
    stp     x25, x26, [sp, #48]
    stp     x27, x28, [sp, #64]
    stp     x29, x30, [sp, #80]
    stp     d8, d9, [sp, #96]
    stp     d10, d11, [sp, #112]
    stp     d12, d13, [sp, #128]
    stp     d14, d15, [sp, #144]
    mov     x9, sp
    str     x9, [x0, #UC_KSP]
    msr     tpidr_el1, x0
    msr     spsel, #1               /* SP_EL0 becomes the app's */
    ldp     x1, x2, [x0, #UC_SP]    /* sp, pc */
    ldr     x3, [x0, #UC_PC + 8]    /* pstate */
    msr     sp_el0, x1
    msr     elr_el1, x2
    msr     spsr_el1, x3
    ldp     x1, x2, [x0, #UC_TPIDR] /* tpidr, ttbr */
    msr     tpidr_el0, x1
    msr     tpidrro_el0, xzr
    ldp     x3, x4, [x0, #UC_FPCR]
    msr     fpcr, x3
    msr     fpsr, x4
    add     x5, x0, #UC_Q
    ldp     q0, q1, [x5, #0]
    ldp     q2, q3, [x5, #32]
    ldp     q4, q5, [x5, #64]
    ldp     q6, q7, [x5, #96]
    ldp     q8, q9, [x5, #128]
    ldp     q10, q11, [x5, #160]
    ldp     q12, q13, [x5, #192]
    ldp     q14, q15, [x5, #224]
    ldp     q16, q17, [x5, #256]
    ldp     q18, q19, [x5, #288]
    ldp     q20, q21, [x5, #320]
    ldp     q22, q23, [x5, #352]
    ldp     q24, q25, [x5, #384]
    ldp     q26, q27, [x5, #416]
    ldp     q28, q29, [x5, #448]
    ldp     q30, q31, [x5, #480]
    msr     ttbr0_el1, x2
    isb
    ldp     x2, x3, [x0, #16]
    ldp     x4, x5, [x0, #32]
    ldp     x6, x7, [x0, #48]
    ldp     x8, x9, [x0, #64]
    ldp     x10, x11, [x0, #80]
    ldp     x12, x13, [x0, #96]
    ldp     x14, x15, [x0, #112]
    ldp     x16, x17, [x0, #128]
    ldp     x18, x19, [x0, #144]
    ldp     x20, x21, [x0, #160]
    ldp     x22, x23, [x0, #176]
    ldp     x24, x25, [x0, #192]
    ldp     x26, x27, [x0, #208]
    ldp     x28, x29, [x0, #224]
    ldr     x30, [x0, #240]
    ldp     x0, x1, [x0, #0]
    eret
    dsb     nsh                     /* no speculation past the eret */
    isb
    .size   cz_arch_user_run, . - cz_arch_user_run

.macro EL0_EXIT kind
    stp     x0, x1, [sp, #-16]!
    mrs     x0, tpidr_el1
    stp     x2, x3, [x0, #16]
    mov     x3, #\kind
    b       el0_exit
.endm
el0_sync:   EL0_EXIT 0
el0_irq:    EL0_EXIT 1
el0_fiq:    EL0_EXIT 2
el0_serror: EL0_EXIT 3

el0_exit:
    stp     x4, x5, [x0, #32]
    stp     x6, x7, [x0, #48]
    stp     x8, x9, [x0, #64]
    stp     x10, x11, [x0, #80]
    stp     x12, x13, [x0, #96]
    stp     x14, x15, [x0, #112]
    stp     x16, x17, [x0, #128]
    stp     x18, x19, [x0, #144]
    stp     x20, x21, [x0, #160]
    stp     x22, x23, [x0, #176]
    stp     x24, x25, [x0, #192]
    stp     x26, x27, [x0, #208]
    stp     x28, x29, [x0, #224]
    str     x30, [x0, #240]
    ldp     x1, x2, [sp], #16
    stp     x1, x2, [x0, #0]
    mrs     x1, sp_el0
    mrs     x2, elr_el1
    stp     x1, x2, [x0, #UC_SP]
    mrs     x1, spsr_el1
    str     x1, [x0, #UC_PC + 8]
    mrs     x1, esr_el1
    mrs     x2, far_el1
    stp     x1, x2, [x0, #UC_ESR]
    mrs     x1, tpidr_el0
    str     x1, [x0, #UC_TPIDR]
    /* the kernel's own table: the app's memory is out of reach from here on */
    ldr     x1, =l1_table
    msr     ttbr0_el1, x1
    isb
    mrs     x1, fpcr
    mrs     x2, fpsr
    stp     x1, x2, [x0, #UC_FPCR]
    msr     fpcr, xzr
    msr     fpsr, xzr
    add     x5, x0, #UC_Q
    stp     q0, q1, [x5, #0]
    stp     q2, q3, [x5, #32]
    stp     q4, q5, [x5, #64]
    stp     q6, q7, [x5, #96]
    stp     q8, q9, [x5, #128]
    stp     q10, q11, [x5, #160]
    stp     q12, q13, [x5, #192]
    stp     q14, q15, [x5, #224]
    stp     q16, q17, [x5, #256]
    stp     q18, q19, [x5, #288]
    stp     q20, q21, [x5, #320]
    stp     q22, q23, [x5, #352]
    stp     q24, q25, [x5, #384]
    stp     q26, q27, [x5, #416]
    stp     q28, q29, [x5, #448]
    stp     q30, q31, [x5, #480]
    msr     tpidr_el1, xzr
    ldr     x9, [x0, #UC_KSP]
    msr     sp_el0, x9
    msr     spsel, #0               /* the thread's kernel stack */
    mov     w0, w3
    ldp     x19, x20, [sp, #0]
    ldp     x21, x22, [sp, #16]
    ldp     x23, x24, [sp, #32]
    ldp     x25, x26, [sp, #48]
    ldp     x27, x28, [sp, #64]
    ldp     x29, x30, [sp, #80]
    ldp     d8, d9, [sp, #96]
    ldp     d10, d11, [sp, #112]
    ldp     d12, d13, [sp, #128]
    ldp     d14, d15, [sp, #144]
    add     sp, sp, #160
    ret
    .ltorg

bad_vector:
    SAVE_GP
    mov     x0, sp
    mov     x1, #8
    bl      cz_exception_fatal
    b       .

/* ------------------------------------------------------------------------
 * void cz_arch_switch(struct cz_ctx *from, struct cz_ctx *to)
 * Saves callee-saved registers of the current thread into *from and resumes
 * *to.  Called with IRQs masked from the scheduler.
 * struct cz_ctx { x19..x30 (12 regs), sp, d8..d15 }  = 21 * 8 = 168 bytes
 */
    .text
    .global cz_arch_switch
    .type   cz_arch_switch, %function
cz_arch_switch:
    stp     x19, x20, [x0, #0]
    stp     x21, x22, [x0, #16]
    stp     x23, x24, [x0, #32]
    stp     x25, x26, [x0, #48]
    stp     x27, x28, [x0, #64]
    stp     x29, x30, [x0, #80]
    mov     x9, sp
    str     x9, [x0, #96]
    stp     d8, d9, [x0, #104]
    stp     d10, d11, [x0, #120]
    stp     d12, d13, [x0, #136]
    stp     d14, d15, [x0, #152]

    ldp     x19, x20, [x1, #0]
    ldp     x21, x22, [x1, #16]
    ldp     x23, x24, [x1, #32]
    ldp     x25, x26, [x1, #48]
    ldp     x27, x28, [x1, #64]
    ldp     x29, x30, [x1, #80]
    ldr     x9, [x1, #96]
    mov     sp, x9
    ldp     d8, d9, [x1, #104]
    ldp     d10, d11, [x1, #120]
    ldp     d12, d13, [x1, #136]
    ldp     d14, d15, [x1, #152]
    ret
    .size   cz_arch_switch, . - cz_arch_switch

/* New threads start here: x19 = entry function, x20 = argument. */
    .global cz_arch_thread_start
    .type   cz_arch_thread_start, %function
cz_arch_thread_start:
    msr     daifclr, #2         /* enable IRQs */
    mov     x29, xzr
    mov     x0, x20
    blr     x19
    bl      cz_thread_exit
    b       .
    .size   cz_arch_thread_start, . - cz_arch_thread_start
