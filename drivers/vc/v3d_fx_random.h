/* Deterministic FX corpus shared by the host oracle and device sweep.
 * Sequence every draw from the generator explicitly, including the host
 * pixel inputs, so evaluation order cannot change the next shader key. */
#pragma once
#include <cz/v3d.h>

enum { FX_RANDOM_SEED = 88172645, FX_RANDOM_COUNT = 6000 };

static inline u32 fx_rnd(u32 *seed, u32 n)
{
    u32 v = *seed;
    v ^= v << 13;
    v ^= v >> 17;
    v ^= v << 5;
    *seed = v;
    return v % n;
}

static inline float fx_unit(u32 *seed) { return (float)fx_rnd(seed, 1001) / 1000.0f; }

static inline u32 fx_random_key(u32 *seed)
{
    u32 key = 0;
    if (fx_rnd(seed, 2)) {
        key = CZ_V3D_FX_TEX | (fx_rnd(seed, 3) + 1) << 1;
        key |= fx_rnd(seed, 5) << 3;
        if (CZ_V3D_FX_ENV(key) == CZ_V3D_FX_ENV_DECAL)
            key |= CZ_V3D_FX_TEX_RGB | CZ_V3D_FX_TEX_A;
    }
    if (fx_rnd(seed, 2)) key |= fx_rnd(seed, 4) << 6;
    if (fx_rnd(seed, 2)) key |= fx_rnd(seed, 7) << 8;
    if (fx_rnd(seed, 3)) {
        key |= CZ_V3D_FX_BLEND | fx_rnd(seed, 11) << 12;
        key |= fx_rnd(seed, 10) << 16;
        if (!fx_rnd(seed, 3)) key |= fx_rnd(seed, 5) << 20;
    }
    if (!fx_rnd(seed, 3)) key |= fx_rnd(seed, 16) << 23;
    return key;
}

typedef struct {
    float w[16], z[16], vary[6][16];
    u32 dst[16], texel[16];
} fx_random_pixels_t;

static inline void fx_random_case(u32 *seed, u32 index, cz_v3d_gl_fx_t *x, fx_random_pixels_t *p)
{
    *x = (cz_v3d_gl_fx_t){0};
    x->shader = index ? fx_random_key(seed) : 0;
    const u32 fog = CZ_V3D_FX_FOG(x->shader);
    x->fog[0] = fog == CZ_V3D_FX_FOG_LINEAR ? 0.2f : fog == CZ_V3D_FX_FOG_EXP ? -0.4f : 0.3f;
    x->fog[1] = 1.3f;
    x->alpha_ref = (float)fx_rnd(seed, 5) / 4.0f;
    for (int k = 0; k < 3; k++) {
        x->fog_rgb[k] = fx_unit(seed);
        x->env[k] = fx_unit(seed);
    }
    for (int l = 0; l < 16; l++) {
        p->w[l] = 0.5f + fx_unit(seed) * 6.0f;
        p->z[l] = fx_unit(seed);
        p->dst[l] = fx_rnd(seed, ~0u);
        p->dst[l] ^= fx_rnd(seed, 65536) << 16;
        p->texel[l] = fx_rnd(seed, ~0u);
        p->texel[l] ^= fx_rnd(seed, 65536) << 16;
        for (int k = 0; k < 6; k++)
            p->vary[k][l] = k == 3 && fx_rnd(seed, 2) ? (float)fx_rnd(seed, 5) / 4.0f : fx_unit(seed);
    }
}
