/* tests/host/v3d/fx_test.h — the fragment programs of FX draws
 * (v3d_fx_shader.h) on the QPU model against OpenGL's formulas in plain C,
 * and the texture layout (v3d_tex.c). */
#pragma once
#include "qpu_sim.h"
#include "v3d_fx_shader.h"
#include <cz/v3d_tex.h>

static u32 fx_seed = 88172645u;
static u32 fx_rnd(u32 n) { fx_seed ^= fx_seed << 13; fx_seed ^= fx_seed >> 17; fx_seed ^= fx_seed << 5; return fx_seed % n; }
static float fx_unit(void) { return (float)fx_rnd(1001) / 1000.0f; }
static float fx_sat(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

typedef struct { uint32_t texel[16], p[2]; float s[16], t[16]; int calls; } fx_tex_t;
static void fx_tmu(void *ctx, const float s[16], const float t[16], const uint32_t p[2], uint32_t out[16])
{
    fx_tex_t *x = ctx;
    memcpy(x->s, s, sizeof(x->s));
    memcpy(x->t, t, sizeof(x->t));
    memcpy(x->p, p, sizeof(x->p));
    memcpy(out, x->texel, sizeof(x->texel));
    x->calls++;
}

static float fx_factor(u32 f, const float *s, const float *d, int k)
{
    switch (f) {
    case CZ_V3D_BLEND_ZERO: return 0;
    case CZ_V3D_BLEND_ONE: return 1;
    case CZ_V3D_BLEND_SRC_COLOR: return s[k];
    case CZ_V3D_BLEND_INV_SRC_COLOR: return 1 - s[k];
    case CZ_V3D_BLEND_DST_COLOR: return d[k];
    case CZ_V3D_BLEND_INV_DST_COLOR: return 1 - d[k];
    case CZ_V3D_BLEND_SRC_ALPHA: return s[3];
    case CZ_V3D_BLEND_INV_SRC_ALPHA: return 1 - s[3];
    case CZ_V3D_BLEND_DST_ALPHA: return d[3];
    case CZ_V3D_BLEND_INV_DST_ALPHA: return 1 - d[3];
    default: return k == 3 ? 1 : fminf(s[3], 1 - d[3]);
    }
}

/* One pixel by the book.  False: the alpha test drops it. */
static bool fx_model(const cz_v3d_gl_fx_t *x, float c[4], const float t[4], const float d[4], float w, float out[4])
{
    const u32 key = x->shader, env = CZ_V3D_FX_ENV(key), fog = CZ_V3D_FX_FOG(key);
    if (key & CZ_V3D_FX_TEX) {
        const bool rgb = key & CZ_V3D_FX_TEX_RGB, a = key & CZ_V3D_FX_TEX_A;
        for (int k = 0; rgb && k < 3; k++) {
            if (env == CZ_V3D_FX_ENV_MODULATE) c[k] *= t[k];
            else if (env == CZ_V3D_FX_ENV_REPLACE) c[k] = t[k];
            else if (env == CZ_V3D_FX_ENV_DECAL) c[k] = c[k] * (1 - t[3]) + t[k] * t[3];
            else if (env == CZ_V3D_FX_ENV_BLEND) c[k] = c[k] * (1 - t[k]) + x->env[k] * t[k];
            else c[k] = fx_sat(c[k] + t[k]);
        }
        if (a && env != CZ_V3D_FX_ENV_DECAL) c[3] = env == CZ_V3D_FX_ENV_REPLACE ? t[3] : c[3] * t[3];
    }
    const float r = x->alpha_ref;
    bool pass = true;
    switch (CZ_V3D_FX_ALPHA(key)) {
    case CZ_V3D_FX_ALPHA_LESS: pass = c[3] < r; break;
    case CZ_V3D_FX_ALPHA_LEQUAL: pass = c[3] <= r; break;
    case CZ_V3D_FX_ALPHA_GREATER: pass = c[3] > r; break;
    case CZ_V3D_FX_ALPHA_GEQUAL: pass = c[3] >= r; break;
    case CZ_V3D_FX_ALPHA_EQUAL: pass = c[3] == r; break;
    case CZ_V3D_FX_ALPHA_NOTEQUAL: pass = c[3] != r; break;
    default: break;
    }
    if (fog) {
        const float v = w * x->fog[0];
        const float f = fx_sat(fog == CZ_V3D_FX_FOG_LINEAR ? x->fog[1] - v : exp2f(fog == CZ_V3D_FX_FOG_EXP ? v : -v * v));
        for (int k = 0; k < 3; k++) c[k] = f * c[k] + (1 - f) * x->fog_rgb[k];
    }
    for (int k = 0; k < 4; k++) {
        float v = c[k];
        if (key & CZ_V3D_FX_BLEND) {
            const float s = v * fx_factor(CZ_V3D_FX_SRC(key), c, d, k), e = d[k] * fx_factor(CZ_V3D_FX_DST(key), c, d, k);
            switch (CZ_V3D_FX_EQ(key)) {
            case CZ_V3D_FX_EQ_ADD: v = s + e; break;
            case CZ_V3D_FX_EQ_SUB: v = s - e; break;
            case CZ_V3D_FX_EQ_REVSUB: v = e - s; break;
            case CZ_V3D_FX_EQ_MIN: v = fminf(v, d[k]); break;
            default: v = fmaxf(v, d[k]); break;
            }
        }
        out[k] = CZ_V3D_FX_MASK(key) >> k & 1 ? d[k] : fx_sat(v);
    }
    return pass;
}

static u32 fx_random_key(void)
{
    u32 key = 0;
    if (fx_rnd(2)) key |= CZ_V3D_FX_TEX | (fx_rnd(3) + 1) << 1 | fx_rnd(5) << 3;
    if ((key & CZ_V3D_FX_TEX) && CZ_V3D_FX_ENV(key) == CZ_V3D_FX_ENV_DECAL) key |= CZ_V3D_FX_TEX_RGB | CZ_V3D_FX_TEX_A;
    if (fx_rnd(2)) key |= fx_rnd(4) << 6;
    if (fx_rnd(2)) key |= fx_rnd(7) << 8;
    if (fx_rnd(3)) key |= CZ_V3D_FX_BLEND | fx_rnd(11) << 12 | fx_rnd(10) << 16 | (fx_rnd(3) ? 0 : fx_rnd(5)) << 20;
    if (!fx_rnd(3)) key |= fx_rnd(16) << 23;
    return key;
}

static void fx_shader_tests(void)
{
    static u64 code[V3D_FX_MAX_WORDS * 2];
    static qsim_t q;
    static fx_tex_t tex;
    u32 longest = 0, bad = 0;
    for (int n = 0; n < 6000 && bad < 5; n++) {
        cz_v3d_gl_fx_t x;
        memset(&x, 0, sizeof(x));
        x.shader = n ? fx_random_key() : 0;
        const u32 key = x.shader, fog = CZ_V3D_FX_FOG(key);
        x.fog[0] = fog == CZ_V3D_FX_FOG_LINEAR ? 0.2f : fog == CZ_V3D_FX_FOG_EXP ? -0.4f : 0.3f;
        x.fog[1] = 1.3f;
        x.alpha_ref = (float)fx_rnd(5) / 4.0f;
        for (int k = 0; k < 3; k++) { x.fog_rgb[k] = fx_unit(); x.env[k] = fx_unit(); }
        const u32 words = v3d_fx_build(code, key);
        longest = CZ_MAX(longest, words);
        u32 unif[V3D_FX_MAX_UNIF];
        const u32 p[2] = { 0x1000u, 0x2000u }, nu = v3d_fx_uniforms(&x, p, unif);
        memset(&q, 0, sizeof(q));
        memset(&tex, 0, sizeof(tex));
        q.code = code; q.words = words;
        q.unif = unif; q.unif_words = nu;
        q.tmu = fx_tmu; q.tmu_ctx = &tex;
        q.payload = 1;
        float want[6][16];
        for (int l = 0; l < 16; l++) {
            q.w[l] = 0.5f + fx_unit() * 6.0f;
            q.z[l] = fx_unit();
            q.dst[l] = fx_rnd(~0u) ^ fx_rnd(65536) << 16;
            tex.texel[l] = fx_rnd(~0u) ^ fx_rnd(65536) << 16;
            for (int k = 0; k < 6; k++) {           /* value = vary * W + C */
                want[k][l] = k == 3 && fx_rnd(2) ? (float)fx_rnd(5) / 4.0f : fx_unit();
                q.vary_c[k][l] = 0;
                q.vary[k][l] = want[k][l] / q.w[l];
            }
        }
        const int rc = qsim_run(&q, 2000);
        CHECK(rc == 0 && words <= V3D_FX_MAX_WORDS && nu <= V3D_FX_MAX_UNIF, "fx %08x: %s (%u words, %u uniforms)", key, q.err, words, nu);
        if (rc) { bad++; continue; }
        const bool color = CZ_V3D_FX_MASK(key) != 15u;
        for (int l = 0; l < 16; l++) {
            float c[4], t[4], d[4], out[4];
            for (int k = 0; k < 4; k++) {
                c[k] = q.vary[k][l] * q.w[l];
                t[k] = (float)(tex.texel[l] >> 8 * k & 255u) / 255.0f;
                d[k] = (float)(q.dst[l] >> 8 * k & 255u) / 255.0f;
            }
            const bool pass = fx_model(&x, c, t, d, q.w[l], out);
            const bool drawn = q.depth_mask >> l & 1u;
            bool same = pass == drawn && (!color || drawn == (q.color_mask >> l & 1u));
            for (int k = 0; k < 4 && same && pass && color; k++)
{
                const float off = (float)(q.color[l] >> 8 * k & 255u) - out[k] * 255.0f;
                same = off > -0.6f && off < 0.8f;   /* the pack rounds up from .25 .. .5 on */
            }
            if (same && (key & CZ_V3D_FX_TEX))
                same = tex.calls == 1 && tex.p[0] == p[0] && tex.p[1] == p[1] && fabsf(tex.s[l] - want[4][l]) < 1e-4f && fabsf(tex.t[l] - want[5][l]) < 1e-4f;
            if (!same) {
                bad++;
                CHECK(0, "fx %08x lane %d: colour %08x, wanted %.1f %.1f %.1f %.1f, pass %d drawn %d", key, l, q.color[l],
                      out[0] * 255, out[1] * 255, out[2] * 255, out[3] * 255, pass, drawn);
                break;
            }
        }
    }
    CHECK(bad == 0, "fx programs: %u wrong", bad);
    printf("  6000 random FX programs do what OpenGL says, the longest is %u words\n", longest);
    /* the vertex shaders: s t in nx ny, alpha in nz */
    for (u32 t = 0; t < 2; t++) {
        cz_v3d_gl_draw_t d;
        memset(&d, 0, sizeof(d));
        for (int k = 0; k < 16; k += 5) d.mvp[k] = 1.0f;
        d.vp[2] = 320; d.vp[3] = 170;
        u32 u[40];
        memset(&q, 0, sizeof(q));
        q.words = v3d_vs_fx_build(code, t);
        q.code = code; q.unif = u; q.unif_words = v3d_gl_uniforms(&d, u);
        const float in[9] = { .5f, .25f, .125f, 3.0f, 4.0f, .75f, .1f, .2f, .3f };
        for (int k = 0; k < 9; k++) for (int l = 0; l < 16; l++) memcpy(&q.vpm[k][l], &in[k], 4);
        const int rc = qsim_run(&q, 2000);
        float o[6];
        for (int k = 0; k < 6; k++) memcpy(&o[k], &q.vpm[3 + k][0], 4);
        CHECK(rc == 0 && q.vpm_writes == (t ? 9 : 7) && o[0] == .1f && o[1] == .2f && o[2] == .3f && o[3] == .75f && (!t || (o[4] == 3.0f && o[5] == 4.0f)),
              "fx vertex shader %u: %s, %d rows", t, q.err, q.vpm_writes);
    }
}

/* Where Mesa's vc4_tiling.c puts a pixel of a T-format level (its comment: 4 KiB
 * tiles, rows in turn left to right and right to left, sub-tiles BL TL TR BR
 * on even rows and TR BR BL TL on odd ones). */
static u32 t_format_byte(u32 x, u32 y, u32 tiles_across)
{
    static const u8 place[2][2][2] = { { { 0, 3 }, { 1, 2 } }, { { 2, 1 }, { 3, 0 } } };       /* [odd][y][x] */
    const u32 row = y / 32, odd = row % 2, col = odd ? tiles_across - 1 - x / 32 : x / 32;
    return (row * tiles_across + col) * 4096 + place[odd][y / 16 % 2][x / 16 % 2] * 1024u +
           (y / 4 % 4 * 4 + x / 4 % 4) * 64 + (y % 4 * 4 + x % 4) * 4;
}

extern void *shim_last_dma;
static void fx_texture_tests(void)
{
    static const u16 sizes[][2] = { { 1, 1 }, { 2, 2 }, { 4, 4 }, { 16, 64 }, { 64, 16 }, { 32, 32 }, { 64, 64 }, { 33, 47 }, { 100, 75 }, { 256, 128 }, { 1024, 8 } };
    static u32 px[256 * 128];
    for (u32 i = 0; i < CZ_ARRAY_SIZE(sizes); i++) {
        const u32 w = sizes[i][0], h = sizes[i][1];
        const int id = cz_v3d_tex_create(w, h);
        CHECK(id > 0, "texture %ux%u: %d", w, h, id);
        if (id <= 0) continue;
        u32 levels = 0, bad = 0, total = 0;
        for (u32 s = 1; s < CZ_MAX(w, h) * 2; s *= 2) levels++;
        CHECK(cz_v3d_tex_levels(id) == levels, "%ux%u: %u levels", w, h, cz_v3d_tex_levels(id));
        for (int pass = 0; pass < 2; pass++)        /* every pixel of every level has its own place */
            for (u32 l = 0; l < levels; l++) {
                u32 lw, lh;
                cz_v3d_tex_size(id, l, &lw, &lh);
                if (!pass) for (u32 k = 0; k < lw * lh; k++) px[k] = l << 24 | (k + 1);
                if (!pass) CHECK(!cz_v3d_tex_write(id, l, 0, 0, lw, lh, px, lw), "write");
                else for (u32 k = 0; k < lw * lh; k++, total++) bad += cz_v3d_tex_pixel(id, l, k % lw, k / lw) != (l << 24 | (k + 1));
            }
        CHECK(!bad, "%ux%u: %u of %u pixels overwritten", w, h, bad, total);
        u32 p[2];
        CHECK(cz_v3d_tex_config(id, CZ_V3D_TEX_MODE(CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_MIRROR, CZ_V3D_TEX_LINEAR_MIP_LINEAR, true), p), "config");
        CHECK((p[0] & 4095u) == levels - 1 && p[1] == ((h & 2047) << 20 | (w & 2047) << 8 | 1u << 7 | 5u << 4 | 2u << 2 | 1u), "%ux%u: words %08x %08x", w, h, p[0], p[1]);
        if (w == 256) {
            const u8 *at = (const u8 *)shim_last_dma + (((p[0] & ~4095u) - CZ_PHYS_TO_BUS(shim_last_dma)) & 0x3fffffffu);
            for (u32 k = 0; k < w * h; k++) { u32 v; memcpy(&v, at + t_format_byte(k % w, k / w, w / 32), 4); bad += v != k + 1; }
            CHECK(!bad, "T format: %u pixels elsewhere", bad);
        }
        cz_v3d_tex_free(id);
        CHECK(!cz_v3d_tex_levels(id), "freed");
    }
    const int id = cz_v3d_tex_create(4, 4);
    for (u32 k = 0; k < 16; k++) px[k] = k % 4 < 2 ? 0xff0000ffu : 0xffff0000u;
    cz_v3d_tex_write(id, 0, 0, 0, 4, 4, px, 4);
    cz_v3d_tex_build_levels(id);
    CHECK(cz_v3d_tex_pixel(id, 1, 0, 0) == 0xff0000ffu && cz_v3d_tex_pixel(id, 1, 1, 1) == 0xffff0000u && cz_v3d_tex_pixel(id, 2, 0, 0) == 0xff800080u,
          "smaller levels: %08x", cz_v3d_tex_pixel(id, 2, 0, 0));
    CHECK(cz_v3d_tex_write(id, 0, 2, 0, 3, 1, px, 3) == -CZ_EINVAL && cz_v3d_tex_create(0, 4) == -CZ_EINVAL && cz_v3d_tex_create(2000, 4) == -CZ_EINVAL, "limits");
    cz_v3d_tex_free(id);
}
