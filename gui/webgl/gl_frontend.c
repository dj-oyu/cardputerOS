/* Programmable profile: V3D coverage on hardware, pixel-centre coverage
 * on the emulator. Both execute the same linked graphics stages. */
#include "../../lib/tgl/shader_eval.h"
#include "../../lib/tgl/shader_native.h"
#include "native_probe.h"
#include <cz/gl.h>
#include <cz/gfx.h>
#include <cz/v3d.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <math.h>
#include <string.h>

#define GL_STACK CZ_GL_MATRIX_DEPTH
#define IDX_MODELVIEW 0
#define IDX_PROJECTION 1

#define CZ_GL_EXTENDED_IMPL 1
#include "../tinygl/gl_context.h"

/* Cooperative kernel: binding changes and wakeups have no intervening
 * blocking calls. Only the worker may use a submitted context until done. */
static cz_gl_ctx_t *contexts, *frame_owner, *submitting;
static cz_waitq_t frame_events = CZ_WAITQ_INIT(frame_events);
static cz_gl_fence_t next_fence;
cz_gl_ctx_t *cz__gl_bound(void)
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
/* Bind promotes the chosen live context. Recheck ownership on every call
 * since a thread switch or worker submission need not change the list. */
static inline cz_gl_ctx_t *gl_hot_context(void)
{
    cz_gl_ctx_t *c = contexts;
#if defined(CZ_USER_LIB) && defined(__aarch64__)
    /* libcz stores the running thread here (see ucz_core.c). */
    cz_thread_t *self;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(self));
#else
    cz_thread_t *self = cz_thread_self();
#endif
    /* A miss must tail-call the general entry point. Keeping the wait
     * path out of line avoids saving arguments on every vertex. */
    if (!c) return NULL;
    /* Read both adjacent pointers before branching on either. */
    cz_thread_t *owner = c->binding, *worker = c->worker;
    return owner == self && !worker ? c : NULL;
}

static cz_gl_ctx_t *gl_current(void)
{
    cz_gl_ctx_t *c = cz__gl_bound();
    return c && !c->classic ? c : NULL;
}
static bool classic_bound(void)
{
    cz_gl_ctx_t *c = cz__gl_bound();
    return c && c->classic;
}
#define g_ctx gl_current()
static gl_array_source_t *arrays_fixed(int cap);
static void gl_error(int err)
{
    if (g_ctx && !g_ctx->error)
        g_ctx->error = err;
}
static bool gl_inside(void) { return g_ctx && g_ctx->in_begin; }
static void flush_stream(cz_gl_ctx_t *c);
static void layer_flush(cz_gl_ctx_t *c);
static bool outside_arrays(void)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!c) return false;
    if (c->in_begin) {
        gl_error(GL_INVALID_OPERATION);
        return false;
    }
    /* Both array updates and other state changes invalidate the proof
     * that a client pointer can feed the packed layer directly. */
    c->layer_client = NULL;
    if (c->batch_count) flush_stream(c);
    return !c->lost;
}
#ifndef CZ_USER_LIB
static bool pack_pending(cz_gl_ctx_t *c);
static bool pack_append(cz_gl_ctx_t *, unsigned, unsigned, const u8 *, size_t);
static bool pending_vbo(const cz_gl_ctx_t *c)
{
    return c && c->batch_count && !c->batch_stride && !c->layer && !c->in_begin &&
           !c->lost && !c->failure && !c->draining;
}
#endif
/* Layer batches own their attributes already. A pending VBO batch
 * must gather its old attributes before a setter replaces them. */
static bool outside_attributes(void)
{
    cz_gl_ctx_t *c = gl_hot_context();
    if (c && c->batch_stride && c->batch_count && !c->in_begin && !c->lost &&
        !c->failure && !c->draining) return true;
#ifndef CZ_USER_LIB
    if (pending_vbo(c) && pack_pending(c)) return true;
#endif
    return outside_arrays();
}
static bool outside(void)
{
    if (!outside_arrays()) return false;
    cz_gl_ctx_t *c = g_ctx;
    if (c->layer_count) layer_flush(c);
    c->layer_ready = false;
    return true;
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
    c->packed_z[slot] = false;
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
    if (classic_bound()) return CLASSIC(glMatrixMode)(mode);
    if (!outside())
        return;
    if (mode != GL_PROJECTION && mode != GL_MODELVIEW && mode != GL_TEXTURE)
        return gl_error(GL_INVALID_ENUM);
    g_ctx->matrix = mode == GL_TEXTURE ? 2 : mode == GL_PROJECTION;
}
void glLoadIdentity(void)
{
    if (classic_bound()) return CLASSIC(glLoadIdentity)();
    if (outside())
        m_ident(cur());
}
void glPushMatrix(void)
{
    if (classic_bound()) return CLASSIC(glPushMatrix)();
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
    if (classic_bound()) return CLASSIC(glPopMatrix)();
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
    if (classic_bound()) return CLASSIC(glTranslatef)(x, y, z);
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
    if (classic_bound()) return CLASSIC(glScalef)(x, y, z);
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
    if (classic_bound()) return CLASSIC(glRotatef)(deg, x, y, z);
    if (outside())
        m_axis_angle(cur(), deg, x, y, z);
}

