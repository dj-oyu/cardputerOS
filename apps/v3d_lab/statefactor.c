/* Matched FX draws. Exhaust all five binary states, then reverse the
 * order to expose drift. The alpha test always passes, so coverage and
 * all vertex inputs stay constant across the complete experiment. */
#if defined(CZ_LAB_SWEEP) && defined(CZ_V3D_STALL_BENCH)
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/v3d.h>
#include <cz/v3d_stall.h>
#include "v3d_fx_shader.h"

enum { SIDE = 128, STATES = 32 };

static u32 shader_key(unsigned state)
{
    u32 key = 0;
    if (state & 1u)
        key |= CZ_V3D_FX_BLEND | (CZ_V3D_BLEND_SRC_ALPHA << 12) |
               (CZ_V3D_BLEND_INV_SRC_ALPHA << 16);
    if (state & 2u) key |= CZ_V3D_FX_FOG_LINEAR << 6;
    if (state & 4u) key |= CZ_V3D_FX_ALPHA_GREATER << 8;
    if (state & 8u) key |= 1u << 23;   /* preserve destination red */
    return key;
}

static int state_draw(cz_tty_t *tty, cz_v3d_frame_t *frame, cz_v3d_gl_draw_t *draw, unsigned i)
{
    unsigned state = i < STATES ? i : 2*STATES - 1 - i;
    draw->fx.zwrite = (state >> 4) & 1u;
    draw->fx.shader = shader_key(state);
    u64 code[V3D_FX_MAX_WORDS];
    u32 words = v3d_fx_build(code, draw->fx.shader), tail = 0;
    if (!words || words > V3D_FX_MAX_WORDS) return -CZ_EIO;
    for (u32 j = 0; j < words; ++j)
        if ((code[j] >> 60) == QPU_SIG_SB_WAIT) tail = words-j;

    cz_v3d_stats_t stats = {0};
    cz_v3d_stall_t trace;
    cz_v3d_lock();
    cz_v3d_stall_begin(&trace, 1, NULL);
    int rc = cz_v3d_submit_frame(frame, &stats);
    int captures = cz_v3d_stall_end();
    cz_v3d_unlock();
    if (rc || captures != 1) return rc ? rc : -CZ_EIO;
    const u32 *c = trace.render;
    cz_tty_printf(tty, "statecase i=%u w=%u h=%u words=%u tex=0 gap=0 tail=%u key=%u state=%u "
                  "counts=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
                  i, SIDE, SIDE, words, tail, draw->fx.shader, state,
                  c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7],
                  c[8], c[9], c[10], c[11], c[12], c[13], c[14], c[15]);
    return 0;
}

static int statesweep(cz_tty_t *tty, int argc, char **argv)
{
    (void)argv;
    if (argc != 1 || cz_platform() != CZ_PLATFORM_HW || cz_v3d_init()) return 1;

    u16 *out = cz_dma_alloc(SIDE*SIDE*sizeof(*out), 64);
    cz_v3d_gl_vertex_t *v = cz_dma_alloc(6*sizeof(*v), 64);
    int rc = out && v ? 0 : -CZ_ENOMEM;
    unsigned done = 0;
    if (!rc) {
        static const u8 corners[6] = {0, 1, 3, 0, 3, 2};
        for (unsigned j = 0; j < 6; ++j) {
            float x = corners[j] & 1, y = corners[j] >> 1;
            v[j] = (cz_v3d_gl_vertex_t){2*x-1, 1-2*y, 0, x, y, .75f, x, y, .5f};
        }
        cz_v3d_gl_draw_t draw = {
            .mode = CZ_V3D_PRIM_TRIANGLES, .how = CZ_V3D_HOW_FX, .count = 6,
            .vp = {0, 0, SIDE, SIDE},
            .fx = {.zfunc = 7, .faces = 3, .clip = {0, 0, SIDE, SIDE},
                   .alpha_ref = .5f, .fog = {.25f, 1.f}, .fog_rgb = {.25f, .5f, .75f}}
        };
        for (int k = 0; k < 16; k += 5) draw.mvp[k] = 1.f;
        cz_v3d_frame_t frame = {
            .w = SIDE, .h = SIDE, .draws = &draw, .num_draws = 1, .gl_verts = v,
            .gl_verts_cap = 6, .store_ms = true, .out_rgb565 = out, .clear_rgb565 = 0x4208
        };
        while (!rc && done < 2*STATES) {
            if (cz_shell_interrupted(tty)) {
                rc = -CZ_ECANCELED;
                break;
            }
            rc = state_draw(tty, &frame, &draw, done);
            if (!rc) ++done;
            cz_sleep_ms(2);
        }
    }
    if (v) cz_dma_free(v);
    if (out) cz_dma_free(out);
    cz_tty_printf(tty, "statesweep done=%u rc=%d\n", done, rc);
    return rc ? 1 : 0;
}

CZ_SHELL_CMD(statesweep, "statesweep - matched blend, fog, alpha, colour mask and depth draws", statesweep);
#endif
