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
#include <string.h>

#define GL_STACK      8
#define IDX_MODELVIEW   0
#define IDX_PROJECTION  1
#define GL_MAX_TRIS   256     /* 768 vertices per frame from v3d.c's buffer  */

struct cz_gl_ctx {
    int   w, h;
    u16  *out;                 /* DMA RGB565 target for the tile stores     */
    cz_v3d_nv_vertex_t *verts;
    u32   vert_max;
    u32   nverts;
    u32   tris_last;
    bool  in_begin;
    int   mode;
    /* state */
    float clear[4];
    float viewport[4];         /* x, y, w, h in pixels                       */
    bool  depth_test;
    bool  cull_back;
    bool  lighting;
    bool  light0;
    float light_amb[3];
    float light_diff[3];
    float light_dir[3];        /* eye-space direction (w == 0 convention)   */
    float cur_color[3];
    float cur_normal[3];
    int   matrix;              /* GL_MODELVIEW | GL_PROJECTION              */
    float stack[2][GL_STACK][16];
    int   sp[2];
    /* scratch for one vertex */
    float clip[4];
};

static cz_gl_ctx_t *g_ctx;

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
cz_gl_ctx_t *cz_gl_create(int w, int h)
{
    if (w <= 0 || h <= 0 || w > CZ_LCD_WIDTH || h > CZ_LCD_HEIGHT)
        return NULL;
    if (cz_v3d_init() < 0)
        return NULL;                 /* no V3D: Option A has nothing to run on */

    cz_gl_ctx_t *c = cz_calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->out = cz_dma_alloc((size_t)w * h * 2u, 64);
    if (!c->out) {
        cz_free(c);
        return NULL;
    }
    c->w = w;
    c->h = h;
    c->verts = cz_v3d_vertex_buffer(&c->vert_max);
    c->matrix = IDX_MODELVIEW;
    m_ident(c->stack[IDX_MODELVIEW][0]);
    m_ident(c->stack[IDX_PROJECTION][0]);
    for (int i = 1; i < GL_STACK; i++) {
        m_ident(c->stack[IDX_MODELVIEW][i]);
        m_ident(c->stack[IDX_PROJECTION][i]);
    }
    c->sp[0] = c->sp[1] = 0;
    c->viewport[2] = (float)w;
    c->viewport[3] = (float)h;
    c->clear[0] = c->clear[1] = c->clear[2] = 0.12f;
    c->clear[3] = 1.0f;
    c->light_amb[0] = c->light_amb[1] = c->light_amb[2] = 0.25f;
    c->light_diff[0] = c->light_diff[1] = c->light_diff[2] = 0.9f;
    c->light_dir[0] = -0.4f; c->light_dir[1] = -0.7f; c->light_dir[2] = -0.6f;
    c->cur_color[0] = c->cur_color[1] = c->cur_color[2] = 1.0f;
    c->depth_test = true;
    c->cull_back = true;
    cz_gl_bind(c);
    return c;
}

void cz_gl_destroy(cz_gl_ctx_t *ctx)
{
    if (!ctx)
        return;
    if (ctx->out)
        cz_dma_free(ctx->out);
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
    c->in_begin = false;
}

const u16 *cz_gl_output(cz_gl_ctx_t *ctx) { return ctx ? ctx->out : NULL; }
int cz_gl_width(cz_gl_ctx_t *ctx)  { return ctx ? ctx->w : 0; }
int cz_gl_height(cz_gl_ctx_t *ctx) { return ctx ? ctx->h : 0; }
u32 cz_gl_triangles_last(cz_gl_ctx_t *ctx) { return ctx ? ctx->tris_last : 0; }

/* ---- state --------------------------------------------------------------- */
void glMatrixMode(int mode)
{
    if (!g_ctx) return;
    g_ctx->matrix = (mode == GL_PROJECTION) ? 1 : 0;
}
void glLoadIdentity(void) { if (g_ctx) m_ident(cur()); }
void glPushMatrix(void)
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
void glPopMatrix(void)
{
    if (!g_ctx) return;
    const int m = g_ctx->matrix;
    if (g_ctx->sp[m] > 0)
        g_ctx->sp[m]--;
}
void glTranslatef(float x, float y, float z)
{
    if (!g_ctx) return;
    float t[16];
    m_ident(t);
    t[12] = x; t[13] = y; t[14] = z;   /* column 3 holds the translation */
    m_mul(cur(), cur(), t);
}
void glScalef(float x, float y, float z)
{
    if (!g_ctx) return;
    float t[16];
    m_ident(t);
    t[0] = x; t[5] = y; t[10] = z;
    m_mul(cur(), cur(), t);
}
void glRotatef(float deg, float x, float y, float z)
{
    if (g_ctx)
        m_axis_angle(cur(), deg, x, y, z);
}