void glFrustum(float l, float r, float b, float t, float znear, float zfar)
{
    if (classic_bound()) return CLASSIC(glFrustum)(l, r, b, t, znear, zfar);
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
    if (classic_bound()) return CLASSIC(glOrtho)(l, r, b, t, znear, zfar);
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
    if (classic_bound()) return CLASSIC(glViewport)(x, y, w, h);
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
    if (classic_bound()) return CLASSIC(glLoadMatrixf)(m);
    if (outside()) {
        if (!m)
            return gl_error(GL_INVALID_VALUE);
        memcpy(cur(), m, 16 * sizeof(float));
    }
}
void glMultMatrixf(const float *m)
{
    if (classic_bound()) return CLASSIC(glMultMatrixf)(m);
    if (outside()) {
        if (!m)
            return gl_error(GL_INVALID_VALUE);
        m_mul(cur(), cur(), m);
    }
}
#include "gl_coverage.inc"
static float *layer_map(cz_gl_ctx_t *c);
static void layer_make_room(cz_gl_ctx_t *c);
static bool layer_submit(cz_gl_ctx_t *c, const float *stream, unsigned count);
#include "gl_state.inc"
static bool shader_fragment(cz_gl_ctx_t *, unsigned, float [3], float, int, int, float, int, int, float [4], const float *, const float *);
#include "gl_damage.inc"
#ifndef CZ_USER_LIB
static void discard_uniform_runs(cz_gl_ctx_t *c);
#endif
#include "gl_surface.inc"
#include "gl_geometry.inc"
#include "gl_texture.inc"
#include "gl_blit.inc"
static bool native_draw(unsigned first, unsigned count, const u8 *indices, size_t width);
#ifndef CZ_USER_LIB
static bool native_feedback(unsigned first, unsigned count, bool raster);
static bool extend_stream(cz_gl_ctx_t *, unsigned, unsigned);
#endif
#if (defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)) && !defined(CZ_USER_LIB)
static bool fullscreen_draw(unsigned first, unsigned count);
#endif
static bool elf_append_xy(cz_gl_ctx_t *, const u8 *, unsigned);
static bool elf_append_xyz(cz_gl_ctx_t *, const u8 *, unsigned);
static bool layer_gather(cz_gl_ctx_t *, unsigned, unsigned, const u8 *, size_t);
#include "gl_arrays.inc"
#include "gl_shader.inc"
#include "gl_blocks.inc"
#include "gl_stream_layout.inc"
#include "gl_envelope.inc"
#include "gl_elf_draw.inc"
#ifndef CZ_USER_LIB
#include "gl_elf_link.inc"
#include "gl_native.inc"
#include "gl_native_feedback.inc"
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
#include "gl_fullscreen.inc"
#endif
#endif
#ifndef CZ_USER_LIB
#include "gl_c43.inc"
static void discard_uniform_runs(cz_gl_ctx_t *c)
{
    if (c->runs) c->runs->n = c->runs->vertices = c->runs->words = 0;
}

