/* VC4 standalone vector-add kernel. One body is equivalent to the QPU
 * Lab vadd probe. Unroll a bounded number of bodies per firmware request.
 * The two uniforms per body point at a pair of input rows and an output row.
 * Each DMA is drained before its two VPM rows can be reused. */
#pragma once
#include "v3d_raytrace_shader.h"
#include "vector_ops.h"

enum { VADD_LANES = 16, VADD_ROWS = 64, VADD_BODY = 17, VADD_END = 4,
       VADD_WORDS = VADD_ROWS * VADD_BODY + VADD_END };

static inline void vadd_move(qpu_asm_t *a, u32 dst, bool swap, u32 mux, u32 src)
{
    v3d_qpu_msf_t op = v3d_qpu_idle_pair(QPU_SIG_NONE);
    op.op_add = QPU_OP_ADD_OR;
    op.cond_add = QPU_COND_ALWAYS;
    op.waddr_add = dst;
    op.ws = swap;
    op.mux_add_a = op.mux_add_b = mux;
    if (mux == QPU_MUX_A) op.raddr_a = src;
    if (mux == QPU_MUX_B) op.raddr_b = src;
    qa_raw(a, v3d_qpu_msf(&op), dst < 32 ? (int)dst : -1, -1, false);
}

/* Read separate contiguous SSBOs directly. Each block uses adjacent VPM
 * stripes for A and B. Its three uniforms are A, B, destination bus addresses.
 * AG100-R tables 32-36. SRQ completion replaces the firmware IRQ. */
enum { SHARED_BLOCKS = 40, SHARED_ROWS = 8,
       SHARED_WORDS = SHARED_BLOCKS * (24 + 5 * SHARED_ROWS) + 4 };

/* The hardware mutex covers DMA setup through WAIT. VPM FIFO reads and
 * writes use a private row range. RA16 holds the current output pointer
 * while the next input address is consumed from the uniform FIFO. */
static inline unsigned vadd_op_build(u64 *code, unsigned blocks, unsigned rows,
                                     unsigned base, bool multi, bool overlap, vc_vec_op op)
{
    static const u8 add_ops[VC_VEC_COUNT] = {
        [VC_VEC_ADD] = QPU_OP_ADD_FADD, [VC_VEC_SUB] = QPU_OP_ADD_FSUB,
        [VC_VEC_MIN] = QPU_OP_ADD_FMIN, [VC_VEC_MAX] = QPU_OP_ADD_FMAX,
        [VC_VEC_AND] = QPU_OP_ADD_AND, [VC_VEC_OR] = QPU_OP_ADD_OR, [VC_VEC_XOR] = QPU_OP_ADD_XOR
    };
    if (!code || (unsigned)op >= VC_VEC_COUNT ||
        !blocks || blocks > SHARED_BLOCKS || !rows || rows > SHARED_ROWS ||
        base > 64 - 2 * rows) return 0;
    enum { VPM = 48, SETUP = 49, DMA = 50, MUTEX = 51, OUT_ADDR = 16 };
    qpu_asm_t a = {code, 0, SHARED_WORDS, -1, -1, 0};
    for (unsigned b = 0; b < blocks; b++) {
        bool ahead = overlap && b + 1 < blocks;
        if (multi) vadd_move(&a, QPU_W_NOP, false, QPU_MUX_A, MUTEX);
        for (unsigned k = (overlap && b) ? 1 : 0; k < 2; k++) {
            u32 setup = 0x83001000u | (rows << 16) | ((base + k * rows) << 4);
            qa_raw(&a, v3d_qpu_ldi(SETUP, false, QPU_COND_ALWAYS, setup), -1, -1, false);
            vadd_move(&a, DMA, false, QPU_MUX_A, QPU_R_UNIF);
            vadd_move(&a, QPU_W_NOP, false, QPU_MUX_A, DMA);
        }
        if (multi) vadd_move(&a, MUTEX, false, QPU_MUX_R0, 0);
        qa_raw(&a, v3d_qpu_ldi(SETUP, false, QPU_COND_ALWAYS,
                              /* Four-bit NUM encodes 16 vectors as zero. */
                              ((2 * rows & 15u) << 20) | 0x1a00u | base), -1, -1, false);
        for (unsigned i = 0; i < 3; i++) qa_nop(&a, QPU_SIG_NONE);
        for (unsigned i = 0; i < 2 * rows; i++)
            vadd_move(&a, i, false, QPU_MUX_A, VPM);
        unsigned dst = base + (overlap ? rows : 0);
        if (ahead) {
            /* Both stripes are now in registers. Refill A during the
             * current operations, writing results into B. Drain both engines
             * before the next iteration overwrites B. */
            vadd_move(&a, OUT_ADDR, false, QPU_MUX_A, QPU_R_UNIF);
            if (multi) vadd_move(&a, QPU_W_NOP, false, QPU_MUX_A, MUTEX);
            u32 setup = 0x83001000u | (rows << 16) | (base << 4);
            qa_raw(&a, v3d_qpu_ldi(SETUP, false, QPU_COND_ALWAYS, setup), -1, -1, false);
            vadd_move(&a, DMA, false, QPU_MUX_A, QPU_R_UNIF);
        }
        qa_raw(&a, v3d_qpu_ldi(SETUP, true, QPU_COND_ALWAYS, 0x1a00u | dst), -1, -1, false);
        for (unsigned i = 0; i < rows; i++) {
            qa_mov(&a, QPU_COND_ALWAYS, QR_R0, QRA(i));
            if (op == VC_VEC_MUL)
                qa_fmul(&a, QR_R0, QR_R0, QRA(i + rows));
            else
                qa_add_c(&a, add_ops[op], QPU_COND_ALWAYS, false, QR_R0, QR_R0, QRA(i + rows));
            vadd_move(&a, VPM, true, QPU_MUX_R0, 0);
        }
        if (multi && !ahead) vadd_move(&a, QPU_W_NOP, false, QPU_MUX_A, MUTEX);
        qa_raw(&a, v3d_qpu_ldi(SETUP, true, QPU_COND_ALWAYS, 0xc0000000u), -1, -1, false);
        qa_raw(&a, v3d_qpu_ldi(SETUP, true, QPU_COND_ALWAYS,
                              0x80104000u | (rows << 23) | (dst << 7)), -1, -1, false);
        vadd_move(&a, DMA, true, QPU_MUX_A, ahead ? OUT_ADDR : QPU_R_UNIF);
        if (ahead) vadd_move(&a, QPU_W_NOP, false, QPU_MUX_A, DMA);
        vadd_move(&a, QPU_W_NOP, false, QPU_MUX_B, DMA);
        if (multi) vadd_move(&a, MUTEX, false, QPU_MUX_R0, 0);
    }
    qa_nop(&a, QPU_SIG_PROG_END);
    qa_nop(&a, QPU_SIG_NONE);
    qa_nop(&a, QPU_SIG_NONE);
    return a.n <= a.cap ? a.n : 0;
}

