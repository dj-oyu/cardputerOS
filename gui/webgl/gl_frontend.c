/* Programmable profile: V3D coverage on hardware, pixel-centre coverage
 * on the emulator. Both execute the same linked graphics stages. */
#include "../../lib/tgl/shader_eval.h"
#include "../../lib/tgl/shader_native.h"
#include "native_probe.h"
#include <cz/webgl.h>
#include <cz/v3d.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <math.h>
#include <string.h>

#define GL_STACK 8
#define IDX_MODELVIEW 0
#define IDX_PROJECTION 1

#include "gl_arrays_priv.h"
#include "gl_texture_priv.h"
#include "gl_shader_priv.h"

typedef struct {
    float p[4], rgba[4], uv[2], vary[32];
} clip_vertex;
typedef struct {
    cz_v3d_nv_vertex_t v;
    float alpha, u, t;
} screen_vertex;
struct cz_webgl_context {
    int w, h, error, mode, viewport[4], box[4], matrix, sp[2], target_h;
    float stack[2][GL_STACK][16], clear[4], cur_color[4], cur_normal[3], light_dir[3], light_amb[3],
        light_diff[3];
    bool in_begin, lighting, light0, normalize, cull_back, depth_test, depth_write, offset, blend,
        scissor, stencil, fog, color_material, mask[4];
    int depth_func, front, cull, src, dst, equation, shade, material_mode, fog_mode;
    float depth_clear, range[2], factor, units, width, size, fog_color[4], density, start, end;
    float ambient[4], diffuse[4], emission[4], specular[4], shininess;
    int sfunc, sops[3];
    u8 sref, smask, swrite, sclear;
    float *z[RBO_COUNT + 1];
    u8 *st[RBO_COUNT + 1];
    u16 *out, *coverage, background;
    bool solid, fresh_z;
    clip_vertex assembly[4];
    u32 count, nverts, vert_max, tris_last, submitted;
    screen_vertex *queue, *saved;
    u8 *back_faces;
    u32 saved_count;
    float vary[32], (*vary_queue)[32];
    bool emulated, reference;
    gl_native_stats native;
    int failure;
    bool buffers_only, lost, msaa4;
    cz_gl_ctx_t *next;
    cz_thread_t *binding, *worker, *fence_owner;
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
};
/* Cooperative kernel: binding changes and wakeups have no intervening
 * blocking calls. Only the worker may use a submitted context until done. */
static cz_gl_ctx_t *contexts, *frame_owner, *submitting;
static cz_waitq_t frame_events = CZ_WAITQ_INIT(frame_events);
static cz_gl_fence_t next_fence;
static cz_gl_ctx_t *gl_current(void)
{
    cz_thread_t *self = cz_thread_self();
    for (cz_gl_ctx_t *c = contexts; c; c = c->next) {
        if (c->worker && c->worker == self) return c;
        if (c->binding != self) continue;
        if (c->worker) cz_wait_event(&frame_events, !c->worker, -1);
        return c;
    }
    return NULL;
}
#define g_ctx gl_current()
static gl_array_source_t *arrays_fixed(int cap);
static void gl_error(int err)
{
    if (g_ctx && !g_ctx->error)
        g_ctx->error = err;
}
static bool gl_inside(void) { return g_ctx && g_ctx->in_begin; }
static bool outside(void)
{
    if (gl_inside())
        gl_error(GL_INVALID_OPERATION);
    return g_ctx && !g_ctx->lost && !gl_inside();
}
static bool gl_valid_mode(int m) { return m >= GL_POINTS && m <= GL_QUADS; }
static float sat(float x) { return x > 0 ? (x < 1 ? x : 1) : 0; }
static bool gl_sync(void);
#include "gl_limits.inc"
/* Scope accounting to dynamic GL resources. The context and its fixed
 * vertex queue and LCD target are allocated separately at creation. */
