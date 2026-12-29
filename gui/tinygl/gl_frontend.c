/* gui/tinygl — TinyGL "Option A": an OpenGL 1.x frontend whose rasterization is
   entirely VideoCore IV V3D hardware (docs/modules/v3d-tinygl.md §3).

   The CPU only does what an old GL fixed pipeline did in the driver: matrices,
   the near-plane clip, GL_LIGHT0 (ambient + directional diffuse), and mapping
   NDC into screen-space 12.4 X/Y plus 1/w for interpolation.  The resulting 24-byte
   NV vertices go straight into the DMA-backed vertex buffer of drivers/vc/v3d.c
   and cz_gl_end_frame() submits them as a two-pass TBDR frame; triangles are
   rasterized, Z-compared and colour-interpolated by the QPU cluster, and the
   tiles come back as RGB565.  There is no software triangle rasterizer anywhere
   here — that is ShapoGFX's job (gui/shapo).

   Colour note: the V3D mul-unit byte pack (QPU_PACK_MUL_8A..8D) converts a
   float straight into a byte, so our NV vertices carry colour already scaled
   to 0..255 rather than 0..1; the frontend applies that scale when it emits. */
#include <cz/gl.h>
#include <cz/v3d.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#define GL_STACK      CZ_GL_MATRIX_DEPTH
#define IDX_MODELVIEW   0
#define IDX_PROJECTION  1
#define GL_MAX_TRIS   256     /* 768 vertices per frame from v3d.c's buffer  */

#include "gl_context.h"

static void stale(struct cz_gl_ctx *c) { c->dirty = true; c->open = NULL; }
#define DIRTY() do { if (g_ctx) stale(g_ctx); } while (0)

#ifdef CZ_GL_KERNEL
#define g_ctx cz__gl_bound()
#else
static cz_gl_ctx_t *g_ctx;
#endif

/* ---- 4x4 maths (column-major like GL) ----------------------------------- */
static void m_ident(float *m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void m_mul(float *dst, const float *a, const float *b)
{
    float t[16];
    for (int c = 0; c < 4; c++) {
        for (int r = 0; r < 4; r++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++)
                s += a[k * 4 + r] * b[c * 4 + k];
            t[c * 4 + r] = s;
        }
    }
    memcpy(dst, t, sizeof(t));
}

/* M * v with M stored column-major, exactly how OpenGL stores matrices: the
 * element at row r, column c lives at m[c * 4 + r]. */
static void m_apply(const float *m, const float *in, float *out)
{
    for (int r = 0; r < 4; r++)
        out[r] = m[0 * 4 + r] * in[0] + m[1 * 4 + r] * in[1] +
                 m[2 * 4 + r] * in[2] + m[3 * 4 + r] * in[3];
}