static inline unsigned vadd_worker_build(u64 *code, unsigned blocks, unsigned rows,
                                         unsigned base, bool multi, bool overlap)
{
    return vadd_op_build(code, blocks, rows, base, multi, overlap, VC_VEC_ADD);
}

static inline unsigned vadd_shared_build(u64 *code, unsigned blocks, unsigned rows)
{
    return vadd_worker_build(code, blocks, rows, 0, false, false);
}

static inline unsigned vadd_build(u64 *code, unsigned rows)
{
    if (!rows || rows > VADD_ROWS) return 0;
    enum { IRQ = 38, VPM = 48, SETUP = 49, DMA = 50 };
    qpu_asm_t a = {code, 0, VADD_WORDS, -1, -1, 0};
    for (unsigned i = 0; i < rows; ++i) {
        /* Horizontal FP32, MPITCH 64 bytes, 2 rows of 16 words. */
        qa_raw(&a, v3d_qpu_ldi(SETUP, false, QPU_COND_ALWAYS, 0x83021000u), -1, -1, false);
        vadd_move(&a, DMA, false, QPU_MUX_A, QPU_R_UNIF);
        vadd_move(&a, QPU_W_NOP, false, QPU_MUX_A, DMA);
        qa_raw(&a, v3d_qpu_ldi(SETUP, false, QPU_COND_ALWAYS, 0x201a00u), -1, -1, false);
        for (int j = 0; j < 3; ++j) qa_nop(&a, QPU_SIG_NONE);
        vadd_move(&a, 0, false, QPU_MUX_A, VPM);
        vadd_move(&a, 1, false, QPU_MUX_A, VPM);
        qa_nop(&a, QPU_SIG_NONE);
        qa_mov(&a, QPU_COND_ALWAYS, QR_R0, QRA(0));
        qa_fadd(&a, QR_R0, QR_R0, QRA(1));
        qa_raw(&a, v3d_qpu_ldi(SETUP, true, QPU_COND_ALWAYS, 0x1a00u), -1, -1, false);
        vadd_move(&a, VPM, true, QPU_MUX_R0, 0);
        qa_raw(&a, v3d_qpu_ldi(SETUP, true, QPU_COND_ALWAYS, 0x80904000u), -1, -1, false);
        vadd_move(&a, DMA, true, QPU_MUX_A, QPU_R_UNIF);
        vadd_move(&a, QPU_W_NOP, false, QPU_MUX_B, DMA);
    }
    qa_raw(&a, v3d_qpu_ldi(IRQ, false, QPU_COND_ALWAYS, 1), -1, -1, false);
    qa_nop(&a, QPU_SIG_PROG_END);
    qa_nop(&a, QPU_SIG_NONE);
    qa_nop(&a, QPU_SIG_NONE);
    return a.n == rows * VADD_BODY + VADD_END ? a.n : 0;
}
