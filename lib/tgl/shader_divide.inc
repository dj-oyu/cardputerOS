/* Exact lane-local restoring division. r0 initially holds the dividend,
 * r2 the divisor. Each step appends the next bit to r1 (remainder),
 * replacing the consumed dividend bit with a quotient bit in r0.
 * Explicit flags avoid any dependence on the SUB carry convention. */
static void qpu_divide(qpu_asm_t *a, int dst)
{
    QX_FLAGS(OR, QR_R2, QR_R2);
    QX_MOVC(ZS, QR_R0, QX_SIMM(0));
    QX_MOVC(ZS, QR_R2, QX_SIMM(1));
    QX_MOV(QR_R1, QX_SIMM(0));
    for (int i = 0; i < 32; ++i) {
        QX_FLAGS(OR, QR_R0, QR_R0);
        QX_A(ADD, QR_R1, QR_R1, QR_R1);
        qx_alu(a, false, QPU_OP_ADD_ADD, QPU_COND_NS, false, QR_R1, QR_R1, QX_SIMM(1));
        QX_A(ADD, QR_R0, QR_R0, QR_R0);
        QX_A(SUB, QR_R3, QR_R1, QR_R2);
        if (i < 31) {
            /* r1 fits in 31 bits. A high-bit divisor never fits. */
            QX_FLAGS(OR, QR_R3, QR_R2);
            QX_MOVC(NC, QR_R1, QR_R3);
        } else {
            /* Different high bits: the divisor sign determines borrow.
             * Equal high bits: the difference sign determines borrow. */
            QX_FLAGS(XOR, QR_R1, QR_R2);
            QX_MOVC(NC, QR_R2, QR_R3);
            QX_FLAGS(OR, QR_R2, QR_R2);
        }
        qx_alu(a, false, QPU_OP_ADD_ADD, QPU_COND_NC, false, QR_R0, QR_R0, QX_SIMM(1));
    }
    QX_MOV(dst, QR_R0);
}
