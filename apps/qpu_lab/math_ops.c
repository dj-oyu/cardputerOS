/* Independent scalar cases per SIMD lane. The runner owns input and output. */
#include "lab.h"
#include <math.h>

static void emit_vadd(qpu_asm_t *a)
{
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QRA(0));
    qa_fadd(a, QR_R0, QR_R0, QRA(1));
}

static float ref_vadd(const float *x)
{
    return x[0] + x[1];
}

static void emit_dot4(qpu_asm_t *a)
{
    /* Stage the second vector in B so each FMUL has two read ports. */
    for (int i = 0; i < 4; i++)
        qa_mov(a, QPU_COND_ALWAYS, QRB(i), QRA(4 + i));
    qa_fmul(a, QR_R0, QRA(0), QRB(0));
    qa_fmul(a, QR_R1, QRA(1), QRB(1));
    /* ADD consumes the previous product in r1 while MUL replaces it.
     * Only MUL needs the register files. Keep left-to-right addition. */
    for (unsigned k = 2; k < 4; k++) {
        v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
        i.raddr_a = i.raddr_b = k;
        i.cond_add = i.cond_mul = QPU_COND_ALWAYS;
        i.op_add = QPU_OP_ADD_FADD;
        i.op_mul = QPU_OP_MUL_FMUL;
        i.mux_add_a = QPU_MUX_R0;
        i.mux_add_b = QPU_MUX_R1;
        i.mux_mul_a = QPU_MUX_A;
        i.mux_mul_b = QPU_MUX_B;
        i.waddr_add = QPU_W_ACC0;
        i.waddr_mul = QPU_W_ACC1;
        qa_raw(a, v3d_qpu_msf(&i), -1, -1, false);
    }
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
}

static float ref_dot4(const float *x)
{
    float sum = 0.0f;
    for (int i = 0; i < 4; i++)
        sum += x[i] * x[i + 4];
    return sum;
}

static void emit_det3(qpu_asm_t *a)
{
    /* Expand along row 0. Use cyclic column order for the cofactor signs. */
    for (int i = 0; i < 3; i++)
        qa_mov(a, QPU_COND_ALWAYS, QRB(i), QRA(6 + i));
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3, k = (i + 2) % 3;
        qa_fmul(a, QR_R1, QRA(3 + j), QRB(k));
        qa_fmul(a, QR_R2, QRA(3 + k), QRB(j));
        qa_fsub(a, QR_R1, QR_R1, QR_R2);
        qa_fmul(a, i ? QR_R1 : QR_R0, QRA(i), QR_R1);
        if (i) qa_fadd(a, QR_R0, QR_R0, QR_R1);
    }
}

static float ref_det3(const float *x)
{
    return x[0]*x[4]*x[8] + x[1]*x[5]*x[6] + x[2]*x[3]*x[7]
         - x[2]*x[4]*x[6] - x[1]*x[3]*x[8] - x[0]*x[5]*x[7];
}

static void emit_relu(qpu_asm_t *a)
{
    emit_dot4(a);
    qa_fadd(a, QR_R0, QR_R0, QRA(8));
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0);
}

static float ref_relu(const float *x)
{
    return fmaxf(0.0f, ref_dot4(x) + x[8]);
}

static void emit_verlet(qpu_asm_t *a)
{
    /* x[0] = position, x[1] = previous, x[2] = acceleration, dt = 1/8. */
    qa_fadd(a, QR_R0, QRA(0), QRA(0));
    qa_fsub(a, QR_R0, QR_R0, QRA(1));
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 1.0f / 64.0f);
    qa_fmul(a, QR_R1, QRA(2), QR_R1);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
}

static float ref_verlet(const float *x)
{
    return x[0] + (x[0] - x[1]) + x[2] / 64.0f;
}

static void emit_invlen(qpu_asm_t *a)
{
    /* Homogeneous point (x, y, z, 1). The assembler schedules the SFU delay. */
    qa_dot3(a, QR_R0, QRA(0), QRA(1), QRA(2), QRA(0), QRA(1), QRA(2));
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_SFU_RSQ, QR_R0, QPU_SIMM_1_0);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QR_R4);
}

static float ref_invlen(const float *x)
{
    return 1.0f / sqrtf(1.0f + x[0]*x[0] + x[1]*x[1] + x[2]*x[2]);
}

static void emit_softsign(qpu_asm_t *a)
{
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R1, QPU_SIMM_0, QRA(0));
    qa_fmax(a, QR_R1, QRA(0), QR_R1);
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_SFU_RCP, QR_R1, QPU_SIMM_1_0);
    qa_fmul(a, QR_R0, QRA(0), QR_R4);
}

static float ref_softsign(const float *x)
{
    return x[0] / (1.0f + fabsf(x[0]));
}

static void emit_bezier(qpu_asm_t *a)
{
    /* De Casteljau reduction, one coordinate of a cubic. */
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_R3, QRA(4), QPU_SIMM_1_0);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R3, QR_R3, QPU_SIMM_0_5);
    for (int i = 0; i < 4; i++)
        qa_mov(a, QPU_COND_ALWAYS, QRB(i), QRA(i));
    for (int n = 3; n > 0; n--) {
        for (int i = 0; i < n; i++) {
            qa_mov(a, QPU_COND_ALWAYS, QR_R1, QRB(i));
            qa_fsub(a, QR_R0, QRB(i + 1), QR_R1);
            qa_fmul(a, QR_R0, QR_R0, QR_R3);
            qa_fadd(a, n == 1 ? QR_R0 : QRB(i), QR_R0, QR_R1);
        }
    }
}

static float ref_bezier(const float *x)
{
    float t = 0.5f * (x[4] + 1.0f), u = 1.0f - t;
    return u*u*u*x[0] + 3*u*u*t*x[1] + 3*u*t*t*x[2] + t*t*t*x[3];
}

const cz_qpu_case_t cz_qpu_math[8] = {
    {"vadd", emit_vadd, ref_vadd, 2},
    {"dot4", emit_dot4, ref_dot4, 8},
    {"det3", emit_det3, ref_det3, 9},
    {"relu", emit_relu, ref_relu, 9},
    {"verlet", emit_verlet, ref_verlet, 3},
    {"invlen", emit_invlen, ref_invlen, 3},
    {"softsign", emit_softsign, ref_softsign, 1},
    {"bezier", emit_bezier, ref_bezier, 5},
};