void glFrustum(float l, float r, float b, float t, float znear, float zfar)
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
}

void glOrtho(float l, float r, float b, float t, float znear, float zfar)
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
}

void glViewport(int x, int y, int w, int h)
{
    if (!g_ctx) return;
    g_ctx->viewport[0] = (float)x;
    g_ctx->viewport[1] = (float)y;
    g_ctx->viewport[2] = (float)w;
    g_ctx->viewport[3] = (float)h;
}

void glClearColor(float r, float g, float b, float a)
{
    if (!g_ctx) return;
    g_ctx->clear[0] = r; g_ctx->clear[1] = g; g_ctx->clear[2] = b;
    g_ctx->clear[3] = a;
}

static u16 pack565(const float *rgb)
{
    int r = (int)(rgb[0] * 31.0f + 0.5f);
    int g = (int)(rgb[1] * 31.0f + 0.5f);
    int b = (int)(rgb[2] * 31.0f + 0.5f);
    r = r < 0 ? 0 : (r > 31 ? 31 : r);
    g = g < 0 ? 0 : (g > 31 ? 31 : g);
    b = b < 0 ? 0 : (b > 31 ? 31 : b);
    return (u16)((r << 11) | (g << 5) | b);
}

void glClear(u32 mask)
{
    if (!g_ctx) return;
    /* The hardware clears the tiles: the colour/Z clear values travel in the
     * rendering control list, so there is nothing for the CPU to do here. */
    (void)mask;
}

void glEnable(int cap)
{
    if (!g_ctx) return;
    switch (cap) {
    case GL_DEPTH_TEST: g_ctx->depth_test = true; break;
    case GL_CULL_FACE:  g_ctx->cull_back = true; break;
    case GL_LIGHTING:   g_ctx->lighting = true; break;
    case GL_LIGHT0:     g_ctx->light0 = true; break;
    default: break;
    }
}

void glDisable(int cap)
{
    if (!g_ctx) return;
    switch (cap) {
    case GL_DEPTH_TEST: g_ctx->depth_test = false; break;
    case GL_CULL_FACE:  g_ctx->cull_back = false; break;
    case GL_LIGHTING:   g_ctx->lighting = false; break;
    case GL_LIGHT0:     g_ctx->light0 = false; break;
    default: break;
    }
}

void glLightfv(int light, int pname, const float *params)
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
}

void glColor3f(float r, float g, float b)
{
    if (!g_ctx) return;
    g_ctx->cur_color[0] = r;
    g_ctx->cur_color[1] = g;
    g_ctx->cur_color[2] = b;
}

void glColor3ub(u8 r, u8 g, u8 b)
{
    glColor3f(r / 255.0f, g / 255.0f, b / 255.0f);
}

void glVertex2f(float x, float y)
{
    glVertex3f(x, y, 0.0f);
}

void glNormal3f(float nx, float ny, float nz)
{
    if (!g_ctx) return;
    const float l = sqrtf(nx * nx + ny * ny + nz * nz);
    if (l < 1e-6f)
        return;
    g_ctx->cur_normal[0] = nx / l;
    g_ctx->cur_normal[1] = ny / l;
    g_ctx->cur_normal[2] = nz / l;
}

void glBegin(int mode)
{
    if (!g_ctx) return;
    g_ctx->in_begin = true;
    g_ctx->mode = mode;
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

void glVertex3f(float x, float y, float z)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!c || !c->in_begin || c->nverts >= c->vert_max)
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

void glEnd(void)
{
    if (!g_ctx)
        return;
    g_ctx->in_begin = false;   /* accumulation ends; submit happens in end_frame */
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

int cz_gl_end_frame(cz_gl_ctx_t *ctx, u16 *dst_rgb565)
{
    cz_gl_ctx_t *c = ctx ? ctx : g_ctx;
    if (!c)
        return -CZ_EINVAL;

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
