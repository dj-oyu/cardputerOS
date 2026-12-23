#pragma once
#include "tgl_priv.h"
#include <cz/gl.h>
#include <cz/v3d.h>

/* Tokens the frontend does not know. */
enum { TGL_GL_QUAD_STRIP = 8, TGL_GL_POLYGON = 9, TGL_GL_NORMALIZE = 0x0BA1, TGL_GL_COLOR_MATERIAL = 0x0B57 };

struct tgl_run {
    tgl_prog_t *prog;
    tgl_vm_t vm;
    cz_gl_ctx_t *gl;
    tgl_host_t host;
    int  w, h, fps;
    bool gpu, in_begin, perf;
    int  matrix;                        /* 0 modelview, 1 projection          */
    int  pushed[2];
    float clear[3], t, dt;
    u32  keys, seed;
    u16 *pixels;                        /* wireframe, or an empty GPU frame   */
    const u16 *shown;
    u32  shader;                        /* tglShader() in this frame, or 0    */
    tgl_cell_t uniforms[CZ_V3D_RTH_UNIF_COUNT];
    u64  call_start, polled, yielded;
    /* metrics */
    tgl_metrics_t m;
    u64  frame_start, second, temp_at;
    u32  second_frames, second_gpu, v3d_hz;
};

void tgl_wireframe(const cz_gl_frame_info_t *f, u16 *fb, int w, int h);
