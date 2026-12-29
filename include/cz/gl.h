/* TinyGL fixed-function, recording, programmable and compute APIs.
 * Kernel programs use the same context and gl* names across these paths.
 * ELF applications use libcz and require CZ_PERM_GPU. Linked graphics stages
 * execute at EL0. Compute uses validated operations via a kernel service.
 * See docs/modules/v3d-tinygl.md and docs/modules/webgl.md for limits. */
#pragma once
#include <cz/types.h>
#include <cz/v3d.h>

typedef unsigned GLenum, GLuint, GLbitfield;
typedef int GLint, GLsizei;
typedef u8 GLboolean, GLubyte;
typedef i8 GLbyte;
typedef u16 GLushort;
typedef i16 GLshort;
typedef float GLfloat, GLclampf;
typedef double GLdouble, GLclampd;
typedef char GLchar;
typedef void GLvoid;
typedef ptrdiff_t GLintptr, GLsizeiptr;
typedef u64 GLuint64;
typedef struct __GLsync *GLsync;

/* ---- GL tokens ----------------------------------------------------------- */
#define GL_MODELVIEW                      0x1700
#define GL_PROJECTION                     0x1701
#define GL_TEXTURE                        0x1702   /* a third stack: cz_gl_matrix() */
#define GL_READ_FRAMEBUFFER                 0x8CA8
#define GL_DRAW_FRAMEBUFFER                 0x8CA9
#define GL_READ_FRAMEBUFFER_BINDING         0x8CAA
#define GL_DRAW_FRAMEBUFFER_BINDING         0x8CA6
#define GL_COLOR_BUFFER_BIT               0x00004000
#define GL_COLOR                          0x1800
#define GL_DEPTH                          0x1801
#define GL_STENCIL                        0x1802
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

