/* Four full-screen lab experiments. The loops below unroll at assembly time. */
#pragma once
#include "v3d_raytrace_shader.h"

#define V3D_FS_FX_MAX_WORDS 256u

enum { FX_X = QRA(0), FX_Y = QRB(0), FX_PHASE = QRA(1) };

static inline void fx_pack(qpu_asm_t *a, u32 mux, u32 lane)
{
    qa_raw(a, v3d_qpu_pack_lane(mux, lane), -1, -1, false);
}

/* r0 >= 0 -> periodic parabola 4*fract(r0)*(1-fract(r0)). Clobbers r1. */
static inline void fx_wave(qpu_asm_t *a)
{
    qa_add_c(a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, QR_R1, QR_R0, QR_R0);
    qa_add_c(a, QPU_OP_ADD_ITOF, QPU_COND_ALWAYS, false, QR_R1, QR_R1, QR_R1);
    qa_fsub(a, QR_R0, QR_R0, QR_R1);
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R1, QPU_SIMM_1_0, QR_R0);
    qa_fmul(a, QR_R0, QR_R0, QR_R1);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R0, QR_R0, QPU_SIMM_4_0);
}

static inline void fx_plasma(qpu_asm_t *a)
{
    /* Two counter-propagating waves warp a diagonal field. */
    qa_fadd(a, QR_R0, FX_X, FX_Y);
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_2_0);
    qa_fadd(a, QR_R0, QR_R0, FX_PHASE);
    fx_wave(a);
    qa_mov(a, QPU_COND_ALWAYS, QR_R3, QR_R0);
    qa_fmul(a, QR_R0, FX_X, FX_X);
    qa_fmul(a, QR_R1, FX_Y, FX_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_1_0);
    qa_fsub(a, QR_R0, QR_R0, FX_PHASE);
    fx_wave(a);
    qa_fadd(a, QR_R3, QR_R3, QR_R0);
    qa_fsub(a, QR_R0, FX_X, FX_Y);
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_2_0);
    qa_fadd(a, QR_R3, QR_R3, QR_R0);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R3, QR_R3, QPU_SIMM_0_5);
    for (u32 lane = 0; lane < 3; lane++) {
        qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, lane / 3.0f);
        qa_fadd(a, QR_R0, QR_R0, QR_R3);
        fx_wave(a);
        qa_fmul(a, QR_R0, QR_R0, QR_R0);
        fx_pack(a, QPU_MUX_R0, lane);
    }
}

static inline void fx_checker(qpu_asm_t *a)
{
    /* Perspective floor and ceiling. Limit the reciprocal at the horizon.
     * A positive even X offset lets truncation implement floor on both sides. */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, 0.0f);
    qa_fsub(a, QR_R0, QR_R0, FX_Y);
    qa_fmax(a, QR_R3, QR_R0, FX_Y);
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R0, QR_R3, QPU_SIMM_0_125);
    qa_mov(a, QPU_COND_ALWAYS, QR_SFU_RCP, QR_R0);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R0, FX_X, QPU_SIMM_8_0);
    qa_fadd(a, QR_R1, FX_PHASE, FX_PHASE);
    qa_fmul(a, QR_R0, QR_R0, QR_R4);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, 64.0f);
    qa_fadd(a, QR_R0, QR_R0, QR_R2);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R2, QR_R4, QPU_SIMM_4_0);
    qa_fadd(a, QR_R1, QR_R1, QR_R2);
    qa_add_c(a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QR_R0);
    qa_add_c(a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, QR_R1, QR_R1, QR_R1);
    qa_add_c(a, QPU_OP_ADD_XOR, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QR_R1);
    qa_add_imm(a, QPU_OP_ADD_AND, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_1_INT);
    qa_add_c(a, QPU_OP_ADD_ITOF, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QR_R0);
    /* Mix orange and blue toward a pale violet horizon. */
    qa_fmul(a, QR_R0, QR_R0, QR_R3);
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R1, QPU_SIMM_1_0, QR_R3);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R1, QR_R1, QPU_SIMM_0_5);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    fx_pack(a, QPU_MUX_R0, 0);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R1, QR_R0, QPU_SIMM_0_5);
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_R1, QR_R1, QPU_SIMM_0_125);
    fx_pack(a, QPU_MUX_R1, 1);
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R0, QPU_SIMM_1_0, QR_R0);
    fx_pack(a, QPU_MUX_R0, 2);
}

