/* cz/gl.h — TinyGL Option A: an OpenGL 1.x frontend whose rasterisation backend
   is 100% VideoCore IV V3D hardware (drivers/vc/v3d.c).  There is NO software
   triangle rasterizer here: glVertex3f() transforms/clips/lights on the CPU and
   appends screen-space NV vertices into the DMA-backed V3D vertex buffer, and
   cz_gl_end_frame() submits them to cz_v3d_submit_frame().  Software 2D/3D
   drawing stays ShapoGFX's job (docs/modules/v3d-tinygl.md §3). */
#pragma once
#include <cz/types.h>
#include <cz/v3d.h>

/* ---- GL 1.x tokens ------------------------------------------------------- */
#define GL_MODELVIEW                      0x1700
#define GL_PROJECTION                     0x1701
#define GL_TEXTURE                        0x1702   /* a third stack: cz_gl_matrix() */
#define GL_COLOR_BUFFER_BIT               0x00004000
#define GL_DEPTH_BUFFER_BIT               0x00000100
#define GL_DEPTH_TEST                     0x0B71
#define GL_CULL_FACE                      0x0B44
#define GL_LIGHTING                       0x0BA0
#define GL_LIGHT0                         0x4000
#define GL_TRIANGLES                      0x0004
#define GL_TRIANGLE_STRIP                 0x0005
#define GL_QUADS                          0x0007
#define GL_TRIANGLE_FAN                   0x0006

#define GL_AMBIENT                        0x1200
#define GL_DIFFUSE                        0x1201
#define GL_POSITION                       0x1203   /* vec4: w=0 directional   */

typedef struct cz_gl_ctx cz_gl_ctx_t;

/* ---- context lifecycle --------------------------------------------------- */
cz_gl_ctx_t *cz_gl_create(int w, int h);           /* NULL when V3D is absent */
void         cz_gl_destroy(cz_gl_ctx_t *ctx);
/* Reset vertex accumulation + start a frame (clear state kept from the last). */
void         cz_gl_begin_frame(cz_gl_ctx_t *ctx);
/* Submit everything accumulated since begin_frame to the V3D and blit nothing:
 * the caller shows ctx's RGB565 output itself.  Returns the number of
 * triangles submitted, <0 on a V3D error. */
int          cz_gl_end_frame(cz_gl_ctx_t *ctx, u16 *dst_rgb565);   /* NULL = ctx target */

/* The hardware output buffer (w*h RGB565, DMA) for cz_gfx_blit(). */
const u16 *cz_gl_output(cz_gl_ctx_t *ctx);
/* Between frames: draw into another buffer of cz_dma_alloc(w * h * 2, 64) from
 * now on.  The context frees it at its end; the one it had is the caller's. */
u16        *cz_gl_swap_output(cz_gl_ctx_t *ctx, u16 *px);
int         cz_gl_width(cz_gl_ctx_t *ctx);
int         cz_gl_height(cz_gl_ctx_t *ctx);
/* Where the vertex work runs: on the QPUs (true, the default: the frontend
 * only records object-space vertices, the coordinate and vertex shaders
 * transform and light them, the binner clips them) or on the CPU (false: the
 * frontend transforms, lights and maps every vertex itself and drops those
 * behind the near plane).  Change it between frames. */
void        cz_gl_set_hw_transform(cz_gl_ctx_t *ctx, bool on);
bool        cz_gl_hw_transform(cz_gl_ctx_t *ctx);
/* Triangles accepted by the last cz_gl_end_frame(). */
u32         cz_gl_triangles_last(cz_gl_ctx_t *ctx);

/* A context without V3D hardware: the calls record vertices and draws as for
 * the QPU path, and cz_gl_end_frame() counts the triangles but draws nothing
 * (cz_gl_output() is NULL).  See cz_gl_frame_info(). */
cz_gl_ctx_t *cz_gl_create_recorder(int w, int h);
/* The last frame ended with the vertex work on the QPUs: what the GPU got.
 * Valid until the next cz_gl_begin_frame(). */
typedef struct {
    const cz_v3d_gl_vertex_t *verts;
    const cz_v3d_gl_draw_t   *draws;
    u32 num_verts, num_draws;
    u32 dropped;                    /* vertices beyond the buffer or CZ_V3D_GL_MAX_DRAWS */
} cz_gl_frame_info_t;
void cz_gl_frame_info(cz_gl_ctx_t *ctx, cz_gl_frame_info_t *out);
/* Between frames.  On: as cz_gl_create_recorder(), the vertices go to ordinary
 * memory and end_frame draws nothing; the state is kept.  0 or -CZ_ENOMEM. */
