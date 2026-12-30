/* Shared private state. The standalone host recorder only
 * need the fixed-function prefix. No public context layout is exposed. */
#pragma once
#include <cz/gl.h>
#if defined(__CARDPUTER_OS__)
#define CZ_GL_KERNEL 1
#include <cz/kernel.h>
#include "../webgl/native_probe.h"
#include "../webgl/gl_arrays_priv.h"
#include "../webgl/gl_texture_priv.h"
#include "../webgl/gl_shader_priv.h"

typedef struct {
    float p[4], rgba[4], uv[2], vary[32];
} clip_vertex;
typedef struct {
    cz_v3d_nv_vertex_t v;
    float alpha, u, t;
} screen_vertex;
typedef struct {
    GLsync name;
    bool pending, failed;
} gl_marker_t;
#endif

struct cz_gl_ctx {
    int   w, h;
    u16  *out;                 /* DMA RGB565 target for the tile stores     */
    cz_v3d_nv_vertex_t *verts;
    u32   vert_max;
    u32   nverts;
    u32   tris_last;
    bool  in_begin;
    int   mode;
#ifdef CZ_GL_KERNEL
    /* Keep the owner pair in AArch64 LDP range, beside the state read
     * on consecutive attribute updates and small indexed draws. */
    cz_thread_t *binding, *worker;
    const u8 *batch_int_xy; /* validated client layout, never cached vertices */
    unsigned batch_first, batch_count, batch_calls, batch_stride;
    int failure;
    bool buffers_only, lost, draining;
    bool batch_xyz; /* projected client layout validated by a previous draw */
#ifndef CZ_USER_LIB
    u32 pending_rgb; /* packed opaque attribute 1, zero when current[] is up to date */
    struct uniform_runs *runs;
    bool batch_indexed;
    float *batch_packed;
    unsigned packed_words, packed_capacity;
    u32 *batch_indices; /* private normalized indices for gathered VBO draws */
#endif
#endif
    /* state */
    float clear[4];
    int   viewport[4];         /* x, y, w, h in pixels                       */
    bool  depth_test;
    bool  cull_back;
    bool  lighting;
    bool  light0;
    bool  less;                /* the depth test is LESS, not LEQUAL        */
    float light_amb[3];
    float light_diff[3];
    float light_dir[3];        /* eye-space direction (w == 0 convention)   */
    float cur_normal[3];       /* these two: a vertex from nx on, cz_gl_current() */
    float cur_color[4];
    int   matrix;              /* GL_MODELVIEW | GL_PROJECTION              */
    float stack[3][CZ_GL_MATRIX_DEPTH][16];   /* the third: textures, for the caller   */
    int   sp[3];
    /* scratch for one vertex */
    float clip[4];
    /* The GL path (hw_vs): object-space vertices, cut into draws of one
     * state each; the QPUs transform and light them. */
    bool  hw_vs;
    cz_v3d_gl_vertex_t *gverts;
    cz_v3d_gl_draw_t   *draws;     /* CZ_V3D_GL_MAX_DRAWS               */
    u32   ndraws;                  /* draws[ndraws - 1] is the open one */
    u32   joints;                  /* triangles without area between strips */
    bool  dirty;                   /* state changed since it opened     */
    bool  new_prim;                /* a strip or fan starts a draw      */
    u32   hw_mode;                 /* CZ_V3D_PRIM_* of glBegin's mode   */
    u32   prim_n;                  /* vertices since glBegin            */
    cz_v3d_gl_draw_t *open;        /* the draw that takes the next vertex as it is, or NULL: ask */
    u32   quad;                    /* 3: quads, whose 4th vertex is special; else 0 */
    bool  recorder;                /* draws nothing                     */
    cz_v3d_gl_vertex_t *heap_verts;/* gverts of a recorder              */
    u32   dropped, last_verts, last_draws, last_dropped;
#ifdef CZ_GL_KERNEL
    bool classic;
    int error, box[4], target_h;
    bool normalize, depth_write, offset, blend, scissor, stencil, fog, color_material, mask[4];
    int mipmap_hint;
    int depth_func, front, cull, src, dst, equation, shade, material_mode, fog_mode;
    float depth_clear, range[2], factor, units, width, size, fog_color[4], density, start, end;
    float ambient[4], diffuse[4], emission[4], specular[4], shininess;
    int sfunc, sops[3];
    u8 sref, smask, swrite, sclear;
    float *z[RBO_COUNT + 1];
    bool packed_z[RBO_COUNT + 1];
    u8 *st[RBO_COUNT + 1];
    u16 *coverage, background;
    /* Envelope of pixels that may differ from a known full clear. */
    bool bounded, external_output;
    u16 key;
    int left, top, right, bottom;
    bool solid, fresh_z, rgba_default, pending_clear, cached_output;
    u32 clear_rgba;
    clip_vertex assembly[4];
    u32 count, submitted;
    screen_vertex *queue, *saved;
    u8 *back_faces;
    u32 saved_count;
    float vary[32], (*vary_queue)[32];
    bool emulated, reference;
    gl_native_stats native;
    bool force_qpu, discard_depth, msaa4;
    bool sample_coverage, sample_invert, alpha_coverage;
    float sample_value;
    u16 *sample_color;
    float *sample_depth;
    u8 *sample_stencil;
    cz_gl_ctx_t *next;
    cz_thread_t *fence_owner;
    cz_gl_fence_t fence;
    int fence_result;
    size_t max_bytes, used_bytes, coverage_pixels;
    u32 max_objects;
    int src_alpha, dst_alpha, eq_alpha;
    float blend_color[4];
    int back_func, back_ops[3];
    u8 back_ref, back_mask, back_write;
    gl_arrays_t arrays;
    gl_texture_t texture;
    gl_shader_t shader;
    gl_marker_t markers[16];
    bool sync_worker, sync_keep_frame;
    /* Immediate orthographic triangles. Storage belongs to the layer. */
    bool layer, layer_active, layer_ready, batch_pixels;
    int layer_top;
    float layer_center[2], layer_origin;
    unsigned layer_count, layer_capacity;
    bool layer_growth_tried;
    float *layer_stream, layer_xy[2][2];
    void *layer_private;
    const void *layer_client;
#ifndef CZ_USER_LIB
    struct layer_compact *compact;
    bool projection_dirty, batch_projected;
#endif
#endif
};

