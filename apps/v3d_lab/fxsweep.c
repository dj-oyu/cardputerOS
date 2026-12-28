/* The host FX corpus on the real GL path. Only state/keys and the shader
 * builder are identical to the oracle. A fixed texture and interpolated
 * vertices replace the oracle's arbitrary per-lane TMU and TLB results. */
#if defined(CZ_LAB_SWEEP) && defined(CZ_V3D_STALL_BENCH)
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/v3d.h>
#include <cz/v3d_stall.h>
#include <cz/v3d_tex.h>
#include "v3d_fx_shader.h"
#include "v3d_fx_random.h"

static bool fx_arg(const char *p, u32 *out)
{
    if (!*p) return false;
    u32 n = 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        n = 10*n + (u32)(*p-'0');
        if (n > FX_RANDOM_COUNT) return false;
    }
    *out = n;
    return true;
}

enum { MAX_SIDE = 128, TEX_SIDE = 32 };

static int fx_measure(cz_tty_t *tty, u32 start, u32 count, int tex, u16 *out, cz_v3d_gl_vertex_t *v)
{
    u32 row[TEX_SIDE];
    for (u32 y = 0; y < TEX_SIDE; ++y) {
        for (u32 x = 0; x < TEX_SIDE; ++x)
            row[x] = x*8u | y*8u << 8 | (x^y)*8u << 16 | (x+y)*4u << 24;
        int rc = cz_v3d_tex_write(tex, 0, 0, y, TEX_SIDE, 1, row, TEX_SIDE);
        if (rc) return rc;
    }

    cz_v3d_gl_draw_t d = { .mode = CZ_V3D_PRIM_TRIANGLES, .how = CZ_V3D_HOW_FX, .count = 6 };
    for (int k = 0; k < 16; k += 5) d.mvp[k] = 1.f;
    cz_v3d_frame_t frame = { .draws = &d, .num_draws = 1, .gl_verts = v, .gl_verts_cap = 6,
                             .store_ms = true, .out_rgb565 = out, .clear_rgb565 = 0x4208 };
    u32 seed = FX_RANDOM_SEED;
    for (u32 i = 0; i < start + count; ++i) {
        fx_random_pixels_t pixels;
        fx_random_case(&seed, i, &d.fx, &pixels);
        if (!(i % 128u)) {
            cz_sleep_ms(2);
            if (cz_shell_interrupted(tty)) return -CZ_ECANCELED;
        }
        if (i < start) continue;
        u64 code[V3D_FX_MAX_WORDS];
        const u32 key = d.fx.shader, words = v3d_fx_build(code, key);
        if (!words || words > V3D_FX_MAX_WORDS) return -CZ_EIO;
        u32 gap = 0, tail = 0, issued = 0;
        for (u32 j = 0; j < words; j++) {
            const u32 sig = (u32)(code[j] >> 60);
            if (((code[j] >> 38) & 63u) == QPU_W_TMU0_S) issued = j;
            if (sig == QPU_SIG_LOAD_TMU0) gap = j-issued;
            if (sig == QPU_SIG_SB_WAIT) tail = words-j;
        }
        const u32 side = i & 1u ? MAX_SIDE : MAX_SIDE/2;
        frame.w = frame.h = (int)side;
        d.vp[2] = d.vp[3] = (float)side;
        d.fx.zfunc = 7;
        d.fx.zwrite = 1;
        d.fx.faces = 3;
        d.fx.clip[2] = d.fx.clip[3] = (i16)side;
        d.fx.tex = (u32)tex;
        d.fx.tex_mode = CZ_V3D_TEX_MODE(CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_LINEAR, false);
        static const u8 corners[6] = {0, 1, 3, 0, 3, 2};
        for (unsigned j = 0; j < 6; ++j) {
            const unsigned k = corners[j];
            const float u = (float)(k&1), t = (float)(k>>1);
            v[j] = (cz_v3d_gl_vertex_t){2*u-1, 1-2*t, 0, u, t, pixels.vary[3][k],
                                       pixels.vary[0][k], pixels.vary[1][k], pixels.vary[2][k]};
        }
        cz_v3d_stats_t st = {0};
        cz_v3d_stall_t trace;
        cz_v3d_stall_begin(&trace, 1, NULL);
        const int rc = cz_v3d_submit_frame(&frame, &st);
        const int captures = cz_v3d_stall_end();
        if (rc || captures != 1) return rc ? rc : -CZ_EIO;
        const u32 *c = trace.render;
        cz_tty_printf(tty, "fxsample i=%u key=%u w=%u h=%u words=%u tex=%u gap=%u tail=%u us=%u err=%u "
                      "counts=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
                      i, key, side, side, words, key & CZ_V3D_FX_TEX, gap, tail, st.render_us, st.errstat,
                      c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7],
                      c[8], c[9], c[10], c[11], c[12], c[13], c[14], c[15]);
        cz_sleep_ms(2);
        if (cz_shell_interrupted(tty)) return -CZ_ECANCELED;
    }
    return 0;
}

static int fxsweep(cz_tty_t *tty, int argc, char **argv)
{
    u32 start, count;
    if (argc != 3 || !fx_arg(argv[1], &start) || !fx_arg(argv[2], &count) ||
        !count || count > FX_RANDOM_COUNT-start || cz_platform() != CZ_PLATFORM_HW || cz_v3d_init())
        return 1;
    int tex = cz_v3d_tex_create(TEX_SIDE, TEX_SIDE);
    u16 *out = cz_dma_alloc(MAX_SIDE*MAX_SIDE*sizeof(*out), 64);
    cz_v3d_gl_vertex_t *v = cz_dma_alloc(6*sizeof(*v), 64);
    int rc = tex <= 0 || !out || !v ? -CZ_ENOMEM : fx_measure(tty, start, count, tex, out, v);
    if (v) cz_dma_free(v);
    if (out) cz_dma_free(out);
    if (tex > 0) cz_v3d_tex_free(tex);
    cz_tty_printf(tty, "fxsweep start=%u count=%u rc=%d\n", start, count, rc);
    return rc ? 1 : 0;
}

CZ_SHELL_CMD(fxsweep, "fxsweep START COUNT - measure cases 0..5999 from the host FX corpus", fxsweep);
#endif