/* Rotate about an arbitrary axis: the classic GL angle-axis construction. */
static void m_axis_angle(float *m, float deg, float x, float y, float z)
{
    const float l = sqrtf(x * x + y * y + z * z);
    if (l < 1e-6f)
        return;
    x /= l; y /= l; z /= l;
    const float a = deg * (3.14159265358979f / 180.0f);
    const float c = cosf(a), s = sinf(a), t = 1.0f - c;
    /* Column-major, like every matrix in this frontend: each group of four
     * numbers is one column of the classic angle-axis rotation. */
    float r[16] = {
        t * x * x + c,      t * y * x - s * z, t * z * x + s * y, 0.0f,
        t * x * y + s * z,  t * y * y + c,     t * z * y - s * x, 0.0f,
        t * x * z - s * y,  t * y * z + s * x, t * z * z + c,     0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    m_mul(m, m, r);
}

static float *cur(void)
{
    cz_gl_ctx_t *c = g_ctx;
    return c->stack[c->matrix][c->sp[c->matrix]];
}

/* ---- context ------------------------------------------------------------- */
static cz_gl_ctx_t *gl_create(int w, int h, bool recorder)
{
    if (w <= 0 || h <= 0 || w > CZ_LCD_WIDTH || h > CZ_LCD_HEIGHT)
        return NULL;
    if (!recorder && cz_v3d_init() < 0)
        return NULL;                 /* no V3D: Option A has nothing to run on */

    cz_gl_ctx_t *c = cz_calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->recorder = recorder;
    if (recorder) {
        c->vert_max = 65535u;
        c->gverts = c->heap_verts = cz_malloc(c->vert_max * sizeof(cz_v3d_gl_vertex_t));
    } else {
        c->out = cz_dma_alloc((size_t)w * h * 2u, 64);
        c->gverts = cz_v3d_gl_vertex_buffer(&c->vert_max);     /* allocates it */
        c->verts = cz_v3d_vertex_buffer(NULL);
    }
    c->w = w;
    c->h = h;
    c->draws = cz_calloc(CZ_V3D_GL_MAX_DRAWS, sizeof(cz_v3d_gl_draw_t));
    if (!c->draws || (recorder ? !c->gverts : !c->out)) {
        cz_dma_free(c->out);
        cz_free(c->heap_verts);
        cz_free(c->draws);
        cz_free(c);
        return NULL;
    }
    c->hw_vs = true;
    c->matrix = IDX_MODELVIEW;
    for (int m = 0; m < 3; m++)
        for (int i = 0; i < GL_STACK; i++)
            m_ident(c->stack[m][i]);
    c->viewport[2] = w;
    c->viewport[3] = h;
    c->clear[0] = c->clear[1] = c->clear[2] = 0.12f;
    c->clear[3] = 1.0f;
    c->light_amb[0] = c->light_amb[1] = c->light_amb[2] = 0.25f;
    c->light_diff[0] = c->light_diff[1] = c->light_diff[2] = 0.9f;
    c->light_dir[0] = -0.4f; c->light_dir[1] = -0.7f; c->light_dir[2] = -0.6f;
    c->cur_color[0] = c->cur_color[1] = c->cur_color[2] = 1.0f;
    c->depth_test = true;
    c->cull_back = true;
#ifdef CZ_GL_KERNEL
    c->classic = true;
    cz__gl_register(c);
#endif
    cz_gl_bind(c);
    return c;
}

#ifdef CZ_GL_KERNEL
cz_gl_ctx_t *cz__gl_create_sketch(int w, int h) { return gl_create(w, h, false); }
#else
cz_gl_ctx_t *cz_gl_create(int w, int h) { return gl_create(w, h, false); }
#endif
cz_gl_ctx_t *cz_gl_create_recorder(int w, int h) { return gl_create(w, h, true); }

void cz_gl_frame_info(cz_gl_ctx_t *c, cz_gl_frame_info_t *out)
{
    *out = (cz_gl_frame_info_t){ c->gverts, c->draws, c->last_verts, c->last_draws, c->last_dropped };
}

#ifdef CZ_GL_KERNEL
/* Allocate the classic draw list only when a normal context first requests
 * recording or raw object-space draws. Never expand its vertex limit past
 * the capacity of the original programmable queue. */
static int classic_storage(cz_gl_ctx_t *c, bool recording)
{
    if (c && c->rgba_default) return -CZ_EINVAL;
    if (!c || c->in_begin || c->worker || c->nverts || c->lost ||
        (c->binding && c->binding != cz_thread_self())) return -CZ_EBUSY;
    if (!c->draws) {
        c->draws = cz_calloc(CZ_V3D_GL_MAX_DRAWS, sizeof(*c->draws));
        if (!c->draws) return -CZ_ENOMEM;
    }
    if (recording) {
        if (!c->heap_verts)
            c->heap_verts = cz_malloc(c->vert_max * sizeof(*c->heap_verts));
        if (!c->heap_verts) return -CZ_ENOMEM;
        c->gverts = c->heap_verts;
    } else {
        if (cz_is_emulated()) return -CZ_ENODEV;
        c->gverts = cz_v3d_gl_vertex_buffer(NULL);
        if (!c->gverts) return -CZ_ENOMEM;
    }
    c->hw_vs = c->classic = true;
    c->recorder = recording;
    c->ndraws = c->joints = 0;
    stale(c);
    return 0;
}
#endif

int cz_gl_set_recording(cz_gl_ctx_t *c, bool on)
{
#ifdef CZ_GL_KERNEL
    if (c && c->queue) {
        if (on) return classic_storage(c, true);
        if (!c->recorder) return 0;
        if (c->in_begin || c->nverts || c->worker ||
            (c->binding && c->binding != cz_thread_self())) return -CZ_EBUSY;
        c->recorder = c->classic = false;
        c->hw_vs = false;
        c->open = NULL;
        return 0;
    }
#endif
    if (!c || !c->out || !c->hw_vs)
        return -CZ_EINVAL;              /* a recorder stays one */
    if (on && !c->heap_verts && !(c->heap_verts = cz_malloc(c->vert_max * sizeof(cz_v3d_gl_vertex_t))))
        return -CZ_ENOMEM;
    c->recorder = on;
    c->open = NULL;
    c->gverts = on ? c->heap_verts : cz_v3d_gl_vertex_buffer(NULL);
    return 0;
}

#ifndef CZ_GL_KERNEL
void cz_gl_destroy(cz_gl_ctx_t *ctx)
{
    if (!ctx)
        return;
    if (ctx->out)
        cz_dma_free(ctx->out);
    cz_free(ctx->heap_verts);
    cz_free(ctx->draws);
    cz_free(ctx);
    if (g_ctx == ctx)
        g_ctx = NULL;
}

void cz_gl_bind(cz_gl_ctx_t *ctx) { g_ctx = ctx ? ctx : g_ctx; }

void cz_gl_begin_frame(cz_gl_ctx_t *ctx)
{
    if (ctx)
        g_ctx = ctx;
    cz_gl_ctx_t *c = g_ctx;
    if (!c)
        return;
    c->nverts = 0;
    c->ndraws = 0;
    c->dropped = 0;
    c->in_begin = false;
    stale(c);
}

#endif

void cz_gl_set_hw_transform(cz_gl_ctx_t *ctx, bool on)
{
#ifdef CZ_USER_LIB
    if (ctx && !ctx->queue) on = true; /* classic ELF contexts only own object-space vertices */
#endif
#ifdef CZ_GL_KERNEL
    if (ctx && ctx->queue && !ctx->recorder) {
        if (on) {
            if (classic_storage(ctx, false)) ctx->error = GL_INVALID_OPERATION;
        } else if (!ctx->in_begin && !ctx->worker && !ctx->nverts) {
            ctx->classic = ctx->hw_vs = false;
        }
        return;
    }
#endif
    if (ctx && !ctx->recorder) {
        ctx->hw_vs = on;
        ctx->open = NULL;
        ctx->nverts = 0;
        ctx->ndraws = ctx->joints = 0;
    }
}

bool cz_gl_hw_transform(cz_gl_ctx_t *ctx) { return ctx && ctx->hw_vs; }

#ifndef CZ_GL_KERNEL
const u16 *cz_gl_output(cz_gl_ctx_t *ctx) { return ctx ? ctx->out : NULL; }
#endif
u16 *cz_gl_swap_output(cz_gl_ctx_t *ctx, u16 *px)
{
#ifdef CZ_GL_KERNEL
    if (ctx->rgba_default || ctx->cached_output) return NULL;
    ctx->external_output = true;
#endif
    u16 *old = ctx->out;
    ctx->out = px;
    return old;
}
#ifndef CZ_GL_KERNEL
int cz_gl_width(cz_gl_ctx_t *ctx)  { return ctx ? ctx->w : 0; }
int cz_gl_height(cz_gl_ctx_t *ctx) { return ctx ? ctx->h : 0; }
u32 cz_gl_triangles_last(cz_gl_ctx_t *ctx) { return ctx ? ctx->tris_last : 0; }
#endif

/* ---- state --------------------------------------------------------------- */
void CLASSIC(glMatrixMode)(int mode)
{
    if (!g_ctx) return;
    g_ctx->matrix = mode == GL_PROJECTION ? 1 : mode == GL_TEXTURE ? 2 : 0;
}
void CLASSIC(glLoadIdentity)(void) { if (g_ctx) { m_ident(cur()); DIRTY(); } }
void CLASSIC(glPushMatrix)(void)
{
    if (!g_ctx) return;
    const int m = g_ctx->matrix;
    if (g_ctx->sp[m] + 1 >= GL_STACK) {
        CZ_LOGW("tinygl", "matrix stack overflow (depth %d)", GL_STACK);
        return;
    }
    memcpy(g_ctx->stack[m][g_ctx->sp[m] + 1], g_ctx->stack[m][g_ctx->sp[m]],
           16 * sizeof(float));
    g_ctx->sp[m]++;
}
void CLASSIC(glPopMatrix)(void)
{
    if (!g_ctx) return;
    const int m = g_ctx->matrix;
    if (g_ctx->sp[m] > 0)
        g_ctx->sp[m]--;
    DIRTY();
}
void CLASSIC(glTranslatef)(float x, float y, float z)
{
    if (!g_ctx) return;
    float t[16];
    m_ident(t);
    t[12] = x; t[13] = y; t[14] = z;   /* column 3 holds the translation */
    m_mul(cur(), cur(), t);
    DIRTY();
}
void CLASSIC(glScalef)(float x, float y, float z)
{
    if (!g_ctx) return;
    float t[16];
    m_ident(t);
    t[0] = x; t[5] = y; t[10] = z;
    m_mul(cur(), cur(), t);
    DIRTY();
}
void CLASSIC(glRotatef)(float deg, float x, float y, float z)
{
    if (g_ctx) {
        m_axis_angle(cur(), deg, x, y, z);
        DIRTY();
    }
}

void CLASSIC(glMultMatrixf)(const float *m)
{
    if (!g_ctx || !m) return;
    m_mul(cur(), cur(), m);
    DIRTY();
}
void CLASSIC(glLoadMatrixf)(const float *m)
{
    if (!g_ctx || !m) return;
    memcpy(cur(), m, 16 * sizeof(float));
    DIRTY();
}

void CLASSIC(glFrustum)(float l, float r, float b, float t, float znear, float zfar)
{
    if (!g_ctx) return;
    /* The classic GLU frustum in column-major order. */
    const float m[16] = {
        (2.0f * znear) / (r - l), 0.0f, (r + l) / (r - l), 0.0f,
        0.0f, (2.0f * znear) / (t - b), (t + b) / (t - b), 0.0f,
        0.0f, 0.0f, -(zfar + znear) / (zfar - znear), -1.0f,
        0.0f, 0.0f, -(2.0f * zfar * znear) / (zfar - znear), 0.0f,
    };
    m_mul(cur(), cur(), m);
    DIRTY();
}

void CLASSIC(glOrtho)(float l, float r, float b, float t, float znear, float zfar)
{
    if (!g_ctx) return;
    /* The classic GLU ortho in column-major order. */
    const float m[16] = {
        2.0f / (r - l), 0.0f, 0.0f, 0.0f,
        0.0f, 2.0f / (t - b), 0.0f, 0.0f,
        0.0f, 0.0f, -2.0f / (zfar - znear), 0.0f,
        -(l + r) / (r - l), -(t + b) / (t - b), -(zfar + znear) / (zfar - znear), 1.0f,
    };
    m_mul(cur(), cur(), m);
    DIRTY();
}

void CLASSIC(glViewport)(int x, int y, int w, int h)
{
    if (!g_ctx) return;
    g_ctx->viewport[0] = x;
    g_ctx->viewport[1] = y;
    g_ctx->viewport[2] = w;
    g_ctx->viewport[3] = h;
    DIRTY();
}

void CLASSIC(glClearColor)(float r, float g, float b, float a)
{
    if (!g_ctx) return;
    g_ctx->clear[0] = r; g_ctx->clear[1] = g; g_ctx->clear[2] = b;
    g_ctx->clear[3] = a;
}

static u16 pack565(const float *rgb) { return cz_v3d_565(rgb[0], rgb[1], rgb[2]); }

void CLASSIC(glClear)(u32 mask)
{
    if (!g_ctx) return;
    /* The hardware clears the tiles: the colour/Z clear values travel in the
     * rendering control list, so there is nothing for the CPU to do here. */
    (void)mask;
}

void CLASSIC(glEnable)(int cap)
{
    if (!g_ctx) return;
    switch (cap) {
    case GL_DEPTH_TEST: g_ctx->depth_test = true; break;
    case GL_CULL_FACE:  g_ctx->cull_back = true; break;
    case GL_LIGHTING:   g_ctx->lighting = true; break;
    case GL_LIGHT0:     g_ctx->light0 = true; break;
    default: break;
    }
    DIRTY();
}

void CLASSIC(glDisable)(int cap)
{
    if (!g_ctx) return;
    switch (cap) {
    case GL_DEPTH_TEST: g_ctx->depth_test = false; break;
    case GL_CULL_FACE:  g_ctx->cull_back = false; break;
    case GL_LIGHTING:   g_ctx->lighting = false; break;
    case GL_LIGHT0:     g_ctx->light0 = false; break;
    default: break;
    }
    DIRTY();
}

void CLASSIC(glLightfv)(int light, int pname, const float *params)
{
    if (!g_ctx || light != GL_LIGHT0 || !params)
        return;
    if (pname == GL_AMBIENT) {
        g_ctx->light_amb[0] = params[0];
        g_ctx->light_amb[1] = params[1];
        g_ctx->light_amb[2] = params[2];
    } else if (pname == GL_DIFFUSE) {
        g_ctx->light_diff[0] = params[0];
        g_ctx->light_diff[1] = params[1];
        g_ctx->light_diff[2] = params[2];
    } else if (pname == GL_POSITION) {
        /* w == 0 means a direction; transform it into eye space like GL does. */
        float out[4];
        m_apply(g_ctx->stack[IDX_MODELVIEW][g_ctx->sp[IDX_MODELVIEW]], params, out);
        g_ctx->light_dir[0] = out[0];
        g_ctx->light_dir[1] = out[1];
        g_ctx->light_dir[2] = out[2];
    }
    DIRTY();
}

void CLASSIC(glColor3f)(float r, float g, float b)
{
    if (!g_ctx) return;
    g_ctx->cur_color[0] = r;
    g_ctx->cur_color[1] = g;
    g_ctx->cur_color[2] = b;
}

void CLASSIC(glColor3ub)(u8 r, u8 g, u8 b)
{
    CLASSIC(glColor3f)(r / 255.0f, g / 255.0f, b / 255.0f);
}

void CLASSIC(glVertex2f)(float x, float y)
{
    CLASSIC(glVertex3f)(x, y, 0.0f);
}

void CLASSIC(glNormal3f)(float nx, float ny, float nz)
{
    if (!g_ctx) return;
    const float ll = nx * nx + ny * ny + nz * nz;
    if (fabsf(ll - 1.0f) < 1e-3f) {      /* as good as normalized: the shaders do it again */
        g_ctx->cur_normal[0] = nx;
        g_ctx->cur_normal[1] = ny;
        g_ctx->cur_normal[2] = nz;
        return;
    }
    const float l = sqrtf(ll);
    if (l < 1e-6f)
        return;
    g_ctx->cur_normal[0] = nx / l;
    g_ctx->cur_normal[1] = ny / l;
    g_ctx->cur_normal[2] = nz / l;
}

void CLASSIC(glBegin)(int mode)
{
    if (!g_ctx) return;
    g_ctx->in_begin = true;
    g_ctx->mode = mode;
    g_ctx->prim_n = 0;
    g_ctx->open = NULL;
    g_ctx->quad = mode == GL_QUADS ? 3u : 0u;
    g_ctx->hw_mode = mode == GL_TRIANGLE_STRIP ? CZ_V3D_PRIM_TRIANGLE_STRIP
                   : mode == GL_TRIANGLE_FAN ? CZ_V3D_PRIM_TRIANGLE_FAN
                   : CZ_V3D_PRIM_TRIANGLES;
    g_ctx->new_prim = g_ctx->hw_mode != CZ_V3D_PRIM_TRIANGLES;
}

/* The matrix for normals.  Rotations and even scales keep the modelview's
 * 3x3 (the shader normalizes); anything else needs its inverse transposed,
 * and the cofactors are that but for a positive factor. */
void cz_gl_normal_matrix(const float *mv, float *n)
{
    const float *a = mv, *b = mv + 4, *c = mv + 8;
    const float aa = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], bb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2];
    const float cc = c[0] * c[0] + c[1] * c[1] + c[2] * c[2], tol = 1e-3f * aa;
    if (fabsf(aa - bb) <= tol && fabsf(aa - cc) <= tol && fabsf(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) <= tol &&
        fabsf(a[0] * c[0] + a[1] * c[1] + a[2] * c[2]) <= tol && fabsf(b[0] * c[0] + b[1] * c[1] + b[2] * c[2]) <= tol) {
        for (int col = 0; col < 3; col++)
            for (int r = 0; r < 3; r++)
                n[col * 3 + r] = mv[col * 4 + r];
        return;
    }
    const float *col[3] = { a, b, c };
    float det = 0, big = 0;
    for (int k = 0; k < 3; k++) {
        const float *u = col[(k + 1) % 3], *v = col[(k + 2) % 3];
        n[k * 3 + 0] = u[1] * v[2] - u[2] * v[1];
        n[k * 3 + 1] = u[2] * v[0] - u[0] * v[2];
        n[k * 3 + 2] = u[0] * v[1] - u[1] * v[0];
    }
    for (int k = 0; k < 3; k++)
        det += a[k] * n[k];
    for (int k = 0; k < 9; k++)
        big = fmaxf(big, fabsf(n[k]));
    /* keep the numbers near 1: the shader squares them */
    const float f = big > 0.0f ? (det < 0.0f ? -1.0f : 1.0f) / big : 1.0f;
    for (int k = 0; k < 9; k++)
        n[k] *= f;
}