#ifdef CZ_GL_KERNEL
cz_gl_ctx_t *cz__gl_bound(void);
void cz__gl_register(cz_gl_ctx_t *ctx);
cz_gl_ctx_t *cz__gl_create_sketch(int w, int h);
int cz__gl_classic_end(cz_gl_ctx_t *ctx, u16 *dst);
#define CLASSIC(name) cz__classic_##name
extern __typeof__(glMatrixMode) CLASSIC(glMatrixMode);
extern __typeof__(glLoadIdentity) CLASSIC(glLoadIdentity);
extern __typeof__(glPushMatrix) CLASSIC(glPushMatrix);
extern __typeof__(glPopMatrix) CLASSIC(glPopMatrix);
extern __typeof__(glTranslatef) CLASSIC(glTranslatef);
extern __typeof__(glScalef) CLASSIC(glScalef);
extern __typeof__(glRotatef) CLASSIC(glRotatef);
extern __typeof__(glMultMatrixf) CLASSIC(glMultMatrixf);
extern __typeof__(glLoadMatrixf) CLASSIC(glLoadMatrixf);
extern __typeof__(glFrustum) CLASSIC(glFrustum);
extern __typeof__(glOrtho) CLASSIC(glOrtho);
extern __typeof__(glViewport) CLASSIC(glViewport);
extern __typeof__(glClearColor) CLASSIC(glClearColor);
extern __typeof__(glClear) CLASSIC(glClear);
extern __typeof__(glEnable) CLASSIC(glEnable);
extern __typeof__(glDisable) CLASSIC(glDisable);
extern __typeof__(glLightfv) CLASSIC(glLightfv);
extern __typeof__(glColor3f) CLASSIC(glColor3f);
extern __typeof__(glColor3ub) CLASSIC(glColor3ub);
extern __typeof__(glVertex2f) CLASSIC(glVertex2f);
extern __typeof__(glNormal3f) CLASSIC(glNormal3f);
extern __typeof__(glBegin) CLASSIC(glBegin);
extern __typeof__(glVertex3f) CLASSIC(glVertex3f);
extern __typeof__(glEnd) CLASSIC(glEnd);
#else
#define CLASSIC(name) name
#endif