static inline void fx_julia(qpu_asm_t *a)
{
    /* c = -0.78 + i*(0.08 + 0.16*wave(phase)). Freeze escaped lanes so
     * repeated squaring cannot overflow. r3 counts surviving steps / 16. */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, FX_PHASE);
    fx_wave(a);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.16f);
    qa_fmul(a, QR_R0, QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.08f);
    qa_fadd(a, QRB(1), QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QRA(2), -0.78f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, 320.0f / 170.0f);
    qa_fmul(a, FX_X, FX_X, QR_R0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R3, 0.0f);
    for (unsigned i = 0; i < 16; i++) {
        qa_fmul(a, QR_R0, FX_X, FX_X);
        qa_fmul(a, QR_R1, FX_Y, FX_Y);
        qa_fadd(a, QR_R2, QR_R0, QR_R1);
        qa_add_imm(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R2, QPU_SIMM_4_0);
        qa_fsub(a, QR_R0, QR_R0, QR_R1);
        qa_fmul(a, QR_R1, FX_X, FX_Y);
        qa_fadd(a, QR_R1, QR_R1, QR_R1);
        qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_NS, false, FX_X, QR_R0, QRA(2));
        qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_NS, false, FX_Y, QR_R1, QRB(1));
        qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_NS, false, QR_R3, QR_R3, QPU_SIMM_0_0625);
    }
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R0, QPU_SIMM_1_0, QR_R3);
    qa_fmul(a, QR_R1, QR_R3, QR_R0);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R1, QR_R1, QPU_SIMM_4_0);
    fx_pack(a, QPU_MUX_R1, 0);
    qa_fmul(a, QR_R1, QR_R1, QR_R3);
    fx_pack(a, QPU_MUX_R1, 1);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    fx_pack(a, QPU_MUX_R0, 2);
}

static inline void fx_lens(qpu_asm_t *a)
{
    /* Move a spherical lens across a striped field. Compute positive
     * hemisphere height h via h² * rsqrt(max(h², 1/256)). */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, FX_PHASE);
    fx_wave(a);
    qa_add_imm(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0_5);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 320.0f / 170.0f);
    qa_fmul(a, QR_R1, FX_X, QR_R1);
    qa_fsub(a, QR_R1, QR_R1, QR_R0);
    qa_fmul(a, QR_R0, QR_R1, QR_R1);
    qa_fmul(a, QR_R2, FX_Y, FX_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R2);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, 0.64f);
    qa_fsub(a, QR_R0, QR_R2, QR_R0);
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, 1.0f / 256.0f);
    qa_fmax(a, QR_SFU_RSQ, QR_R0, QR_R2);
    qa_fadd(a, QR_R2, FX_X, FX_Y);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R2, QR_R2, QPU_SIMM_4_0);
    qa_fmul(a, QR_R3, QR_R0, QR_R4);
    qa_fadd(a, QR_R1, QR_R1, FX_Y);
    qa_fmul(a, QR_R0, QR_R1, QR_R3);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R0, QR_R0, QPU_SIMM_2_0);
    qa_fsub(a, QR_R0, QR_R2, QR_R0);
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_8_0);
    fx_wave(a);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R1, QPU_SIMM_1_0, QR_R3);
    qa_fmul(a, QR_R1, QR_R1, QR_R0);
    fx_pack(a, QPU_MUX_R1, 0);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R1, QR_R0, QPU_SIMM_0_5);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R3, QR_R3, QPU_SIMM_0_5);
    qa_fadd(a, QR_R1, QR_R1, QR_R3);
    fx_pack(a, QPU_MUX_R1, 1);
    qa_fadd(a, QR_R1, QR_R3, QR_R3);
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_R1, QR_R1, QPU_SIMM_0_125);
    fx_pack(a, QPU_MUX_R1, 2);
}

static inline u32 v3d_fs_fx_build(u64 *out, unsigned index)
{
    qpu_asm_t code = { out, 0u, V3D_FS_FX_MAX_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &code;
    if (index > 3) return 0;
    qa_unif(a, FX_PHASE);
    qa_raw(a, v3d_qpu_load_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);
    qa_mov(a, QPU_COND_ALWAYS, FX_X, QR_R1);
    qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);
    qa_mov(a, QPU_COND_ALWAYS, FX_Y, QR_R1);
    switch (index) {
    case 0: fx_plasma(a); break;
    case 1: fx_checker(a); break;
    case 2: fx_julia(a); break;
    case 3: fx_lens(a); break;
    }
    fx_pack(a, QPU_MUX_B, 3);
    qa_nop(a, QPU_SIG_SB_WAIT);
    qa_raw(a, v3d_qpu_write_tlb_z(QPU_SIG_NONE), -1, -1, false);
    qa_raw(a, v3d_qpu_write_tlb_color(QPU_SIG_NONE), -1, -1, false);
    qa_nop(a, QPU_SIG_PROG_END);
    qa_nop(a, QPU_SIG_NONE);
    qa_raw(a, v3d_qpu_sb_unlock(), -1, -1, false);
    return a->n <= a->cap ? a->n : 0;
}