#define cz_malloc(n) gl_payload((n), 1, false, false)
#define cz_calloc(n,w) gl_payload((n), (w), true, false)
#define cz_dma_alloc(n,a) gl_payload((n), 1, false, true)
#define cz_free(p) gl_release((p), false)
#define cz_dma_free(p) gl_release((p), true)
static void gl_drop_slot(cz_gl_ctx_t *c, int slot)
{
    if (c->z[slot])
        gl_depth_release(c->z[slot]);
    if (c->st[slot])
        cz_free(c->st[slot]);
    c->z[slot] = NULL;
    c->st[slot] = NULL;
}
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
        out[r] = m[0 * 4 + r] * in[0] + m[1 * 4 + r] * in[1] + m[2 * 4 + r] * in[2] +
                 m[3 * 4 + r] * in[3];
}

/* Rotate about an arbitrary axis: the classic GL angle-axis construction. */
static void m_axis_angle(float *m, float deg, float x, float y, float z)
{
    const float l = sqrtf(x * x + y * y + z * z);
    if (l < 1e-6f)
        return;
    x /= l;
    y /= l;
    z /= l;
    const float a = deg * (3.14159265358979f / 180.0f);
    const float c = cosf(a), s = -sinf(a), t = 1.0f - c;
    /* Column-major, like every matrix in this frontend: each group of four
     * numbers is one column of the classic angle-axis rotation. */
    float r[16] = {
        t * x * x + c,
        t * y * x - s * z,
        t * z * x + s * y,
        0.0f,
        t * x * y + s * z,
        t * y * y + c,
        t * z * y - s * x,
        0.0f,
        t * x * z - s * y,
        t * y * z + s * x,
        t * z * z + c,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
    };
    m_mul(m, m, r);
}

static float *cur(void)
{
    cz_gl_ctx_t *c = g_ctx;
    return c->stack[c->matrix][c->sp[c->matrix]];
}

void glMatrixMode(int mode)
{
    if (!outside())
        return;
    if (mode != GL_PROJECTION && mode != GL_MODELVIEW)
        return gl_error(GL_INVALID_ENUM);
    g_ctx->matrix = (mode == GL_PROJECTION) ? 1 : 0;
}
void glLoadIdentity(void)
{
    if (outside())
        m_ident(cur());
}
void glPushMatrix(void)
{
    if (!outside())
        return;
    const int m = g_ctx->matrix;
    if (g_ctx->sp[m] + 1 >= GL_STACK) {
        gl_error(GL_STACK_OVERFLOW);
        return;
    }
    memcpy(g_ctx->stack[m][g_ctx->sp[m] + 1], g_ctx->stack[m][g_ctx->sp[m]], 16 * sizeof(float));
    g_ctx->sp[m]++;
}
void glPopMatrix(void)
{
    if (!outside())
        return;
    const int m = g_ctx->matrix;
    if (g_ctx->sp[m] > 0)
        g_ctx->sp[m]--;
    else
        gl_error(GL_STACK_UNDERFLOW);
}
void glTranslatef(float x, float y, float z)
{
    if (!outside())
        return;
    float t[16];
    m_ident(t);
    t[12] = x;
    t[13] = y;
    t[14] = z; /* column 3 holds the translation */
    m_mul(cur(), cur(), t);
}
void glScalef(float x, float y, float z)
{
    if (!outside())
        return;
    float t[16];
    m_ident(t);
    t[0] = x;
    t[5] = y;
    t[10] = z;
    m_mul(cur(), cur(), t);
}
void glRotatef(float deg, float x, float y, float z)
{
    if (outside())
        m_axis_angle(cur(), deg, x, y, z);
}

void glFrustum(float l, float r, float b, float t, float znear, float zfar)
{
    if (!outside())
        return;
    if (l == r || b == t || znear == zfar || znear <= 0 || zfar <= 0)
        return gl_error(GL_INVALID_VALUE);
    /* The classic GLU frustum in column-major order. */
    const float m[16] = {
        (2.0f * znear) / (r - l),
        0.0f,
        0,
        0.0f,
        0.0f,
        (2.0f * znear) / (t - b),
        0,
        0.0f,
        (r + l) / (r - l),
        (t + b) / (t - b),
        -(zfar + znear) / (zfar - znear),
        -1.0f,
        0.0f,
        0.0f,
        -(2.0f * zfar * znear) / (zfar - znear),
        0.0f,
    };
    m_mul(cur(), cur(), m);
}

