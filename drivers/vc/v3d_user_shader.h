/* drivers/vc/v3d_user_shader.h — what a fragment program from outside the
 * driver may do (cz_v3d_user_shader()).
 *
 * A QPU program can write anywhere in memory (VPM DMA) and read anywhere
 * (uniforms address, TMU), and the V3D has no MMU to stop it.  lib/tgl
 * compiles sketches' shaders without any of that; this looks at every word
 * once more, so that a mistake there costs an error and not the kernel's
 * memory.  Loops are not judged: a program that does not end is reset with
 * the pass timeout.
 *
 * A texture lookup is safe because the driver says which texture: the writes
 * to TMU0_T and TMU0_S each take the next word of the uniforms, where the
 * driver has put its place and size, and any coordinate stays inside.  A
 * write to S alone would read memory at the address given, and a lookup that
 * takes another word would do the same; so all of them must run exactly once,
 * in order, after the program's own uniforms. */
#pragma once
#include "v3d_shaders.h"

/* 0, or 1 + the index of the first word that is not allowed. */
static inline u32 v3d_user_check(const u64 *code, u32 words, u32 uniforms, u32 lookups)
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
    u32 set = 0u, sent = 0u, got = 0u, last = 0u, busy = 0u;    /* writes to T, to S, loads; the last of these; the end of a branch's reach */
    for (u32 i = 0; i < words; i++) {
        const u64 w = code[i];
        const u32 sig = (u32)(w >> 60);
        if (sig == 15u) {                           /* repeated or jumped over: no lookups */
            const i32 to = (i32)i + 4 + (i32)(u32)w / 8;
            if (to <= (i32)i && set && (i32)last >= to)
                return i + 1u;
            const u32 end = to > (i32)i + 4 ? (u32)to : i + 4u;
            if (end > busy) busy = end;
            continue;
        }
        if (sig == 10u) {                           /* load from TMU0           */
            if (i < busy || got >= sent)
                return i + 1u;
            got++;
            last = i;
        } else if (sig != QPU_SIG_NONE && sig != QPU_SIG_SB_WAIT && sig != QPU_SIG_SB_UNLOCK && sig != QPU_SIG_SMALL_IMM &&
            sig != QPU_SIG_LOAD_IMM && sig != QPU_SIG_PROG_END)
            return i + 1u;
        if ((sig == QPU_SIG_PROG_END) != (i == words - 3u))
            return i + 1u;
        for (u32 pipe = 0; pipe < 2u; pipe++) {
            const u32 a = (u32)(w >> (pipe ? 32 : 38)) & 63u;
            if (lookups && (a == 56u || a == 57u)) {        /* TMU0_S, TMU0_T   */
                const bool reads = ((w >> 18) & 63u) == QPU_R_UNIF || (sig != QPU_SIG_SMALL_IMM && ((w >> 12) & 63u) == QPU_R_UNIF);
                if (i < busy || (sig != QPU_SIG_NONE && sig != QPU_SIG_SMALL_IMM) || ((w >> (pipe ? 46 : 49)) & 7u) != QPU_COND_ALWAYS ||
                    reads || unif != uniforms || (set && last == i) || (a == 57u ? set != sent || set >= lookups : set != sent + 1u))
                    return i + 1u;
                if (a == 57u) set++;
                else sent++;
                last = i;
                continue;
            }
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
    return vary == 2u && set == lookups && sent == lookups && got == lookups ? 0u : words;
}