float *cz_gl_matrix(cz_gl_ctx_t *c, int which) { return c->stack[which][c->sp[which]]; }
void cz_gl_joints(cz_gl_ctx_t *c, u32 n) { c->joints += n; }
bool cz_gl_empty(cz_gl_ctx_t *c) { return c->nverts == 0u; }

void cz_gl_restart(cz_gl_ctx_t *c)
{
    c->nverts = c->ndraws = c->joints = 0;
    stale(c);
}

void cz_gl_set_state(cz_gl_ctx_t *c, const cz_gl_state_t *s)
{
    if (c->lighting != s->lit || c->light0 != s->lit || c->depth_test != s->depth_test || c->cull_back != s->cull_back || c->less != s->less)
        stale(c);
    c->lighting = c->light0 = s->lit;
    c->depth_test = s->depth_test;
    c->cull_back = s->cull_back;
    c->less = s->less;
    if (!s->lit || (!memcmp(c->light_dir, s->dir, sizeof(s->dir)) && !memcmp(c->light_amb, s->amb, sizeof(s->amb)) &&
                    !memcmp(c->light_diff, s->diff, sizeof(s->diff))))
        return;
    memcpy(c->light_dir, s->dir, sizeof(s->dir));
    memcpy(c->light_amb, s->amb, sizeof(s->amb));
    memcpy(c->light_diff, s->diff, sizeof(s->diff));
    stale(c);
}

