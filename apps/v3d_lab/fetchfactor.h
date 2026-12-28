/* Instruction footprint only. No texture or extra uniform traffic. */
#pragma once
#include "training.h"
#include "v3d_rt_heavy_shader.h"

static const unsigned fetch_sizes[] = {
    1920, 2040, 2048, 2056, 2112, 2232, 2408, 2560, 2918, 3248, 3584, 4096
};
enum { FETCH_CASES = 3 * CZ_ARRAY_SIZE(fetch_sizes) };

static inline u32 fetch_program(u64 *code, unsigned id)
{
    if (id >= FETCH_CASES) return 0;
    unsigned words = fetch_sizes[id/3], path = id%3, arm = words/32*8;
    if (words > CZ_V3D_USER_MAX_WORDS) return 0;
    u32 n = training_code(code, 1, 0, 0, 0);
    if (n < 6 || n > 60) return 0;
    for (unsigned i = 0; i < 6; i++) code[words-6+i] = code[n-6+i];
    qpu_asm_t a = {code, n-6, words-6, -1, -1, 0};
    qa_add_c(&a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, QR_R0, FX_X, FX_X);
    qa_ldi_u32(&a, QPU_COND_ALWAYS, QR_R1, path == 2 ? 4 : 0);
    qa_add_c(&a, QPU_OP_ADD_AND, QPU_COND_ALWAYS, true, QR_NOP, QR_R0, QR_R1);
    if (a.n >= 60) return 0;
    while (a.n < 64) qa_nop(&a, QPU_SIG_NONE);
    while (a.n < words-6) qa_fadd(&a, QR_R0, QR_R3, QR_R3);
    if (path) {
        /* Branch at 60, three delay slots, two equal arms starting at
         * word 64, then a common suffix after an eight-word gap. */
        code[60] = v3d_qpu_branch(QPU_BR_ALL_ZS, arm*8);
        code[64+arm-4] = v3d_qpu_branch(QPU_BR_ALWAYS, (arm+8)*8);
        code[64+2*arm-4] = v3d_qpu_branch(QPU_BR_ALWAYS, 8*8);
    }
    return words;
}