int  cz_gl_set_recording(cz_gl_ctx_t *ctx, bool on);
/* Give GL_LIGHT0's direction unit length (after a GL_POSITION with w != 0). */
void cz_gl_normalize_light(cz_gl_ctx_t *ctx);

/* ---- for a layer with more of OpenGL on top (lib/tgl/gl1.c) --------------- */
/* The current matrix of a stack: 0 modelview, 1 projection, 2 texture. */
float *cz_gl_matrix(cz_gl_ctx_t *ctx, int which);
/* 3x3 for normals, from a modelview matrix. */
void   cz_gl_normal_matrix(const float *modelview, float *n9);
/* No vertices yet in this frame / forget those there are. */
bool   cz_gl_empty(cz_gl_ctx_t *ctx);
void   cz_gl_restart(cz_gl_ctx_t *ctx);
/* The state glVertex3f() draws with, all at once.  A new draw starts only when
 * something is different. */
typedef struct {
    bool  lit, depth_test, cull_back, less;
    float dir[3], amb[3], diff[3];
} cz_gl_state_t;
void   cz_gl_set_state(cz_gl_ctx_t *ctx, const cz_gl_state_t *s);
/* glVertex3f() for a caller that knows the context: between glBegin and glEnd
 * with the hardware transform on.  cz_gl_current(): the normal (normalized
 * to about 1/1000) and then the colour (0 to 1) of the next vertex, 6 floats
 * to write to instead of glNormal3f() and glColor3f(). */
void   cz_gl_vertex(cz_gl_ctx_t *ctx, float x, float y, float z);
float *cz_gl_current(cz_gl_ctx_t *ctx);
/* n vertices (whole triangles) with any state; `first` and `count` of the draw
 * do not matter, and unused bytes of it must be 0.  join: they may go on in
 * the draw before (a strip: as its continuation).  false: no room. */
bool   cz_gl_add(cz_gl_ctx_t *ctx, const cz_v3d_gl_draw_t *state, const cz_v3d_gl_vertex_t *v, u32 n, bool join);
/* So many of the triangles have no area, they join strips: not counted. */
void   cz_gl_joints(cz_gl_ctx_t *ctx, u32 n);
/* Between glBegin and glEnd: the vertices the next triangle still needs.
 * Those of an unfinished triangle or quad are taken out of the frame.
 * total: glVertex3f() calls since glBegin. */
u32    cz_gl_take_open(cz_gl_ctx_t *ctx, cz_v3d_gl_vertex_t out[3], u32 *total);

/* ---- matrices / viewport ------------------------------------------------- */
#define CZ_GL_MATRIX_DEPTH 32       /* of each stack */
void glMatrixMode(int mode);
void glLoadIdentity(void);
void glPushMatrix(void);
void glPopMatrix(void);
void glTranslatef(float x, float y, float z);
void glRotatef(float deg, float x, float y, float z);
void glScalef(float x, float y, float z);
void glFrustum(float l, float r, float b, float t, float znear, float zfar);
void glOrtho(float l, float r, float b, float t, float znear, float zfar);
void glLoadMatrixf(const float *m);     /* 16 values, column by column */
void glMultMatrixf(const float *m);
void glViewport(int x, int y, int w, int h);

/* ---- state --------------------------------------------------------------- */
void glClearColor(float r, float g, float b, float a);
void glClear(u32 mask);                 /* GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT */
void glEnable(int cap);
void glDisable(int cap);
/* GL_LIGHT0 only: GL_AMBIENT / GL_DIFFUSE (vec3) and GL_POSITION (vec4,
 * w == 0 means a directional light, which is what V3D lighting we emulate). */
void glLightfv(int light, int pname, const float *params);

/* ---- geometry ------------------------------------------------------------ */
void glBegin(int mode);
void glEnd(void);
void glVertex3f(float x, float y, float z);
void glColor3f(float r, float g, float b);
void glNormal3f(float nx, float ny, float nz);

/* Bind the context used by the gl* calls above (NULL binds the last created
 * one; cz_gl_create() binds itself). */
void cz_gl_bind(cz_gl_ctx_t *ctx);
