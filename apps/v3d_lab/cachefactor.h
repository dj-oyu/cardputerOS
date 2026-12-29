#pragma once
#include "training.h"
#include "v3d_rt_heavy_shader.h"

/* Identical four hot blocks and fixed epilogue. Move only the inner
 * blocks, keeping length, issued words, taken branches and colour fixed.
 * Strides bracket the simulator's 512-word direct-map period. */
static const u32 cache_stride[] = {96, 128, 192, 256, 384, 504, 512, 520, 640, 768, 896, 1024};

static inline u32 cache_program(u64 *code, unsigned level)
{
    enum { BLOCK = 80, END = 3264 };
    if (level >= CZ_ARRAY_SIZE(cache_stride) || END+6 > CZ_V3D_USER_MAX_WORDS) return 0;
    u32 n = training_code(code, 1, 0, 0, 0);
    if (n < 6 || n-6 > BLOCK-4) return 0;
    for (unsigned i = 0; i < 6; i++) code[END+i] = code[n-6+i];
    for (unsigned i = n-6; i < END; i++) code[i] = v3d_qpu_nop(QPU_SIG_NONE);
    for (unsigned i = 0; i < 4; i++) {
        unsigned after = i*cache_stride[level]+BLOCK;
        unsigned target = i == 3 ? END : (i+1)*cache_stride[level];
        code[after-4] = v3d_qpu_branch(QPU_BR_ALWAYS, (target-after)*8);  /* unconditional */
    }
    return END+6;
}