#define GL_FALSE                            0x0
#define GL_TRUE                             0x1
#define GL_NONE                             0x0
#define GL_ZERO                             0x0
#define GL_ONE                              0x1
#define GL_NO_ERROR                         0x0
#define GL_INVALID_ENUM                     0x500
#define GL_INVALID_VALUE                    0x501
#define GL_INVALID_OPERATION                0x502
#define GL_STACK_OVERFLOW                   0x503
#define GL_STACK_UNDERFLOW                  0x504
#define GL_OUT_OF_MEMORY                    0x505
#define GL_INVALID_FRAMEBUFFER_OPERATION    0x506
#define GL_POINTS                           0x0
#define GL_LINES                            0x1
#define GL_LINE_LOOP                        0x2
#define GL_LINE_STRIP                       0x3
#define GL_BYTE                             0x1400
#define GL_UNSIGNED_BYTE                    0x1401
#define GL_SHORT                            0x1402
#define GL_UNSIGNED_SHORT                   0x1403
#define GL_INT                              0x1404
#define GL_UNSIGNED_INT                     0x1405
#define GL_FLOAT                            0x1406
#define GL_VENDOR                           0x1F00
#define GL_RENDERER                         0x1F01
#define GL_VERSION                          0x1F02
#define GL_EXTENSIONS                       0x1F03
#define GL_VIEWPORT                         0xBA2
#define GL_MATRIX_MODE                      0xBA0
#define GL_MODELVIEW_MATRIX                 0xBA6
#define GL_PROJECTION_MATRIX                0xBA7
#define GL_MODELVIEW_STACK_DEPTH            0xBA3
#define GL_PROJECTION_STACK_DEPTH           0xBA4
#define GL_CURRENT_COLOR                    0xB00
#define GL_CURRENT_NORMAL                   0xB02
#define GL_COLOR_CLEAR_VALUE                0xC22
#define GL_COLOR_WRITEMASK                  0xC23
#define GL_DEPTH_FUNC                       0xB74
#define GL_DEPTH_WRITEMASK                  0xB72
#define GL_DEPTH_RANGE                      0xB70
#define GL_DEPTH_CLEAR_VALUE                0xB73
#define GL_NEVER                            0x200
#define GL_LESS                             0x201
#define GL_EQUAL                            0x202
#define GL_LEQUAL                           0x203
#define GL_GREATER                          0x204
#define GL_NOTEQUAL                         0x205
#define GL_GEQUAL                           0x206
#define GL_ALWAYS                           0x207
#define GL_FRONT                            0x404
#define GL_BACK                             0x405
#define GL_FRONT_AND_BACK                   0x408
#define GL_CW                               0x900
#define GL_CCW                              0x901
#define GL_FRONT_FACE                       0xB46
#define GL_CULL_FACE_MODE                   0xB45
#define GL_POLYGON_OFFSET_FILL              0x8037
#define GL_POLYGON_OFFSET_FACTOR            0x8038
#define GL_POLYGON_OFFSET_UNITS             0x2A00
#define GL_SCISSOR_TEST                     0xC11
#define GL_SCISSOR_BOX                      0xC10
#define GL_MULTISAMPLE                      0x809D
#define GL_BLEND                            0xBE2
#define GL_BLEND_SRC                        0xBE1
#define GL_BLEND_DST                        0xBE0
#define GL_BLEND_EQUATION                   0x8009
#define GL_FUNC_ADD                         0x8006
#define GL_FUNC_SUBTRACT                    0x800A
#define GL_FUNC_REVERSE_SUBTRACT            0x800B
#define GL_MIN                              0x8007
#define GL_MAX                              0x8008
#define GL_SRC_COLOR                        0x300
#define GL_ONE_MINUS_SRC_COLOR              0x301
#define GL_SRC_ALPHA                        0x302
#define GL_ONE_MINUS_SRC_ALPHA              0x303
#define GL_DST_ALPHA                        0x304
#define GL_ONE_MINUS_DST_ALPHA              0x305
#define GL_DST_COLOR                        0x306
#define GL_ONE_MINUS_DST_COLOR              0x307
#define GL_SRC_ALPHA_SATURATE               0x308
#define GL_LINE_WIDTH                       0xB21
#define GL_ALIASED_POINT_SIZE_RANGE         0x846D
#define GL_POINT_SIZE                       0xB11
#define GL_SHADE_MODEL                      0xB54
#define GL_SMOOTH                           0x1D01
#define GL_FLAT                             0x1D00
#define GL_NORMALIZE                        0xBA1
#define GL_COLOR_MATERIAL                   0xB57
#define GL_AMBIENT_AND_DIFFUSE              0x1602
#define GL_EMISSION                         0x1600
#define GL_SPECULAR                         0x1202
#define GL_SHININESS                        0x1601
#define GL_FOG                              0xB60
#define GL_FOG_DENSITY                      0xB62
#define GL_FOG_START                        0xB63
#define GL_FOG_END                          0xB64
#define GL_FOG_MODE                         0xB65
#define GL_FOG_COLOR                        0xB66
#define GL_EXP                              0x800
#define GL_EXP2                             0x801
#define GL_STENCIL_BUFFER_BIT               0x400
#define GL_STENCIL_TEST                     0xB90
#define GL_STENCIL_CLEAR_VALUE              0xB91
#define GL_STENCIL_FUNC                     0xB92
#define GL_STENCIL_VALUE_MASK               0xB93
#define GL_STENCIL_FAIL                     0xB94
#define GL_STENCIL_PASS_DEPTH_FAIL          0xB95
#define GL_STENCIL_PASS_DEPTH_PASS          0xB96
#define GL_STENCIL_REF                      0xB97
#define GL_STENCIL_WRITEMASK                0xB98
#define GL_KEEP                             0x1E00
#define GL_INCR                             0x1E02
#define GL_DECR                             0x1E03
#define GL_INVERT                           0x150A
#define GL_INCR_WRAP                        0x8507
#define GL_DECR_WRAP                        0x8508
#define GL_SAMPLES                          0x80A9
#define GL_SAMPLE_BUFFERS                   0x80A8
#define GL_DEPTH_BITS                       0xD56
#define GL_STENCIL_BITS                     0xD57

#define GL_CONSTANT_COLOR 0x8001
#define GL_ONE_MINUS_CONSTANT_COLOR 0x8002
#define GL_CONSTANT_ALPHA 0x8003
#define GL_ONE_MINUS_CONSTANT_ALPHA 0x8004
#define GL_BLEND_COLOR 0x8005
#define GL_BLEND_DST_RGB 0x80C8
#define GL_BLEND_SRC_RGB 0x80C9
#define GL_BLEND_DST_ALPHA 0x80CA
#define GL_BLEND_SRC_ALPHA 0x80CB
#define GL_BLEND_EQUATION_RGB GL_BLEND_EQUATION
#define GL_BLEND_EQUATION_ALPHA 0x883D
#define GL_STENCIL_BACK_FUNC 0x8800
#define GL_STENCIL_BACK_FAIL 0x8801
#define GL_STENCIL_BACK_PASS_DEPTH_FAIL 0x8802
#define GL_STENCIL_BACK_PASS_DEPTH_PASS 0x8803
#define GL_STENCIL_BACK_REF 0x8CA3
#define GL_STENCIL_BACK_VALUE_MASK 0x8CA4
#define GL_STENCIL_BACK_WRITEMASK 0x8CA5

