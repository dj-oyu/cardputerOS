#pragma once
#include "training.h"

/* A pixel's first sample is in a 16x16 patch, independent of viewport.
 * Each subsequent sample advances both coordinates by the same stride.
 * With a 128x128 texture the last centre is at most 15.5 + 7*16 = 127.5,
 * so clamp cannot collapse the wide strides into repeated edge samples. */
static inline u32 locality_program(u64 *code, unsigned level)
{
    static const unsigned stride[] = {0, 1, 4, 16};
    if (level >= 4) return 0;
    u32 n = v3d_fs_fx_build(code, 0);
    if (n < 6) return 0;
    u64 tail[6];
    for (unsigned i = 0; i < 6; i++) tail[i] = code[n-6+i];
    qpu_asm_t a = {code, n-6, CZ_V3D_USER_MAX_WORDS, -1, -1, 0};
    qa_ldi_f32(&a, QPU_COND_ALWAYS, QR_R3, 1.f / 128.f);
    for (unsigned axis = 0; axis < 2; axis++) {
        int src = axis ? FX_Y : FX_X;
        int dst = axis ? QR_R1 : QR_R0;
        qa_add_c(&a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, dst, src, src);
        qa_add_imm(&a, QPU_OP_ADD_AND, QPU_COND_ALWAYS, false, dst, dst, 15u);
        qa_add_c(&a, QPU_OP_ADD_ITOF, QPU_COND_ALWAYS, false, dst, dst, dst);
        qa_add_imm(&a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, dst, dst, QPU_SIMM_0_5);
        qa_fmul(&a, dst, dst, QR_R3);
    }
    /* Only this immediate varies. Keep the original packed colour in r2. */
    qa_ldi_f32(&a, QPU_COND_ALWAYS, QR_R3, stride[level] / 128.f);
    for (unsigned i = 0; i < 8; i++) {
        v3d_fx_out(&a, QPU_W_TMU0_T, QR_R1, QPU_COND_ALWAYS);
        v3d_fx_out(&a, QPU_W_TMU0_S, QR_R0, QPU_COND_ALWAYS);
        qa_fadd(&a, QR_R0, QR_R0, QR_R3);
        qa_fadd(&a, QR_R1, QR_R1, QR_R3);
        qa_nop(&a, QPU_SIG_LOAD_TMU0);
    }
    for (unsigned i = 0; i < 6; i++) qa_raw(&a, tail[i], -1, -1, false);
    return a.n <= a.cap ? a.n : 0;
}