static void flush_uniform_runs(cz_gl_ctx_t *c, unsigned count)
{
    struct uniform_runs *r = c->runs;
    sg_binary *b = sg_current();
    unsigned first = c->batch_indexed ? 0 : c->batch_first;
    const u8 *indices = c->batch_indexed ? (const u8 *)c->batch_indices : NULL;
    c->batch_indexed = false;
    if (count > r->vertices)
        r->range[r->n++] = (cz_v3d_linked_range_t){
            .vertex_uniforms=b->values[0], .fragment_uniforms=b->values[1],
            .count=count - r->vertices
        };
    if (c->batch_stride) {
        elf_flush_gather(c, count);
        discard_uniform_runs(c);
        return;
    }
    glBegin(GL_TRIANGLES);
    if (!c->in_begin) { discard_uniform_runs(c); return; }
    bool done = native_draw(first, count, indices, sizeof(u32));
    glEnd();
    unsigned n = r->n;
    discard_uniform_runs(c);
    if (done) return;

    /* If the combined gather or driver allocation did not fit, replay
     * the original ranges with the values active at each draw. */
    u32 *vs = b->values[0], *fs = b->values[1];
    c->batch_calls = 1;
    for (unsigned i = 0; i < n && !c->failure; ++i) {
        const cz_v3d_linked_range_t *run = &r->range[i];
        b->values[0] = (u32 *)run->vertex_uniforms;
        b->values[1] = (u32 *)run->fragment_uniforms;
        arrays_draw(GL_TRIANGLES, first, run->count, indices, sizeof(u32), 1);
        if (indices) indices += run->count * sizeof(u32);
        else first += run->count;
    }
    b->values[0] = vs;
    b->values[1] = fs;
}
#endif
/* Validated VBO ranges and private triangle snapshots. State mutations
 * drain it first. Recheck the actual VBO span in native_draw but avoid
 * repeating array preflight and glBegin/glEnd on the common path. */
static void flush_stream(cz_gl_ctx_t *c)
{
    if (!c->batch_count) return;
#ifndef CZ_USER_LIB
    if (c->batch_projected) project_drain(c);
#endif
    unsigned count = c->batch_count;
    c->batch_int_xy = NULL;
    c->batch_xyz = false;
    c->batch_count = 0;
    c->draining = true;
#ifndef CZ_USER_LIB
    if (c->packed_words) {
        flush_packed(c, count);
        discard_uniform_runs(c);
        c->draining = false;
        return;
    }
    if (c->runs && c->runs->n) {
        flush_uniform_runs(c, count);
        c->draining = false;
        return;
    }
    if (c->batch_indexed) {
        c->batch_indexed = false;
        arrays_draw(GL_TRIANGLES, 0, count, (const u8 *)c->batch_indices, sizeof(u32), 1);
        c->draining = false;
        return;
    }
#endif
    if (c->batch_stride) {
        elf_flush_gather(c, count);
        c->draining = false;
        return;
    }
    if (c->mode != GL_TRIANGLES || c->lost || c->in_begin ||
        !native_draw(c->batch_first, count, NULL, 0))
        arrays_draw(GL_TRIANGLES, c->batch_first, count, NULL, 0, 1);
    c->draining = false;
}
#include "gl_queries.inc"
#undef cz_malloc
#undef cz_calloc
#undef cz_dma_alloc
#undef cz_free
#undef cz_dma_free

#include "gl_frame.inc"
#include "gl_sync.inc"
#include "gl_overlay.inc"