/* ---- the GL path: draws ------------------------------------------------ */
/* Ends the open draw: whole triangles only, an empty one is given back. */
static void gl_close_draw(cz_gl_ctx_t *c)
{
    if (c->ndraws == 0u)
        return;
    cz_v3d_gl_draw_t *d = &c->draws[c->ndraws - 1u];
    if (d->mode == CZ_V3D_PRIM_TRIANGLES)
        d->count -= d->count % 3u;
    else if (d->count < 3u)
        d->count = 0;
    if (d->count == 0u)
        c->ndraws--;
}

/* Opens a draw with the state as it is now. */
static bool gl_open_draw(cz_gl_ctx_t *c)
{
    gl_close_draw(c);
    if (c->ndraws >= CZ_V3D_GL_MAX_DRAWS)
        return false;
    cz_v3d_gl_draw_t *d = &c->draws[c->ndraws++];
    const float *mv = c->stack[IDX_MODELVIEW][c->sp[IDX_MODELVIEW]];
    const float *pj = c->stack[IDX_PROJECTION][c->sp[IDX_PROJECTION]];
    d->first = c->nverts;
    d->count = 0;
    d->mode = c->hw_mode;
    d->lit = c->lighting && c->light0;
    d->depth_test = c->depth_test;
    d->cull_back = c->cull_back;
    m_mul(d->mvp, pj, mv);
    d->how = c->less && c->depth_test ? CZ_V3D_HOW_LESS : 0;
    cz_gl_normal_matrix(mv, d->nmat);
    memcpy(d->light, c->light_dir, sizeof(d->light));
    memcpy(d->amb, c->light_amb, sizeof(d->amb));
    memcpy(d->diff, c->light_diff, sizeof(d->diff));
    for (int i = 0; i < 4; ++i) d->vp[i] = (float)c->viewport[i];
    c->dirty = false;
    c->new_prim = false;
    return true;
}

