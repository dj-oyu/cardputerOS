#pragma once
#include <cz/v3d.h>
#include "v3d_lab_fx.h"
#include "v3d_fx_shader.h"

static inline u32 training_code(u64 *code, u32 effect, u32 body, u32 reads, u32 gap)
{
    u32 n = v3d_fs_fx_build(code, effect);
    if (n < 6) return 0;
    u64 tail[6];
    for (unsigned i = 0; i < 6; i++) tail[i] = code[n-6+i];
    qpu_asm_t a = { code, n-6, CZ_V3D_USER_MAX_WORDS, -1, -1, 0 };
    qa_ldi_f32(&a, QPU_COND_ALWAYS, QR_R3, 1.f / 128.f);
    qa_fmul(&a, QR_R1, FX_Y, QR_R3);
    qa_fmul(&a, QR_R0, FX_X, QR_R3);
    for (u32 i = 0; i < reads; i++) {
        v3d_fx_out(&a, QPU_W_TMU0_T, QR_R1, QPU_COND_ALWAYS);
        v3d_fx_out(&a, QPU_W_TMU0_S, QR_R0, QPU_COND_ALWAYS);
        for (u32 j = 0; j < gap; j++) qa_fadd(&a, QR_R0, QR_R0, QR_R3);
        qa_nop(&a, QPU_SIG_LOAD_TMU0);
        qa_fadd(&a, QR_R1, QR_R1, QR_R3);
    }
    for (u32 i = 0; i < body; i++) qa_fadd(&a, QR_R0, QR_R0, QR_R3);
    for (unsigned i = 0; i < 6; i++) qa_raw(&a, tail[i], -1, -1, false);
    return a.n <= a.cap ? a.n : 0;
}
