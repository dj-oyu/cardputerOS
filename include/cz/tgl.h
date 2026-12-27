/* cz/tgl.h — TinyGL sketches: build and run C source on the device.
 *
 * A sketch is one C file that defines `void draw(float t)` (and, optionally,
 * `void setup(void)`), or a GLUT program with main().  tgl_compile() turns it into register code; the VM runs it
 * with every pointer checked, so a wrong sketch ends with a line number and
 * not with a kernel panic.  The gl* calls go to TinyGL (cz/gl.h) and the V3D.
 * Language, functions and tools: docs/modules/tgl.md. */
#pragma once
#include <cz/types.h>

typedef struct {
    int  line, col;                 /* 1-based; line 0 = no position          */
    char msg[120];
} tgl_error_t;

/* ---- compiler (lib/tgl/compile.c) ----------------------------------------- */
#define TGL_SOURCE_MAX (256u << 10)
typedef struct tgl_prog tgl_prog_t;
/* NULL and *err on failure. */
tgl_prog_t *tgl_compile(const char *src, size_t len, tgl_error_t *err);
void        tgl_prog_free(tgl_prog_t *p);

/* One entry of the function and constant list (`tgl api`, completion). */
typedef struct {
    const char *name;
    const char *decl;               /* "void glVertex3f(float x, float y, float z)" */
} tgl_api_t;
const tgl_api_t *tgl_api(int index);     /* NULL past the end */
const tgl_api_t *tgl_glsl_api(int index);        /* the same for the text of tglFragmentShader() */

/* ---- running sketch (lib/tgl/run.c) ---------------------------------------- */
typedef struct {
    u32 frames;
    u32 fps_x10;                    /* over the last second                   */
    u32 period_us;                  /* last frame, start to start             */
    u32 script_us;                  /* draw(): the C code and vertex upload     */
    u32 bin_us, render_us;          /* the V3D's two passes                   */
    u32 gpu_us;                     /* the whole submit, waits included       */
    u32 v3d_permille;               /* time with a V3D pass running           */
    i32 qpu_permille;               /* QPU cycles not idle while rendering; -1 unknown */
    u32 triangles, vertices, draws;
    u32 dropped;                    /* vertices beyond a hardware limit       */
    u32 cpu_permille;               /* core 0, whole system                   */
    i32 temp_mc;                    /* SoC, milli degrees C; -1 unknown       */
    u32 mem_bytes, code_bytes;      /* the sketch's memory and code           */
    bool gpu;                       /* false: no V3D, wireframe picture       */
    bool native;                    /* the sketch runs as machine code        */
    u32 drawn;                      /* frames not left as they were (GLUT without a redisplay) */
} tgl_metrics_t;

typedef struct {
    /* Called about every millisecond of sketch time.  Non-zero stops it. */
    int  (*poll)(void *user);
    void (*print)(void *user, const char *s, size_t n);     /* printf output  */
    void *user;
    u32  frame_limit_ms;            /* one setup() / draw() call; 0 = 2000     */
    bool interpret;                 /* no machine code: the register VM        */
} tgl_host_t;

enum {                              /* tglKey(): held keys                    */
    TGL_KEY_LEFT = 1, TGL_KEY_RIGHT = 2, TGL_KEY_UP = 4, TGL_KEY_DOWN = 8,
    TGL_KEY_ENTER = 16,
};

typedef struct tgl_run tgl_run_t;
/* Compile, create the GL context and call setup().  NULL and *err on failure.
 * Only one sketch runs at a time ("busy"): there is one V3D. */
tgl_run_t *tgl_run_open(const char *src, size_t len, int w, int h,
                        const tgl_host_t *host, tgl_error_t *err);
/* One frame at time t (seconds).  0, or -1 and *err. */
int        tgl_run_frame(tgl_run_t *r, float t, u32 keys, tgl_error_t *err);
const u16 *tgl_run_pixels(tgl_run_t *r);           /* w * h RGB565            */
/* The last frame full screen, sent from the V3D's memory without a copy
 * (cz_gfx_direct()).  Nothing is sent when no new one was drawn.  False: not
 * possible now, blit tgl_run_pixels() and present. */
bool       tgl_run_show(tgl_run_t *r);
void       tgl_run_metrics(tgl_run_t *r, tgl_metrics_t *m);
int        tgl_run_fps(tgl_run_t *r);              /* what the sketch asked for */
/* Call before a frame.  On: once some frames in a row had the same vertices,
 * draws and clear colour, and only matrices or light moved, the V3D
 * and DMA draw and show them full screen by themselves (cz/v3d_chain.h).
 * While tgl_run_direct_active() the caller paints nothing, and turns this off
 * before it does or when the display goes off; tgl_run_pixels() is then the
 * last frame.  Any other frame goes the ordinary way.  320x170 only. */
void       tgl_run_direct(tgl_run_t *r, bool on);
bool       tgl_run_direct_active(const tgl_run_t *r);
void       tgl_run_close(tgl_run_t *r);
bool       tgl_stopped(const tgl_error_t *err);    /* poll() ended it          */
bool       tgl_ended(const tgl_error_t *err);      /* exit(): not a mistake    */
/* GLUT programs.  A key for glutKeyboardFunc() (a character) or, special, for
 * glutSpecialFunc() (GLUT_KEY_*); seen in the next frame. */
void       tgl_run_key(tgl_run_t *r, int key, bool special, bool down);
bool       tgl_run_wants_keys(const tgl_run_t *r);  /* it has glutKeyboardFunc() */
/* No timer, idle function or redisplay: the next frame needs a key first. */
bool       tgl_run_waiting(const tgl_run_t *r);

/* ---- front ends ------------------------------------------------------------ */
/* Full-screen preview on the calling app's thread.  1: compile or run time
 * error in *err, 0: the user went back (Esc), -1: HOME, the app must quit. */
int tgl_preview(const char *path, const char *src, size_t len, tgl_error_t *err);
/* Run frames off screen and report as JSON (the `tgl` command and
 * globalThis.tglRun of the JS runtime).  shot: PNG path or NULL. Returns the
 * exit status 0/1; out is always a complete JSON object. */
int tgl_report(const char *src, size_t len, int frames, const char *shot,
               int (*poll)(void *), void *user, char *out, size_t cap);
int tgl_write_png(const char *path, const u16 *px, int w, int h);

/* One native screen pass using the sketch shader language. The caller owns
 * the V3D lock, the input texture and the output (DMA memory on hardware). */
typedef struct tgl_filter tgl_filter_t;
tgl_filter_t *tgl_filter_open(const char *source,size_t length,tgl_error_t *err);
void tgl_filter_close(tgl_filter_t *filter);
/* Optional second sampler and RGBA render target. A zero target selects RGB565. */
bool tgl_filter_draw(tgl_filter_t *filter,bool gpu,int texture,int second,int target,const float *values,
                     u32 count,float time,u16 *pixels,int width,int height);