typedef struct cz_gl_ctx cz_gl_ctx_t;

/* ---- context lifecycle --------------------------------------------------- */
cz_gl_ctx_t *cz_gl_create(int w, int h);           /* kernel: CPU coverage on QEMU */
/* RGB565 target for software compositing. Owns complete cache lines;
 * V3D handles CPU/GPU visibility at submission. The output is CPU-readable
 * after completion. It cannot be swapped or passed to cz_display_show(). */
cz_gl_ctx_t *cz_gl_create_cached(int w, int h);
/* RGB565 overlay for the current UI target. Black pixels pass through.
 * Draw with ordinary GL calls. Present ends the frame and honours UI clip. */
cz_gl_ctx_t *cz_gl_create_layer(int w, int h);
bool cz_gl_present_layer(cz_gl_ctx_t *ctx, int x, int y);
/* Optional linear RGBA8 default surface. As in a premultiplied WebGL canvas,
 * shaders supply premultiplied colours. The output is top-down, no conversion.
 * The RGB565 output and swap accessors return NULL for this format. */
cz_gl_ctx_t *cz_gl_create_rgba(int w, int h);
const u8 *cz_gl_output_rgba(cz_gl_ctx_t *ctx);
/* Resize the bound programmable context between frames, up to 512 x 512.
 * Success returns zero. A changed size resets the default surface to black
 * and invalidates the old output pointer. Objects, viewport and scissor are
 * preserved. Widths not divisible by eight use CPU coverage. */
int          cz_gl_resize(cz_gl_ctx_t *ctx, int w, int h);
void         cz_gl_destroy(cz_gl_ctx_t *ctx);
/* Reset vertex accumulation + start a frame (clear state kept from the last). */
void         cz_gl_begin_frame(cz_gl_ctx_t *ctx);
/* Submit everything accumulated since begin_frame to the V3D and blit nothing:
 * the caller shows ctx's RGB565 output itself.  Returns the number of
 * triangles submitted, <0 on a V3D error. */
int          cz_gl_end_frame(cz_gl_ctx_t *ctx, u16 *dst_rgb565);   /* NULL = ctx target */

/* Limits on dynamic payload bytes and live named objects, including shaders.
 * Dynamic payloads default to 8 MiB (hard cap for ELF). Kernel callers
 * may request up to 64 MiB, sharing 56 MiB of extra capacity.
 * Lowering a limit preserves existing objects. Zero permits no new resources. */
void cz_gl_set_limits(cz_gl_ctx_t *ctx, size_t bytes, u32 objects);
/* Cooperative frame acquisition. Zero is a try, -1 waits indefinitely.
 * End or submit each acquired frame before acquiring another. */
int cz_gl_begin_frame_wait(cz_gl_ctx_t *ctx, int timeout_ms);
typedef u64 cz_gl_fence_t;
cz_gl_fence_t cz_gl_submit(cz_gl_ctx_t *ctx); /* zero on failure */
int cz_gl_fence_wait(cz_gl_fence_t fence, int timeout_ms);
int cz_gl_context_lost(cz_gl_ctx_t *ctx);

/* Programmable context markers. Timeouts are nanoseconds, rounded up to
 * the scheduler clock. A zero-time client wait never blocks. */
#define GL_OBJECT_TYPE                       0x9112
#define GL_SYNC_CONDITION                    0x9113
#define GL_SYNC_STATUS                       0x9114
#define GL_SYNC_FLAGS                        0x9115
#define GL_SYNC_FENCE                        0x9116
#define GL_SYNC_GPU_COMMANDS_COMPLETE        0x9117
#define GL_UNSIGNALED                        0x9118
#define GL_SIGNALED                          0x9119
#define GL_ALREADY_SIGNALED                  0x911A
#define GL_TIMEOUT_EXPIRED                   0x911B
#define GL_CONDITION_SATISFIED               0x911C
#define GL_WAIT_FAILED                       0x911D
#define GL_SYNC_FLUSH_COMMANDS_BIT           0x00000001u
#define GL_TIMEOUT_IGNORED                   (~(GLuint64)0)
GLsync glFenceSync(GLenum condition, GLbitfield flags);
GLenum glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout);
void glWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout);
GLboolean glIsSync(GLsync sync);
void glDeleteSync(GLsync sync);
void glGetSynciv(GLsync sync, GLenum pname, GLsizei count, GLsizei *length, GLint *values);
/* Web bindings must still validate host-side upload/readback spans. */
void cz_gl_buffers_only(cz_gl_ctx_t *ctx);

