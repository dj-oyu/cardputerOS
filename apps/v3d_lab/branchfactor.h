/* Keep the checker colour, uniform stream and static code size identical.
 * Level 0 has no branches. Levels 1, 2 and 3 execute 32 conditional branches
 * with respectively 0, 16 (alternating) and 32 taken per SIMD group. */
#pragma once
#include "training.h"
#include "v3d_rt_heavy_shader.h"

static inline u32 branch_program(u64 *code, unsigned level)
{
    enum { BLOCKS = 32, STRIDE = 16, BODY = BLOCKS * STRIDE, TAIL = 6 };
    if (level > 3) return 0;
    u32 n = training_code(code, 1, BODY, 0, 0);
    if (n < BODY + TAIL) return 0;
    for (unsigned i = 0; i < BLOCKS; i++) {
        u32 start = n - TAIL - BODY + i * STRIDE;
        qpu_asm_t a = {code + start, 0, 3, -1, -1, 0};
        /* All lanes set Z. Leave one instruction for the flags to settle. */
        qa_add_c(&a, QPU_OP_ADD_XOR, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QR_R3);
        qa_nop(&a, QPU_SIG_NONE);
        if (level) {
            bool take = level == 3 || (level == 2 && (i & 1u));
            qa_raw(&a, v3d_qpu_branch(take ? QPU_BR_ALL_ZS : QPU_BR_ALL_ZC, 8 * 8),
                   -1, -1, false);
        } else {
            qa_nop(&a, QPU_SIG_NONE);
        }
        if (a.n != 3) return 0;
        /* Offsets 3..5 are the three delay slots. A taken branch skips the
         * eight scratch additions at 6..13 and resumes at 14 in this block.
         * The two remaining additions precede even the final scoreboard wait. */
    }
    return n;
}
