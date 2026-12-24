/* drivers/vc/v3d_user_shader.h — what a fragment program from outside the
 * driver may do (cz_v3d_user_shader()).
 *
 * A QPU program can write anywhere in memory (VPM DMA) and read anywhere
 * (uniforms address, TMU), and the V3D has no MMU to stop it.  lib/tgl
 * compiles sketches' shaders without any of that; this looks at every word
 * once more, so that a mistake there costs an error and not the kernel's
 * memory.  Loops are not judged: a program that does not end is reset with
 * the pass timeout. */
#pragma once
#include "v3d_shaders.h"

/* 0, or 1 + the index of the first word that is not allowed. */
static inline u32 v3d_user_check(const u64 *code, u32 words, u32 uniforms)
{
    if (words < 8u)
        return 1u;
    u32 straight = words, unif = 0u, vary = 0u;     /* the first branch or target */
    for (u32 i = 0; i < words; i++) {
        if ((code[i] >> 60) != 15u)
            continue;
        const i32 rel = (i32)(u32)code[i], to = (i32)i + 4 + rel / 8;
        /* relative, no register, links go nowhere, room for the delay slots */
        if (rel % 8 || to < 0 || to >= (i32)words - 3 || i + 6u >= words || !((code[i] >> 51) & 1u) ||
            ((code[i] >> 50) & 1u) || ((code[i] >> 38) & 63u) != QPU_W_NOP || ((code[i] >> 32) & 63u) != QPU_W_NOP)
            return i + 1u;
        if (i < straight) straight = i;
        if ((u32)to < straight) straight = (u32)to;
    }
    for (u32 i = 0; i < words; i++) {
        const u64 w = code[i];
        const u32 sig = (u32)(w >> 60);
        if (sig == 15u)
            continue;
        if (sig != QPU_SIG_NONE && sig != QPU_SIG_SB_WAIT && sig != QPU_SIG_SB_UNLOCK && sig != QPU_SIG_SMALL_IMM &&
            sig != QPU_SIG_LOAD_IMM && sig != QPU_SIG_PROG_END)
            return i + 1u;
        if ((sig == QPU_SIG_PROG_END) != (i == words - 3u))
            return i + 1u;
        for (u32 pipe = 0; pipe < 2u; pipe++) {
            const u32 a = (u32)(w >> (pipe ? 32 : 38)) & 63u;
            if (a == QPU_R_PAYLOAD_W || !(a < 36u || a == QPU_W_NOP || a == QPU_W_TLB_Z || a == QPU_W_TLB_COLOR_ALL || (a >= 52u && a <= 55u)))
                return i + 1u;
        }
        if (sig == QPU_SIG_LOAD_IMM) {
            if ((w >> 57) & 7u)                     /* the semaphore form         */
                return i + 1u;
            continue;
        }
        for (u32 port = 0; port < (sig == QPU_SIG_SMALL_IMM ? 1u : 2u); port++) {
            const u32 r = (u32)(w >> (port ? 12 : 18)) & 63u;
            if (r == QPU_R_UNIF || r == QPU_R_VARY) {
                if (i >= straight || (r == QPU_R_UNIF ? ++unif > uniforms : ++vary > 2u))
                    return i + 1u;
            } else if (r >= 32u && r != QPU_R_NOP) return i + 1u;
        }
    }
    return vary == 2u ? 0u : words;
}
