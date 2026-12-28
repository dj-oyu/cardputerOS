#pragma once
#include "tgl_priv.h"
#include <cz/gl.h>
#include <cz/v3d.h>

#include "gl1.h"
#include "shader.h"

enum { TGL_SHADERS = 8, TGL_TARGETS = 8 };

/* Tokens the frontend does not know. */
enum { TGL_GL_QUAD_STRIP = 8, TGL_GL_POLYGON = 9 };

/* glut.c.  Functions of the sketch are numbers above 0. */
typedef struct { u32 func; i32 value, at; u32 order; } tgl_timer_t;     /* at: ms */
typedef struct { int style, normals; bool inside, tex; } tgl_quadric_t;
typedef struct {
    u32 display, reshape, idle, visible, key[2], special[2];    /* [1]: up    */
    tgl_timer_t timer[16];
    i32 now;                            /* ms: GLUT_ELAPSED_TIME              */
    u32 order, fired;
    bool window, started, shown, dirty, idled, painted, quick;
    int want[2];
    u16 keys[16]; u32 nkeys;
    u32 func; int arg[4];               /* the callback that is due           */
    tgl_quadric_t quad[TGL_NULL]; u32 nquad;
    struct tgl_teapot *teapot;
} tgl_glut_t;

#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
enum { FOX_PASSES = 16 };
typedef struct {
    u32 shader, target, us, bin, render;
} tgl_fox_pass_t;
int tgl_fox_gl_pass(tgl_run_t *r, const sl_prog_t *p, const u32 *u, const sl_bind_t *bind, int target);
void tgl_fox_gl_close(tgl_run_t *r);
#endif

struct tgl_run {
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
    bool fox_trace, fox_gl;
    char fox_error[192];
    void *fox_state;
    cz_gl_ctx_t *fox_output;
    u32 fox_count;
    tgl_fox_pass_t fox_pass[FOX_PASSES];
#endif
    tgl_prog_t *prog;
    tgl_vm_t vm;
    cz_gl_ctx_t *gl;
    tgl_host_t host;
    int  w, h, fps;
    bool gpu, in_begin, perf;
    int  matrix;                        /* 0 modelview, 1 projection, 2 texture */
    int  pushed[3];
    float clear[3], t, dt;
    u32  keys, seed;
    u16 *pixels;                        /* wireframe, or an empty GPU frame   */
    const u16 *shown;
    u16 *spare;                         /* tgl_run_show(): the picture that was sent last */
    u32  sent;                          /* m.drawn then                        */
    bool no_spare;
    u32  shader;                        /* tglShader() in this frame, or 0    */
    tgl_cell_t uniforms[CZ_V3D_RTH_UNIF_COUNT];
    struct tgl_compiler *compiler;
    sl_prog_t *shaders[TGL_SHADERS];    /* tglFragmentShader(): CZ_V3D_FS_USER + i */
    int  target[TGL_TARGETS];           /* tglTarget(): the driver's ids, or 0 */
    sl_bind_t bind, shown_bind;         /* tglTexture(); as it was at tglShader() */
    u32  passes, pass_us, pass_bin, pass_render;        /* tglPass() in this frame */
    u64  opened, call_start, polled, yielded;
    gl1_t gl1;
    tgl_glut_t glut;
    /* metrics */
    tgl_metrics_t m;
    u64  frame_start, second, temp_at;
    u32  second_frames, second_gpu, v3d_hz;
    struct tgl_direct *direct;          /* frames through the DMA chain, or NULL */
};

void tgl_glut_frame(tgl_run_t *r);
void tgl_glut_close(tgl_run_t *r);
/* exit(): the sketch ends without an error. */
void tgl_exit(tgl_vm_t *vm);

/* target.c.  A pass of p into the driver's target, or 0: cz_gl_output(). */
int  tgl_load_shader(const sl_prog_t *p, bool target);      /* for a target, or the screen's */
int  tgl_shader_pass(tgl_run_t *r, const sl_prog_t *p, const u32 *u, const sl_bind_t *bind, int target);
bool tgl_textures_there(tgl_vm_t *vm, const char *name, const sl_prog_t *p, int target);    /* else an error */
void tgl_compiler_close(tgl_run_t *r);
void tgl_targets_close(tgl_run_t *r);

/* direct.c: the recorded frame of `tris` triangles goes to the panel or, the
 * ordinary way, to cz_gl_output().  The triangles, or the V3D's error. */
int  tgl_direct_frame(tgl_run_t *r, int tris);
int  tgl_direct_plain(tgl_run_t *r, int tris);      /* always the ordinary way */
void tgl_direct_pause(tgl_run_t *r);    /* this frame is something else       */
static inline u16 tgl_clear565(const tgl_run_t *r) { return cz_v3d_565(r->clear[0], r->clear[1], r->clear[2]); }

void tgl_wireframe(const cz_gl_frame_info_t *f, u16 *fb, int w, int h);
