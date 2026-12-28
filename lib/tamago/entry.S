#ifdef CZ_SELFTEST_TAMAGO
.text
.global cz_go_enter
cz_go_enter:
    // Keep the C caller's callee-saved state on its own stack across Go.
    stp x29, x30, [sp, #-160]!
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]
    stp x25, x26, [sp, #64]
    stp x27, x28, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    adr x3, .Lcall
    mov x4, sp
    stp x3, x4, [x1]
    mov sp, x2
    br x0

.Lcall:
    // x2 points at the bridge. Never run C on a goroutine's small stack.
    mov x4, sp
    ldr x5, [x2, #8]
    mov sp, x5
    cmp x0, #4
    b.eq .Lexit
    stp x4, x30, [sp, #-16]!
    bl cz_go_dispatch
    ldp x4, x30, [sp], #16
    mov sp, x4
    ret

.Lexit:
    mov w0, w1
    ldp d14, d15, [sp, #144]
    ldp d12, d13, [sp, #128]
    ldp d10, d11, [sp, #112]
    ldp d8, d9, [sp, #96]
    ldp x27, x28, [sp, #80]
    ldp x25, x26, [sp, #64]
    ldp x23, x24, [sp, #48]
    ldp x21, x22, [sp, #32]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #160
    ret
#endif
