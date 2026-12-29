/* Rings: branchless procedural colour from two varying reads and one uniform. */
#pragma once
#include "v3d_raytrace_shader.h"  /* shared qa_* instruction builders */

#define V3D_FS_LAB_MAX_WORDS 128u

static inline u32 v3d_fs_lab_build(u64 *out)
{
    qpu_asm_t code = { out, 0u, V3D_FS_LAB_MAX_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &code;
    const u32 always = QPU_COND_ALWAYS;

    /* r3 holds payload W through both interpolations. Square the corrected
     * horizontal coordinate into r2 before the next varying replaces r5. */
    qa_raw(a, v3d_qpu_load_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);
    qa_ldi_f32(a, always, QR_R0, 320.0f / 170.0f);
    qa_fmul(a, QR_R1, QR_R1, QR_R0);
    qa_fmul(a, QR_R2, QR_R1, QR_R1);
    qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);
    qa_fmul(a, QR_R0, QR_R1, QR_R1);
    qa_fadd(a, QR_R0, QR_R0, QR_R2);

    /* q = 4 * radius^2 + 1 - phase. Keeping q positive makes truncation
     * equivalent to floor, including at the centre as phase approaches 1. */
    qa_unif(a, QR_R3);
    qa_fmul_imm(a, always, QR_R0, QR_R0, QPU_SIMM_4_0);
    qa_add_imm(a, QPU_OP_ADD_FADD, always, false, QR_R0, QR_R0, QPU_SIMM_1_0);
    qa_fsub(a, QR_R0, QR_R0, QR_R3);
    qa_add_c(a, QPU_OP_ADD_FTOI, always, false, QR_R1, QR_R0, QR_R0);
    qa_add_c(a, QPU_OP_ADD_ITOF, always, false, QR_R1, QR_R1, QR_R1);
    qa_fsub(a, QR_R0, QR_R0, QR_R1);
    qa_fadd(a, QR_R0, QR_R0, QR_R0);
    qa_add_imm(a, QPU_OP_ADD_FSUB, always, false, QR_R0, QR_R0, QPU_SIMM_1_0);

    /* d = (2 * fract(q) - 1)^2, g = 1 - d. Keep r2 for packed colour.
     * B = g^2 + d/4, G = g^4, R = g^16 + d^4/2. */
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_imm_add(a, QPU_OP_ADD_FSUB, always, false, QR_R1, QPU_SIMM_1_0, QR_R0);
    qa_fmul(a, QR_R1, QR_R1, QR_R1);
    qa_fmul_imm(a, always, QR_R3, QR_R0, QPU_SIMM_0_25);
    qa_fadd(a, QR_R3, QR_R3, QR_R1);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R3, 2), -1, -1, false);
    qa_fmul(a, QR_R1, QR_R1, QR_R1);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, 1), -1, -1, false);
    qa_fmul(a, QR_R1, QR_R1, QR_R1);
    qa_fmul(a, QR_R1, QR_R1, QR_R1);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fmul_imm(a, always, QR_R0, QR_R0, QPU_SIMM_0_5);
    qa_fadd(a, QR_R1, QR_R1, QR_R0);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, 0), -1, -1, false);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_B, 3), -1, -1, false);

    qa_nop(a, QPU_SIG_SB_WAIT);
    qa_raw(a, v3d_qpu_write_tlb_z(QPU_SIG_NONE), -1, -1, false);
    qa_raw(a, v3d_qpu_write_tlb_color(QPU_SIG_NONE), -1, -1, false);
    qa_nop(a, QPU_SIG_PROG_END);
    qa_nop(a, QPU_SIG_NONE);
    qa_raw(a, v3d_qpu_sb_unlock(), -1, -1, false);
    return a->n;
}