/* The output buffer (w*h RGB565, DMA unless cached) for cz_gfx_blit(). */
const u16 *cz_gl_output(cz_gl_ctx_t *ctx);
/* Between frames: draw into another buffer of cz_dma_alloc(w * h * 2, 64) from
 * now on.  The context frees it at its end; the one it had is the caller's. */
u16        *cz_gl_swap_output(cz_gl_ctx_t *ctx, u16 *px);
int         cz_gl_width(cz_gl_ctx_t *ctx);
int         cz_gl_height(cz_gl_ctx_t *ctx);
/* Classic vertex work runs on the QPUs (true, the sketch default: the frontend
 * only records object-space vertices, the coordinate and vertex shaders
 * transform and light them, the binner clips them) or on the CPU (false: the
 * frontend transforms, lights and maps every vertex itself and drops those
 * behind the near plane). Change it between frames. Regular kernel contexts
 * start in programmable mode, which selects native shaders per draw. */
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
 * memory and end_frame draws nothing. Returns 0 or a negative CZ error. */
int  cz_gl_set_recording(cz_gl_ctx_t *ctx, bool on);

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
/* Single-sample colour blits. Source and destination images must differ. */
void glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1,
                       GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                       GLbitfield mask, GLenum filter);
/* Discard unneeded attachments. Default framebuffer names are GL_COLOR,
 * GL_DEPTH, GL_STENCIL. Contents are undefined until the next clear. */
void glInvalidateFramebuffer(GLenum target, GLsizei count, const GLenum *attachments);
void glClear(u32 mask);                 /* color, depth and stencil bits */
void glEnable(int cap);
void glDisable(int cap);
/* GL_LIGHT0 only: GL_AMBIENT / GL_DIFFUSE (vec3) and GL_POSITION (vec4,
 * w == 0 means a directional light, which is what V3D lighting we emulate). */
void glLightfv(int light, int pname, const float *params);

/* ---- geometry ------------------------------------------------------------ */
void glBegin(int mode);
void glEnd(void);
void glVertex2f(float x, float y);
void glVertex3f(float x, float y, float z);
void glColor3ub(u8 r, u8 g, u8 b);
void glColor3f(float r, float g, float b);
void glNormal3f(float nx, float ny, float nz);

/* Bind the context used by the gl* calls above (NULL keeps the binding).
 * cz_gl_create() binds itself. */
void cz_gl_bind(cz_gl_ctx_t *ctx);

/* ---- buffers, textures and shaders ---------------------------------------- */
#include <cz/gl_arrays.h>
#include <cz/gl_texture.h>
#include <cz/gl_shader.h>
#include <cz/gl_queries.h>
#include <cz/gl_coverage.h>
#include <cz/gl_es.h>

/* ---- queries, geometry and pipeline state -------------------------------- */
int glGetError(void);
const u8 *glGetString(int name);
void glGetIntegerv(int pname, int *params);
void glGetFloatv(int pname, float *params);
bool glIsEnabled(int cap);
void glVertex3fv(const float *v);
void glVertex4f(float x, float y, float z, float w);
void glColor3fv(const float *v);
void glColor4f(float r, float g, float b, float a);
void glColor4ub(u8 r, u8 g, u8 b, u8 a);
void glDepthFunc(int func);
void glDepthMask(bool flag);
void glDepthRange(double near_val, double far_val);
void glDepthRangef(float near_val, float far_val);
void glClearDepth(double depth);
void glClearDepthf(float depth);
void glFrontFace(int mode);
void glCullFace(int mode);
void glPolygonOffset(float factor, float units);
void glScissor(int x, int y, int w, int h);
void glColorMask(bool r, bool g, bool b, bool a);
void glBlendFuncSeparate(int src, int dst, int src_alpha, int dst_alpha);
void glBlendEquationSeparate(int rgb, int alpha);
void glBlendColor(float r, float g, float b, float a);
void glStencilMaskSeparate(int face, unsigned mask);
void glStencilFuncSeparate(int face, int func, int ref, unsigned mask);
void glStencilOpSeparate(int face, int fail, int zfail, int pass);
void glBlendFunc(int src, int dst);
void glBlendEquation(int mode);
void glLineWidth(float width);
void glPointSize(float size);
void glShadeModel(int mode);
void glMaterialfv(int face, int pname, const float *v);
void glColorMaterial(int face, int mode);
void glFogf(int pname, float v);
void glFogfv(int pname, const float *v);
void glStencilFunc(int func, int ref, unsigned mask);
void glStencilOp(int fail, int zfail, int pass);
void glStencilMask(unsigned mask);
void glClearStencil(int value);
void glFlush(void);
void glFinish(void);