static void free_output(cz_gl_ctx_t *c)
{
#ifdef CZ_USER_LIB
    if (cz_is_emulated()) {
#else
    if (c->cached_output) {
#endif
        cz_free(c->out);
        return;
    }
    cz_dma_free(c->out);
}

/* ---- context ------------------------------------------------------------- */
static bool gl_target_dimensions(int w, int h)
{
    return w > 0 && h > 0 && w <= GL_TARGET_SIZE && h <= GL_TARGET_SIZE;
}

static u16 *alloc_output(int w, int h, bool rgba, bool cached)
{
    /* The public picture stays tightly packed. Reserve a final whole tile
     * row group even when the visible height is not a multiple of four. */
    size_t bytes = (size_t)w * CZ_ALIGN_UP(h, 4) * (rgba ? 4u : 2u);
#ifdef CZ_USER_LIB
    if (cz_is_emulated()) return cz_calloc(1, bytes);
    if (cached) {
        extern void *cz__gl_elf_surface(size_t);
        size_t padded = (size_t)CZ_ALIGN_UP(w, 16) * CZ_ALIGN_UP(h, 4) * 2u;
        u16 *out = cz__gl_elf_surface(padded);
        if (out) memset(out, 0, bytes);
        return out;
    }
#endif
    /* The final tile row and the last line affected by cache maintenance
     * must belong entirely to this allocation, even on odd-sized resizes. */
    if (cached) bytes = CZ_ALIGN_UP(bytes, 64);
    u16 *out = cached ? cz_memalign(64, bytes) : cz_dma_alloc(bytes, 64);
    if (out) memset(out, 0, bytes);
    return out;
}

int cz_gl_resize(cz_gl_ctx_t *c, int w, int h)
{
    if (!c || c->classic || !gl_target_dimensions(w, h)) return -CZ_EINVAL;
    if (c->lost) return -CZ_EIO;
    if (c->binding != cz_thread_self() || c->worker || c->in_begin ||
        c->nverts || c->batch_count || c->layer_count || submitting == c || frame_owner == c) return -CZ_EBUSY;
    if (c->w == w && c->h == h) return 0;

    /* Keep the old frame intact on allocation failure. Only slot zero
     * belongs to the default target. FBOs and all GL state survive. */
    u16 *out = alloc_output(w, h, c->rgba_default, c->cached_output);
    if (!out) return -CZ_ENOMEM;
    free_output(c);
    sample_release(c);
    gl_drop_slot(c, 0);
    c->saved_count = 0;
    damage_full(c);
    c->out = out;
    c->w = w;
    c->h = h;
#ifndef CZ_USER_LIB
    c->emulated = cz_is_emulated() || (w & 7);
#endif
    c->solid = c->fresh_z = true;
    c->layer_ready = false;
    c->pending_clear = false;
    c->background = c->clear_rgba = 0;
    return 0;
}

static cz_gl_ctx_t *create_surface(int w, int h, bool rgba, bool cached)
{
    if (!gl_target_dimensions(w, h))
        return NULL;
#ifdef CZ_USER_LIB
    extern int cz__gl_profile(void);
    int profile = cz__gl_profile();
    if (profile < 0) return NULL;
    if (!profile && !cz_is_emulated()) return (cached || rgba || (w & 7)) ? NULL : cz__gl_create_sketch(w, h);
    bool emulated = true; /* CPU fallback stays private even when linked draws use V3D. */
#else
    bool emulated = cz_is_emulated();
#endif
    if (!emulated && cz_v3d_init() < 0)
        return NULL; /* no V3D: Option A has nothing to run on */

    cz_gl_ctx_t *c = cz_calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->rgba_default = rgba;
    c->cached_output = cached;
    c->out = alloc_output(w, h, rgba, cached);
    if (!c->out) {
        cz_free(c);
        return NULL;
    }
    c->w = w;
    c->h = h;

    /* Keep legacy coverage off unaligned surfaces. Linked shaders use
     * their own aligned working planes in submit_pitched. */
    c->emulated = emulated || (w & 7);
    c->vert_max = 3072;
    if (!emulated) {
        u32 max = 0;
        if (!cz_v3d_vertex_buffer(&max)) max = 0;
        c->vert_max = CZ_MIN(c->vert_max, max);
    }
    if (c->vert_max < 3 ||
        !(c->queue = cz_calloc(1, c->vert_max * sizeof(*c->queue) + c->vert_max / 3))) {
        free_output(c);
        cz_free(c);
        return NULL;
    }
    c->back_faces = (u8 *)(c->queue + c->vert_max);
    c->matrix = IDX_MODELVIEW;
    m_ident(c->stack[2][0]);
    m_ident(c->stack[IDX_MODELVIEW][0]);
    m_ident(c->stack[IDX_PROJECTION][0]);
    for (int i = 1; i < GL_STACK; i++) {
        m_ident(c->stack[IDX_MODELVIEW][i]);
        m_ident(c->stack[IDX_PROJECTION][i]);
    }
    c->sp[0] = c->sp[1] = 0;
    c->viewport[2] = w;
    c->viewport[3] = h;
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
    c->sample_value = 1;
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
    cz__gl_register(c);
    cz_gl_bind(c);
    return c;
}
cz_gl_ctx_t *cz_gl_create(int w, int h) { return create_surface(w, h, false, false); }
cz_gl_ctx_t *cz_gl_create_cached(int w, int h) { return create_surface(w, h, false, true); }
cz_gl_ctx_t *cz_gl_create_rgba(int w, int h) { return create_surface(w, h, true, false); }

void cz__gl_register(cz_gl_ctx_t *c)
{
    c->next = contexts;
    contexts = c;
}
void cz_gl_destroy(cz_gl_ctx_t *c)
{
    if (!c)
        return;
    if ((c->binding && c->binding != cz_thread_self()) ||
        (c->worker && render_owner != cz_thread_self())) return;
    if (c->worker) cz_wait_event(&frame_events, !c->worker, -1);
    if (frame_owner == c) frame_owner = NULL;
    cz_gl_ctx_t **link = &contexts;
    while (*link && *link != c) link = &(*link)->next;
    if (!*link) return;
    *link = c->next;
    cz_waitq_wake_all(&frame_events);
    cz_free(c->heap_verts);
    cz_free(c->draws);
    layer_release(c);
    shader_destroy(c);
    sample_release(c);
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
    free_output(c);
    cz_free(c);
}
void cz_gl_bind(cz_gl_ctx_t *ctx)
{
    if (!ctx) return;
    cz_thread_t *self = cz_thread_self();
    if ((ctx->binding && ctx->binding != self) ||
        (ctx->worker && render_owner != self)) return;
    if (ctx->worker) cz_wait_event(&frame_events, !ctx->worker, -1);
    if (contexts == ctx && ctx->binding == self) return;
    cz_gl_ctx_t **bound = NULL;
    for (cz_gl_ctx_t **link = &contexts; *link; link = &(*link)->next) {
        if ((*link)->binding == self) (*link)->binding = NULL;
        if (*link == ctx) bound = link;
    }
    /* No blocking calls from the scan to the splice. Only promote a
     * registered context, keeping destruction and fallback lookup on
     * the same authoritative list. */
    if (bound && bound != &contexts) {
        *bound = ctx->next;
        ctx->next = contexts;
        contexts = ctx;
    }
    ctx->binding = self;
}

void cz_gl_begin_frame(cz_gl_ctx_t *ctx)
{
    cz_gl_bind(ctx);
    if (ctx && (ctx->binding != cz_thread_self() || ctx->lost)) return;
    cz_gl_ctx_t *c = cz__gl_bound();
    if (!c || c->lost) return;
    if (c->classic) {
        c->ndraws = c->dropped = 0;
        c->dirty = true;
        c->open = NULL;
    }
    if (c->batch_count) flush_stream(c);
    if (c->layer_count && !c->in_begin) layer_flush(c);
    c->layer_count = 0;
    c->layer_active = c->layer_ready = false;
    c->nverts = c->submitted = 0;
    c->failure = 0;
    c->in_begin = false;
}

const u16 *cz_gl_output(cz_gl_ctx_t *ctx)
{
    if (!ctx) return NULL;
    if (ctx->worker) cz_wait_event(&frame_events, !ctx->worker, -1);
    if (ctx->layer_count && !ctx->in_begin && ctx == g_ctx) layer_flush(ctx);
    if (ctx->batch_count && ctx == g_ctx) flush_stream(ctx);
    if (!ctx->lost) resolve_clear(ctx);
    return ctx->lost || ctx->rgba_default ? NULL : ctx->out;
}
const u8 *cz_gl_output_rgba(cz_gl_ctx_t *ctx)
{
    if (!ctx || !ctx->rgba_default) return NULL;
    if (ctx->worker) cz_wait_event(&frame_events, !ctx->worker, -1);
    if (ctx->batch_count && ctx == g_ctx) flush_stream(ctx);
    return ctx->lost ? NULL : (const u8 *)ctx->out;
}
int cz_gl_width(cz_gl_ctx_t *ctx) { return ctx ? ctx->w : 0; }
int cz_gl_height(cz_gl_ctx_t *ctx) { return ctx ? ctx->h : 0; }
u32 cz_gl_triangles_last(cz_gl_ctx_t *ctx) { return ctx ? ctx->tris_last : 0; }

int cz_gl_end_frame(cz_gl_ctx_t *ctx, u16 *dst)
{
    cz_gl_bind(ctx);
    cz_gl_ctx_t *c = cz__gl_bound();
    if (!c || (ctx && ctx != c) || c->in_begin) return -CZ_EINVAL;
    int recorded = 0;
    if (c->classic) recorded = cz__gl_classic_end(c, dst);
    else if (!c->lost) submit_batch(true);
    else if (!c->failure) c->failure = -CZ_EIO;
    if (frame_owner == c) {
        frame_owner = NULL;
        cz_waitq_wake_all(&frame_events);
    }
    if (c->classic) return recorded;
    c->tris_last = c->submitted;
    if (c->failure)
        return c->failure;
    if (dst && c->rgba_default) {
        for (int i = 0; i < c->w*c->h; ++i)
            dst[i] = tex_pack565((const u8 *)c->out + 4*i);
    } else if (dst && dst != c->out)
        memcpy(dst, c->out, (size_t)c->w * c->h * 2);
    return (int)c->submitted;
}