_Static_assert(offsetof(cz_v3d_gl_vertex_t, r) == offsetof(cz_v3d_gl_vertex_t, nx) + 12 &&
               offsetof(cz_gl_ctx_t, cur_color) == offsetof(cz_gl_ctx_t, cur_normal) + 12, "a vertex takes both at once");
static void put_vertex(const cz_gl_ctx_t *c, cz_v3d_gl_vertex_t *v, float x, float y, float z)
{
    v->x = x;
    v->y = y;
    v->z = z;
    v->nx = c->cur_normal[0];
    v->ny = c->cur_normal[1];
    v->nz = c->cur_normal[2];
    v->r = c->cur_color[0];
    v->g = c->cur_color[1];
    v->b = c->cur_color[2];
}

/* The first vertex of a primitive, a quad's fourth, and after a state change. */
static __attribute__((noinline)) void gl_vertex_ask(cz_gl_ctx_t *c, float x, float y, float z)
{
    /* the 4th vertex of a quad brings the 1st and 3rd again: two triangles */
    const u32 need = (c->mode == GL_QUADS && (c->prim_n & 3u) == 3u) ? 3u : 1u;
    if (c->nverts + need > c->vert_max) {
        c->dropped++;
        return;
    }
    cz_v3d_gl_draw_t *d = c->ndraws ? &c->draws[c->ndraws - 1u] : NULL;
    if (d && c->new_prim && !c->dirty && c->hw_mode == CZ_V3D_PRIM_TRIANGLE_STRIP && d->mode == c->hw_mode && d->count >= 3u &&
        c->nverts + 4u <= c->vert_max) {
        /* A strip goes on where the last one ended: its last vertex and this
         * one again make triangles without an area.  The third extra vertex
         * keeps the turning direction (odd triangles of a strip turn). */
        const u32 extra = 2u + (d->count & 1u);
        cz_v3d_gl_vertex_t *v = &c->gverts[c->nverts];
        v[0] = v[-1];
        for (u32 i = 1; i < extra; i++)
            v[i] = (cz_v3d_gl_vertex_t){ x, y, z, c->cur_normal[0], c->cur_normal[1], c->cur_normal[2],
                                         c->cur_color[0], c->cur_color[1], c->cur_color[2] };
        c->nverts += extra;
        d->count += extra;
        c->joints += extra + 2u;
        c->new_prim = false;
    }
    if (!d || c->dirty || c->new_prim || d->mode != c->hw_mode) {
        if (!gl_open_draw(c)) {
            c->dropped++;
            return;
        }
        d = &c->draws[c->ndraws - 1u];
    }
    cz_v3d_gl_vertex_t *v = &c->gverts[c->nverts];
    if (need == 3u) {
        v[0] = c->gverts[c->nverts - 3u];
        v[1] = c->gverts[c->nverts - 1u];
        v += 2;
    }
    put_vertex(c, v, x, y, z);
    c->nverts += need;
    d->count += need;
    c->prim_n++;
    c->open = d;
}