void glOrtho(float l, float r, float b, float t, float znear, float zfar)
{
    if (!outside())
        return;
    if (l == r || b == t || znear == zfar)
        return gl_error(GL_INVALID_VALUE);
    /* The classic GLU ortho in column-major order. */
    const float m[16] = {
        2.0f / (r - l),
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        2.0f / (t - b),
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        -2.0f / (zfar - znear),
        0.0f,
        -(l + r) / (r - l),
        -(t + b) / (t - b),
        -(zfar + znear) / (zfar - znear),
        1.0f,
    };
    m_mul(cur(), cur(), m);
}

void glViewport(int x, int y, int w, int h)
{
    if (!outside())
        return;
    if (w < 0 || h < 0)
        return gl_error(GL_INVALID_VALUE);
    g_ctx->viewport[0] = x;
    g_ctx->viewport[1] = y;
    g_ctx->viewport[2] = w;
    g_ctx->viewport[3] = h;
}

void glLoadMatrixf(const float *m)
{
    if (outside()) {
        if (!m)
            return gl_error(GL_INVALID_VALUE);
        memcpy(cur(), m, 16 * sizeof(float));
    }
}
void glMultMatrixf(const float *m)
{
    if (outside()) {
        if (!m)
            return gl_error(GL_INVALID_VALUE);
        m_mul(cur(), cur(), m);
    }
}
#include "gl_state.inc"
static bool shader_fragment(cz_gl_ctx_t *, unsigned, float [3], float, int, int, float, int, int, float [4]);
#include "gl_surface.inc"
#include "gl_geometry.inc"
#include "gl_texture.inc"
static bool native_draw(unsigned first, unsigned count, const u8 *indices, size_t width);
#include "gl_arrays.inc"
#include "gl_shader.inc"
#include "gl_native.inc"
#undef cz_malloc
#undef cz_calloc
#undef cz_dma_alloc
#undef cz_free
#undef cz_dma_free

#include "gl_frame.inc"

