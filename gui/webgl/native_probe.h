/* Internal test controls, deliberately outside the GL ABI. */
#pragma once
#include <cz/gl.h>
typedef struct {
    u32 draws, direct, cs, vs, fs;
    int error;
    u32 submits, rectangles, scalar_draws, feedback_jobs;
    u32 reuse_hits, reuse_checks;
    u32 indexed_elements, indexed_vertices, rejected_triangles, projected_triangles;
} gl_native_stats;
void cz_webgl_probe_force_qpu(cz_gl_ctx_t *ctx, bool force);
void cz_webgl_probe_cpu_coverage(cz_gl_ctx_t *ctx, bool cpu);
const float *cz_webgl_probe_z(cz_gl_ctx_t *c);
gl_native_stats cz_webgl_probe_native(cz_gl_ctx_t *ctx, bool reference);
