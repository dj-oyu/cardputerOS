/* Single-invocation evaluation of the same scalar IR as the sketch renderer.
 * The caller maps the two stages' names to their packed offsets at link time.
 * Each concurrent evaluation needs its own scratch. */
#pragma once
#include "shader_stage.h"

typedef struct sl_eval {
    const struct sl_eval *neighbors; /* x and y helper fragments with private scratch */
    float step_x, step_y;
    u32 *scratch;             /* p->nv words, contents need not be initialized */
    const u32 *uniforms;      /* p->uniforms packed scalar values, up to 512 VS / 64 FS */
    const float *input;       /* attributes or interpolated varying scalars */
    float x, y, z, w;         /* gl_FragCoord, w is interpolated reciprocal w */
    float *point_size;        /* optional vertex result */
    float point_coord[2];     /* fragment input, origin at upper left */
    int width, height;
    u32 size[SL_STAGE_UNITS][2];    /* sampler dimensions, default 1 x 1 */
    void (*sample)(void *ctx, unsigned sampler, float s, float t, float rgba[4]);
    void (*cube)(void *ctx, unsigned sampler, float x, float y, float z, float rgba[4]);
    u32 depth[SL_STAGE_UNITS];
    void (*sample_lod)(void *ctx, unsigned sampler, float x, float y, float z, float lod, float rgba[4]);
    void *ctx;
} sl_eval_t;

/* result receives clip position or fragment RGBA. vary_out has room for
 * stage->vary_slots vertex outputs (NULL when unused). Test discard before
 * updating any attachment. false denotes an evaluation error. */
bool sl_eval_stage(const sl_prog_t *p, const sl_stage_t *stage, const sl_eval_t *args,
                   float result[4], float *vary_out, bool *discard);
