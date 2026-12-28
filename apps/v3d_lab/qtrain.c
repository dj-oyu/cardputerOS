/* Expand the lab's four procedural effects into long, replayable fragment
 * workloads. Extra arithmetic and samples leave the packed colour in r2
 * alone. No user-provided programs, addresses or counts. */
#if defined(CZ_LAB_SWEEP) && defined(CZ_V3D_STALL_BENCH)
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/v3d.h>
#include <cz/v3d_tex.h>
#include <cz/v3d_stall.h>
#include "training.h"

static int qtrain(cz_tty_t *tty, int argc, char **argv)
{
    (void)argv;
    static bool busy;
    static u64 code[CZ_V3D_USER_MAX_WORDS];
    static const u32 extra[] = {0, 128, 384, 512, 768, 1024, 1536, 2048, 2688, 3200};
    static const u8 samples[] = {0, 1, 4, 4, 8, 8};
    static const u8 gap[] = {0, 0, 0, 16, 4, 24};
    const u8 units[8] = {0};
    if (busy || argc != 1 || cz_platform() != CZ_PLATFORM_HW || cz_v3d_init()) return 1;
    busy = true;
    int texture = cz_v3d_target_create(128, 128);
    int targets[] = {cz_v3d_target_create(96, 64), cz_v3d_target_create(256, 128)};
    int rc = texture <= 0 || targets[0] <= 0 || targets[1] <= 0;
    unsigned count = 0;
    for (unsigned i = 0; !rc && i < CZ_ARRAY_SIZE(extra); i++) {
        for (unsigned j = 0; !rc && j < CZ_ARRAY_SIZE(samples); j++) {
            unsigned effect = (i+j)%4;
            u32 n = training_code(code, effect, extra[i], samples[j], gap[j]);
            for (unsigned k = 0; !rc && k < 2; k++) {
                const u32 phase = v3d_f32_bits(.25f);
                cz_v3d_pass_t pass = { .target = targets[k], .uniforms = &phase, .num_uniforms = 1,
                                       .tex = {texture}, .linear = {true} };
                cz_v3d_stall_t st;
                cz_v3d_lock();
                rc = cz_v3d_user_shader_tex(code, n, 1, units, samples[j]);
                if (!rc) {
                    cz_v3d_stall_begin(&st, 1, NULL);
                    rc = cz_v3d_user_pass(&pass, NULL);
                    if (cz_v3d_stall_end() != 1) rc = -CZ_EIO;
                }
                cz_v3d_unlock();
                if (rc) break;
                cz_tty_printf(tty, "qtrain i=%u effect=%u words=%u tex=%u gap=%u counts=",
                              count++, effect, n, samples[j], gap[j]);
                for (unsigned c = 0; c < 16; c++)
                    cz_tty_printf(tty, "%s%u", c ? "," : "", st.render[c]);
                cz_tty_printf(tty, "\n");
                cz_sleep_ms(2);
            }
        }
    }
    if (texture > 0) cz_v3d_tex_free(texture);
    for (unsigned k = 0; k < 2; k++) if (targets[k] > 0) cz_v3d_tex_free(targets[k]);
    cz_tty_printf(tty, "qtrain done=%u rc=%d\n", count, rc);
    busy = false;
    return rc ? 1 : 0;
}
CZ_SHELL_CMD(qtrain, "qtrain - vary lab fragment code length and TMU spacing", qtrain);
#endif