/* ---- context ------------------------------------------------------------- */
cz_gl_ctx_t *cz_gl_create(int w, int h)
{
    if (w <= 0 || h <= 0 || w > CZ_LCD_WIDTH || h > CZ_LCD_HEIGHT)
        return NULL;
    bool emulated = cz_is_emulated();
    if (!emulated && cz_v3d_init() < 0)
        return NULL; /* no V3D: Option A has nothing to run on */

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

    c->emulated = emulated;
    c->vert_max = 3072;
    if (!emulated) {
        u32 max = 0;
        if (!cz_v3d_vertex_buffer(&max)) max = 0;
        c->vert_max = CZ_MIN(c->vert_max, max);
    }
    if (c->vert_max < 3 ||
        !(c->queue = cz_calloc(1, c->vert_max * sizeof(*c->queue) + c->vert_max / 3))) {
        cz_dma_free(c->out);
        cz_free(c);
        return NULL;
    }
    c->back_faces = (u8 *)(c->queue + c->vert_max);
    memset(c->out, 0, (size_t)w * h * 2);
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
    c->light_dir[0] = -0.4f;
    c->light_dir[1] = -0.7f;
    c->light_dir[2] = -0.6f;
    c->cur_color[0] = c->cur_color[1] = c->cur_color[2] = 1.0f;
    c->depth_test = true;
    c->cull_back = true;

    c->box[2] = w;
    c->box[3] = h;
    c->solid = c->fresh_z = true;
    c->cur_color[3] = c->cur_normal[2] = c->depth_clear = c->range[1] = c->width = c->size =
        c->density = c->end = 1;
    c->depth_write = true;
    c->depth_func = GL_LEQUAL;
    c->front = GL_CCW;
    c->cull = GL_BACK;
    c->max_bytes = GL_PAYLOAD_LIMIT;
    c->max_objects = ~0u;
    c->src_alpha = c->src = GL_ONE;
    c->eq_alpha = c->equation = GL_FUNC_ADD;
    c->shade = GL_SMOOTH;
    c->fog_mode = GL_EXP;
    c->color_material = true;
    c->material_mode = GL_AMBIENT_AND_DIFFUSE;
    c->back_func = c->sfunc = GL_ALWAYS;
    c->back_mask = c->back_write = c->smask = c->swrite = 255;
    for (int i = 0; i < 3; i++)
        c->back_ops[i] = c->sops[i] = GL_KEEP;
    for (int i = 0; i < 4; i++) {
        c->mask[i] = true;
        c->ambient[i] = c->diffuse[i] = 1;
    }
    arrays_init(c);
    texture_init(c);
    shader_init(c);
    c->next = contexts;
    contexts = c;
    cz_gl_bind(c);
    return c;
}
void cz_gl_destroy(cz_gl_ctx_t *c)
{
    if (!c)
        return;
    if (c->binding && c->binding != cz_thread_self()) return;
    if (c->worker) cz_wait_event(&frame_events, !c->worker, -1);
    if (frame_owner == c) frame_owner = NULL;
    cz_gl_ctx_t **link = &contexts;
    while (*link && *link != c) link = &(*link)->next;
    if (!*link) return;
    *link = c->next;
    cz_waitq_wake_all(&frame_events);
    shader_destroy(c);
    arrays_destroy(c);
    texture_destroy(c);
    for (int i = 0; i <= RBO_COUNT; i++)
        gl_drop_slot(c, i);
    if (c->coverage)
        gl_release(c->coverage, true);
    if (c->saved)
        gl_release(c->saved, false);
    gl_release(c->vary_queue, false);
    cz_free(c->queue);
    cz_dma_free(c->out);
    cz_free(c);
}
void cz_gl_bind(cz_gl_ctx_t *ctx)
{
    if (!ctx) return;
    cz_thread_t *self = cz_thread_self();
    if ((ctx->binding && ctx->binding != self) ||
        (ctx->worker && ctx->fence_owner != self)) return;
    if (ctx->worker) cz_wait_event(&frame_events, !ctx->worker, -1);
    for (cz_gl_ctx_t *c = contexts; c; c = c->next)
        if (c->binding == self) c->binding = NULL;
    ctx->binding = self;
}

void cz_gl_begin_frame(cz_gl_ctx_t *ctx)
{
    cz_gl_bind(ctx);
    if (ctx && (ctx->binding != cz_thread_self() || ctx->lost)) return;
    cz_gl_ctx_t *c = g_ctx;
    if (!c || c->lost)
        return;
    c->nverts = c->submitted = 0;
    c->failure = 0;
    c->in_begin = false;
}

const u16 *cz_gl_output(cz_gl_ctx_t *ctx)
{
    if (!ctx) return NULL;
    if (ctx->worker) cz_wait_event(&frame_events, !ctx->worker, -1);
    return ctx->lost ? NULL : ctx->out;
}
int cz_gl_width(cz_gl_ctx_t *ctx) { return ctx ? ctx->w : 0; }
int cz_gl_height(cz_gl_ctx_t *ctx) { return ctx ? ctx->h : 0; }
u32 cz_gl_triangles_last(cz_gl_ctx_t *ctx) { return ctx ? ctx->tris_last : 0; }

int cz_gl_end_frame(cz_gl_ctx_t *ctx, u16 *dst)
{
    cz_gl_bind(ctx);
    cz_gl_ctx_t *c = g_ctx;
    if (!c || (ctx && ctx != c) || c->in_begin) return -CZ_EINVAL;
    if (!c->lost) submit_batch(true);
    else if (!c->failure) c->failure = -CZ_EIO;
    if (frame_owner == c) {
        frame_owner = NULL;
        cz_waitq_wake_all(&frame_events);
    }
    c->tris_last = c->submitted;
    if (c->failure)
        return c->failure;
    if (dst && dst != c->out)
        memcpy(dst, c->out, (size_t)c->w * c->h * 2);
    return (int)c->submitted;
}