void cz_gl_vertex(cz_gl_ctx_t *c, float x, float y, float z)
{
#ifdef CZ_GL_KERNEL
    if (!c->classic) {
        if (c == g_ctx) glVertex3f(x, y, z);
        return;
    }
#endif
    cz_v3d_gl_draw_t *d = c->open;
    const u32 n = c->nverts;
    if (!d || n >= c->vert_max || (c->prim_n & c->quad) == 3u) {
        gl_vertex_ask(c, x, y, z);
        return;
    }
    put_vertex(c, &c->gverts[n], x, y, z);
    c->nverts = n + 1u;
    c->prim_n++;
    d->count++;
}

float *cz_gl_current(cz_gl_ctx_t *c) { return c->cur_normal; }

bool cz_gl_add(cz_gl_ctx_t *c, const cz_v3d_gl_draw_t *s, const cz_v3d_gl_vertex_t *v, u32 n, bool join)
{
#ifdef CZ_GL_KERNEL
    if (!c->classic && classic_storage(c, false)) return false;
#endif
    if (n > c->vert_max - c->nverts) {
        c->dropped += n;
        return false;
    }
    enum { FROM = offsetof(cz_v3d_gl_draw_t, mode) };
    cz_v3d_gl_draw_t *d = c->ndraws ? &c->draws[c->ndraws - 1u] : NULL;
    if (!d || !join || d->first + d->count != c->nverts || (d->mode == CZ_V3D_PRIM_TRIANGLES && d->count % 3u) || memcmp((u8 *)d + FROM, (const u8 *)s + FROM, sizeof(*s) - FROM)) {
        gl_close_draw(c);
        if (c->ndraws >= CZ_V3D_GL_MAX_DRAWS) {
            c->dropped += n;
            return false;
        }
        d = &c->draws[c->ndraws++];
        *d = *s;
        d->first = c->nverts;
        d->count = 0;
    }
    memcpy(&c->gverts[c->nverts], v, n * sizeof(*v));
    c->nverts += n;
    d->count += n;
    stale(c);                     /* glVertex3f() opens its own draw   */
    return true;
}

