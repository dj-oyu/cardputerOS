/* Internal test controls, deliberately outside the GL ABI. */
#pragma once
#include <cz/webgl.h>
typedef struct {
    u32 draws, direct, cs, vs, fs;
    int error;
} gl_native_stats;
const float *cz_webgl_probe_z(cz_gl_ctx_t *c);
gl_native_stats cz_webgl_probe_native(cz_gl_ctx_t *ctx, bool reference);
