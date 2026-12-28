/* Six matched levels per axis. All work after the checker leaves r2 intact. */
#pragma once
#include "training.h"
#include "v3d_rt_heavy_shader.h"

enum { ISSUE_LEVELS = 6, ISSUE_CASES = 4 * ISSUE_LEVELS };
static inline u32 issue_program(u64 *code, unsigned axis, unsigned level)
{
    static const unsigned distance[] = {3, 4, 5, 7, 10, 15};
    static const unsigned mask[] = {0, 4, 8, 16, 32, 64};
    static const unsigned offset[] = {7, 8, 9, 63, 64, 65};
    if (axis >= 4 || level >= ISSUE_LEVELS) return 0;
    u32 n = training_code(code, 1, 0, 0, 0);
    if (n < 6 || n > 64) return 0;
    u64 tail[6];
    for (unsigned i = 0; i < 6; i++) tail[i] = code[n-6+i];
    qpu_asm_t a = {code, n-6, CZ_V3D_USER_MAX_WORDS, -1, -1, 0};
    if (axis == 1) {
        qa_add_c(&a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, QR_R0, FX_X, FX_X);
        qa_ldi_u32(&a, QPU_COND_ALWAYS, QR_R1, mask[level]);
        qa_add_c(&a, QPU_OP_ADD_AND, QPU_COND_ALWAYS, true, QR_NOP, QR_R0, QR_R1);
    }
    if (a.n >= 64) return 0;
    while (a.n < 64) qa_nop(&a, QPU_SIG_NONE);
    for (unsigned block = 0; block < 16; block++) {
        unsigned start = a.n;
        if (axis == 0) {
            for (unsigned j = 0; j < 4; j++) {
                qa_mov(&a, QPU_COND_ALWAYS, QR_SFU_RCP, QR_R3);
                for (unsigned k = 1; k < 16; k++)
                    qa_fadd(&a, QR_R0, QR_R3, k == distance[level] ? QR_R4 : QR_R3);
            }
        } else if (axis == 1) {
            /* Two 40-word arms, each ends with a branch to the same join.
             * The flags survive the scratch adds. */
            qa_raw(&a, v3d_qpu_branch(QPU_BR_ALL_ZS, 40*8), -1, -1, false);
            for (unsigned k = 0; k < 3; k++) qa_nop(&a, QPU_SIG_NONE);
            for (unsigned arm = 0; arm < 2; arm++) {
                for (unsigned k = 0; k < 36; k++) qa_fadd(&a, QR_R0, QR_R3, QR_R3);
                qa_raw(&a, v3d_qpu_branch(QPU_BR_ALWAYS, (arm ? 4 : 44)*8), -1, -1, false);
                for (unsigned k = 0; k < 3; k++) qa_nop(&a, QPU_SIG_NONE);
            }
            for (unsigned k = 0; k < 12; k++) qa_nop(&a, QPU_SIG_NONE);
        } else if (axis == 2) {
            /* Land either side of an eight-word boundary, run 32 words,
             * then rejoin at word 112. All branches are forward. */
            unsigned target = offset[level];
            qa_raw(&a, v3d_qpu_branch(QPU_BR_ALWAYS, (target-4)*8), -1, -1, false);
            for (unsigned k = 1; k < 128; k++) {
                if (k == target+28)
                    qa_raw(&a, v3d_qpu_branch(QPU_BR_ALWAYS, (112-target-32)*8), -1, -1, false);
                else qa_nop(&a, QPU_SIG_NONE);
            }
        } else {
            for (unsigned k = 0; k < 20; k++) {
                int dst = k%5 < level ? QRA(3) : QR_R1;
                qa_fadd(&a, dst, QR_R3, QR_R3);
                qa_fadd(&a, QR_R0, QR_R3, QR_R3);
                qa_fadd(&a, QR_R0, dst, QR_R3);
            }
        }
        unsigned stride[] = {64, 96, 128, 60};
        if (a.n != start + stride[axis]) return 0;
    }
    for (unsigned i = 0; i < 6; i++) qa_raw(&a, tail[i], -1, -1, false);
    return a.n <= a.cap ? a.n : 0;
}