u32 cz_gl_take_open(cz_gl_ctx_t *c, cz_v3d_gl_vertex_t out[3], u32 *total)
{
    const u32 n = c->prim_n;
    c->prim_n = 0;                       /* glEnd() has nothing left to drop  */
    cz_v3d_gl_draw_t *d = c->ndraws ? &c->draws[c->ndraws - 1u] : NULL;
    *total = n;
    if (!n || !d)
        return 0;
    stale(c);
    if (c->mode == GL_TRIANGLE_FAN || c->mode == GL_TRIANGLE_STRIP) {
        const u32 k = CZ_MIN(n, 2u);
        out[0] = c->mode == GL_TRIANGLE_FAN ? c->gverts[d->first] : c->gverts[c->nverts - k];
        out[1] = c->gverts[c->nverts - 1u];
        return k;
    }
    const u32 k = n % (c->mode == GL_QUADS ? 4u : 3u);
    memcpy(out, &c->gverts[c->nverts - k], k * sizeof(*out));
    c->nverts -= k;
    d->count -= CZ_MIN(k, d->count);
    if (!d->count)
        c->ndraws--;
    return k;
}

/* Shade one vertex with GL_LIGHT0 (ambient + directional diffuse). */
static void shade_vertex(cz_gl_ctx_t *c, float *rgb)
{
    if (!c->lighting || !c->light0)
        return;
    /* The normal into eye space: use the modelview's rotation part (no
     * normals were needed for scaling-only scenes; close enough for our
     * cube and documented as such). */
    /* The normal goes through the modelview's rotation part (its upper 3x3,
     * without the translation column). */
    const float *mv = c->stack[IDX_MODELVIEW][c->sp[IDX_MODELVIEW]];
    float n[3];
    for (int r2 = 0; r2 < 3; r2++)
        n[r2] = mv[0 * 4 + r2] * c->cur_normal[0] + mv[1 * 4 + r2] * c->cur_normal[1] +
                mv[2 * 4 + r2] * c->cur_normal[2];
    const float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l < 1e-6f)
        return;
    for (int i = 0; i < 3; i++)
        n[i] /= l;
    float d = -(n[0] * c->light_dir[0] + n[1] * c->light_dir[1] +
                n[2] * c->light_dir[2]);
    if (d < 0.0f) d = 0.0f;
    for (int i = 0; i < 3; i++) {
        float v = c->cur_color[i] * (c->light_amb[i] + d * c->light_diff[i]);
        rgb[i] = v > 1.0f ? 1.0f : v;
    }
}

void CLASSIC(glVertex3f)(float x, float y, float z)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!c || !c->in_begin)
        return;
    if (c->hw_vs) {
        cz_gl_vertex(c, x, y, z);
        return;
    }
    if (c->nverts >= c->vert_max)
        return;

    float in[4] = { x, y, z, 1.0f };
    const float *mv = c->stack[IDX_MODELVIEW][g_ctx->sp[IDX_MODELVIEW]];
    const float *pj = c->stack[IDX_PROJECTION][g_ctx->sp[IDX_PROJECTION]];
    float eye[4], clip[4];
    m_apply(mv, in, eye);
    m_apply(pj, eye, clip);
    /* Near-plane clip in the Option A sense: a vertex behind the camera has
     * w <= 0 and would wrap around the screen, so it is dropped (a triangle
     * that loses a vertex is skipped by glEnd's grouping). */
    if (clip[3] <= 0.0f) {
        CZ_LOGD("tinygl", "vertex behind near plane dropped (w=%d)",
                (int)(clip[3] * 1000.0f));
        return;
    }

    float rgb[3] = { c->cur_color[0], c->cur_color[1], c->cur_color[2] };
    shade_vertex(c, rgb);

    const float ndx = clip[0] / clip[3];
    const float ndy = clip[1] / clip[3];
    const float ndz = clip[2] / clip[3];
    /* NDC -> pixels: GL's Y points up, our framebuffer rows point down. */
    float px = c->viewport[0] + (ndx * 0.5f + 0.5f) * c->viewport[2];
    float py = c->viewport[1] + (0.5f - 0.5f * ndy) * c->viewport[3];
    int xs = (int)(px * 16.0f);
    int ys = (int)(py * 16.0f);
    if (xs > 32767) xs = 32767;
    if (xs < -32768) xs = -32768;
    if (ys > 32767) ys = 32767;
    if (ys < -32768) ys = -32768;

    cz_v3d_nv_vertex_t *v = &c->verts[c->nverts++];
    v->xs = (i16)xs;
    v->ys = (i16)ys;
    float zs = (ndz * 0.5f + 0.5f);
    if (zs < 0.0f) zs = 0.0f;
    if (zs > 1.0f) zs = 1.0f;
    v->zs = zs;
    v->rhw = 1.0f / clip[3];
    /* Broadcom QPU FMUL + PACK_MUL_8A..8D converts [0.0..1.0] floats to [0..255]. */
    v->r = rgb[0];
    v->g = rgb[1];
    v->b = rgb[2];
}

void CLASSIC(glEnd)(void)
{
    if (!g_ctx)
        return;
    cz_gl_ctx_t *c = g_ctx;
    /* OpenGL ignores the vertices of an unfinished triangle or quad; left
     * there, they would begin the next one. */
    const u32 rest = !c->hw_vs || !c->in_begin ? 0u : c->mode == GL_QUADS ? c->prim_n & 3u : c->mode == GL_TRIANGLES ? c->prim_n % 3u : 0u;
    if (rest) {
        c->nverts -= rest;
        c->draws[c->ndraws - 1u].count -= rest;
    }
    c->open = NULL;
    c->in_begin = false;   /* accumulation ends; submit happens in end_frame */
}

/* Expand what glBegin() promised into a triangle list.  Returns false when
 * the mode is not one of the hardware-supported ones. */
static bool emit_triangles(cz_gl_ctx_t *c, cz_v3d_frame_t *f)
{
    const u32 n = c->nverts;
    if (n == 0u)
        return false;
    if (c->mode == GL_TRIANGLES && (n % 3u) != 0u)
        return false;
    if ((c->mode == GL_QUADS && (n % 4u) != 0u) ||
        (c->mode == GL_TRIANGLE_STRIP && n < 3u))
        return false;

    static const struct { int gl; u32 hw; } modes[] = {
        { GL_TRIANGLES,          CZ_V3D_PRIM_TRIANGLES      },
        { GL_TRIANGLE_STRIP,     CZ_V3D_PRIM_TRIANGLE_STRIP },
        { GL_TRIANGLE_FAN,       CZ_V3D_PRIM_TRIANGLE_FAN   },
        { GL_QUADS,              CZ_V3D_PRIM_TRIANGLES      },
    };
    u32 hw = 0;
    for (unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
        if (modes[i].gl == c->mode) { hw = modes[i].hw; break; }

    f->verts = c->verts;
    f->count = n;              /* the V3D does strips and fans natively     */
    f->mode = hw;
    if (c->mode == GL_QUADS) {
        /* Quads become two triangles in the vertex stream: rewrite them.
         * (The V3D has no quad primitive, so this is a data expansion only,
         * never software rasterization.) */
        const u32 quads = n / 4u;
        if (quads * 6u > c->vert_max)
            return false;
        for (u32 q = quads; q-- > 0u;) {
            const cz_v3d_nv_vertex_t *src = &c->verts[q * 4u];
            cz_v3d_nv_vertex_t tri[6];
            memcpy(&tri[0], src, sizeof(tri[0]) * 3u);
            tri[3] = src[0];
            tri[4] = src[2];
            tri[5] = src[3];
            memcpy(&c->verts[q * 6u], tri, sizeof(tri));
        }
        f->count = quads * 6u;
    }
    return true;
}

#ifdef CZ_GL_KERNEL
int cz__gl_classic_end(cz_gl_ctx_t *ctx, u16 *dst_rgb565)
#else
int cz_gl_end_frame(cz_gl_ctx_t *ctx, u16 *dst_rgb565)
#endif
{
    cz_gl_ctx_t *c = ctx ? ctx : g_ctx;
    if (!c)
        return -CZ_EINVAL;

    if (!c->recorder && (c->w & 7)) return -CZ_EINVAL;
    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.w = c->w;
    f.h = c->h;
    f.out_rgb565 = dst_rgb565 ? dst_rgb565 : c->out;
    const u16 bg = pack565(c->clear);
    f.clear_rgb565 = bg;
    f.depth_test = c->depth_test;
    f.cull_back = c->cull_back;
    f.store_ms = true;

    if (c->hw_vs) {
        gl_close_draw(c);
        const u32 nd = c->ndraws;
        c->last_draws = nd;
        c->last_verts = c->nverts;
        c->last_dropped = c->dropped;
        c->ndraws = 0;
        c->nverts = 0;
        stale(c);
        c->tris_last = 0;
        if (nd == 0u)
            return 0;
        u32 tris = 0;
        for (u32 i = 0; i < nd; i++)
            tris += c->draws[i].mode == CZ_V3D_PRIM_TRIANGLES ? c->draws[i].count / 3u
                                                               : c->draws[i].count - 2u;
        tris -= CZ_MIN(tris, c->joints);
        c->joints = 0;
        if (c->recorder) {
            c->tris_last = tris;
            return (int)tris;
        }
        f.draws = c->draws;
        f.num_draws = nd;
        cz_v3d_stats_t st;
        const int rc = cz_v3d_submit_frame(&f, &st);
        if (rc < 0)
            return rc;
        c->tris_last = tris;
        return (int)tris;
    }

    /* Fill the background on the CPU only where nothing was drawn? No: the
     * hardware Clear Colors packet does it, so we leave the buffer alone.
     * CZ_UNUSED(bg) would lie though: bg is what the frame asks the HW to clear. */
    if (!emit_triangles(c, &f)) {
        c->tris_last = 0;
        c->nverts = 0;
        return 0;      /* nothing to draw: the hardware still keeps its state */
    }

    cz_v3d_stats_t st;
    const int rc = cz_v3d_submit_frame(&f, &st);
    c->tris_last = f.count / 3u;
    c->nverts = 0;
    if (rc < 0)
        return rc;
    return (int)c->tris_last;
}
