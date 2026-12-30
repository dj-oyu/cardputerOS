/* WebGL of the page's canvases: what webgl.js asks for, checked and handed to
 * the WebGL C API (cz/gl.h, docs/modules/webgl.md).  Nothing is drawn here:
 * what that API lacks is ordered in docs/TINYGL_API_CANDIDATES.md.
 * Everything runs on the scripts' thread, which owns the contexts. */
#ifdef CZ_WEB
#include <cz/gl.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <cz/hal.h>
#include <cz/v3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

#ifdef CZ_OXIDE_SHELL
#include "../../gui/webgl/gl_uniform_batch.h"
#define CONTEXTS   16
/* Of the buffers and textures of a context: the first, and the most after growing.  The C API has 56 MiB for
 * all that contexts want beyond their first 8, so a context asks for more only when it needs it. */
#define FIRST      (8u << 20)
#define PAYLOAD    (64u << 20)
#define OBJECTS    352
#define CHUNK      3072          /* vertices of one draw: the scripts can be stopped in between */
#define SPRITES    512           /* points of one draw */
#define MOST       65535         /* of strips, fans and lines, which stay in one piece */
#define ALL        (1 << 20)     /* vertices of all instances of a draw, which cannot be stopped */
#define TARGET     512           /* the largest picture, each way */
#define SIDE       1024          /* of a texture */
#define SOURCE_MAX (64u << 10)
/* The V3D stores rows of whole 16 bytes, so the C API draws targets of other
 * widths on the CPU.  The target of a canvas is therefore up to 7 pixels wider
 * than its picture, and all of it is drawn on: a smaller viewport is slow. */
#define WIDE       8             /* pixels */

/* The commands of webgl.js, in its order. */
enum { C_ACTIVE, C_ATTACH, C_BUFFER, C_FRAMEBUFFER, C_RENDERBUFFER, C_TEXTURE, C_BLEND_COLOR, C_BLEND_EQUATION, C_BLEND_FUNC,
       C_CLEAR, C_CLEAR_COLOR, C_CLEAR_DEPTH, C_CLEAR_STENCIL, C_COLOR_MASK, C_COMPILE, C_CULL, C_DELETE, C_DEPTH_FUNC,
       C_DEPTH_MASK, C_DEPTH_RANGE, C_DETACH, C_CAP, C_ARRAY, C_DRAW, C_ELEMENTS, C_FB_RENDERBUFFER, C_FB_TEXTURE,
       C_FRONT, C_MIPMAP, C_LINE, C_LINK, C_STORE, C_OFFSET, C_STORAGE, C_SCISSOR, C_STENCIL_FUNC, C_STENCIL_MASK,
       C_STENCIL_OP, C_PARAMETER, C_UNIFORM, C_USE, C_VALIDATE, C_ATTRIB, C_POINTER, C_VIEWPORT, C_ARRAYS, C_DIVISOR,
       C_DRAW_ALL, C_ELEMENTS_ALL, C_COPY, C_COPY_PART, C_COVERAGE, C_HINT, C_COUNT };
static const u8 values[C_COUNT] = {
    [C_ACTIVE] = 1, [C_ATTACH] = 2, [C_BUFFER] = 2, [C_FRAMEBUFFER] = 2, [C_RENDERBUFFER] = 2, [C_TEXTURE] = 2, [C_BLEND_COLOR] = 4,
    [C_BLEND_EQUATION] = 2, [C_BLEND_FUNC] = 4, [C_CLEAR] = 1, [C_CLEAR_COLOR] = 4, [C_CLEAR_DEPTH] = 1, [C_CLEAR_STENCIL] = 1,
    [C_COLOR_MASK] = 4, [C_COMPILE] = 1, [C_CULL] = 1, [C_DELETE] = 2, [C_DEPTH_FUNC] = 1, [C_DEPTH_MASK] = 1, [C_DEPTH_RANGE] = 2,
    [C_DETACH] = 2, [C_CAP] = 2, [C_ARRAY] = 2, [C_DRAW] = 3, [C_ELEMENTS] = 4, [C_FB_RENDERBUFFER] = 4, [C_FB_TEXTURE] = 5,
    [C_FRONT] = 1, [C_MIPMAP] = 1, [C_LINE] = 1, [C_LINK] = 1, [C_STORE] = 2, [C_OFFSET] = 2, [C_STORAGE] = 4, [C_SCISSOR] = 4,
    [C_STENCIL_FUNC] = 4, [C_STENCIL_MASK] = 2, [C_STENCIL_OP] = 4, [C_PARAMETER] = 3, [C_UNIFORM] = 3 /* and the numbers */,
    [C_USE] = 1, [C_VALIDATE] = 1, [C_ATTRIB] = 5, [C_POINTER] = 6, [C_VIEWPORT] = 4,
    [C_ARRAYS] = 1, [C_DIVISOR] = 2, [C_DRAW_ALL] = 4, [C_ELEMENTS_ALL] = 5, [C_COPY] = 7, [C_COPY_PART] = 8, [C_COVERAGE] = 2, [C_HINT] = 2,
};
enum { ASK_ERROR, ASK_CREATE, ASK_SHADER, ASK_SOURCE, ASK_SHADER_IV, ASK_PROGRAM_IV, ASK_SHADER_LOG, ASK_PROGRAM_LOG, ASK_UNIFORM,
       ASK_ATTRIB, ASK_BIND_ATTRIB, ASK_ACTIVE_UNIFORM, ASK_ACTIVE_ATTRIB, ASK_STATUS, ASK_INTEGERS, ASK_FLOATS, ASK_ENABLED, ASK_LOST,
       ASK_IS, ASK_BUFFER, ASK_ATTACHMENT, ASK_RENDERBUFFER, ASK_PARAMETER, ASK_VERTEX, ASK_VERTEX_NOW, ASK_OFFSET, ASK_ATTACHED, ASK_VALUE, ASK_ES };
enum { K_BUFFER, K_TEXTURE, K_FRAMEBUFFER, K_RENDERBUFFER, K_PROGRAM, K_SHADER, K_ARRAYS, K_SAMPLER, K_FEEDBACK };
enum { DATA_BUFFER, DATA_BUFFER_PART, DATA_TEXTURE, DATA_TEXTURE_PART, DATA_VOLUME, DATA_VOLUME_PART };

typedef union { u32 u; i32 i; float f; } value_t;
typedef struct {
    cz_gl_ctx_t *gl;
    int  w, h;                   /* of the target */
    int  page_w;                 /* of the picture for the page, up to 7 pixels narrower */
    int  cw, ch;                 /* of the canvas, which coordinates are meant for */
    u32  budget;                 /* bytes */
    bool es;                     /* WebGL 2 command set */
    bool keep;                   /* preserveDrawingBuffer */
    bool antialias;              /* requested on a disposable hardware drawing buffer */
    bool alpha;                  /* the target has it: RGBA8, else RGB565 */
    bool straight;               /* premultipliedAlpha: false */
    bool full;                   /* out of memory, and the log says so */
    bool shown;                  /* on the page since the last frame */
    bool framed;                 /* between begin_frame and end_frame */
    bool drawn;                  /* the canvas has changed since the last WEB_GL_SHOW */
    int  error;                  /* one that the C API does not see */
    u32  framebuffer, program;   /* that is drawn into */
    u32  reading;                /* the framebuffer that is read: another one only in WebGL 2 */
    int  viewport[4], box[4];    /* as the page has set them */
    float color[4], depth;
    int  stencil;
    bool mask[4], depth_mask, scissor;
    u32  stencil_mask;
    int  align;
    bool flip, premultiply;
    u32 *rgba;                   /* page_w x h, for the page */
    u32  array;                  /* what is bound to GL_ARRAY_BUFFER */
    i32  node;                   /* the canvas, once it has been shown */
    bool put;                    /* rgba has a picture */
    u32  frames, draws, triangles;
    u64  draw_us, show_us;
} context_t;

static struct {
    context_t c[CONTEXTS];
    context_t *presented;        /* last confirmed opaque PUT; invalidated by any canvas write */
    i32 presented_node;
    context_t *frame;            /* the one between begin and end: they share the V3D's vertices */
    char *text;                  /* of the last answer */
    bool putting;
    struct { bool on; u32 n, mhz; u64 busy0, us, sum[32]; } gpu;      /* web.profile: what the V3D does in a frame */
} G;

static void fail(context_t *c, int error)
{
    if (error == GL_OUT_OF_MEMORY && !c->full) {     /* few pages ask, and all go on without the picture */
        c->full = true;
        CZ_LOGW("web", "webgl: no memory (textures and buffers of a canvas: %u MB)", c->budget >> 20);
    }
    if (!c->error)
        c->error = error;
}

/* ---- frames ---- */
static void gpu_look(void)
{
    if (!G.gpu.on)
        return;
    u32 ev[CZ_V3D_PERF_MAX], n[CZ_V3D_PERF_MAX], hz;
    cz_v3d_stats_t st;
    if (!cz_v3d_last_stats(&st))
        return;
    for (int i = cz_v3d_perf_read(ev, n); i-- > 0;)
        if (ev[i] < CZ_ARRAY_SIZE(G.gpu.sum))
            G.gpu.sum[ev[i]] += n[i];
    G.gpu.us += st.render_us;
    if (G.gpu.n++ % 16 == 0 && !cz_mbox_get_clock_rate_measured(CZ_CLK_V3D, &hz))
        G.gpu.mhz = CZ_MAX(G.gpu.mhz, hz / 1000000);
}

static void gpu_say(void)
{
    if (!G.gpu.on)
        return;
    cz_v3d_perf_enable(false);
    const cz_v3d_info_t *info = cz_v3d_get_info();
    const u64 *s = G.gpu.sum, f = G.gpu.n, all = G.gpu.us * G.gpu.mhz * (info ? info->qpus_total : 0);
    if (!f || !all)
        return;
    CZ_LOGI("web", "V3D: %u frames at %u MHz, busy %u us a frame, the last pass of each %u us; of the cycles of its QPUs, in 1/1000: "
            "instructions %u, waiting for textures %u, for the scoreboard %u, for varyings %u, idle %u; %u quads, %u k instruction cache misses a frame",
            (unsigned)f, (unsigned)G.gpu.mhz, (unsigned)((cz_v3d_busy_us() - G.gpu.busy0) / f), (unsigned)(G.gpu.us / f),
            (unsigned)(s[16] * 1000 / all), (unsigned)(s[17] * 1000 / all), (unsigned)(s[18] * 1000 / all), (unsigned)(s[19] * 1000 / all),
            (unsigned)(s[13] * 1000 / all), (unsigned)(s[3] / f), (unsigned)(s[21] / f / 1000));
}

static void end_frame(context_t *c, bool presenting)
{
    if (!c->framed)
        return;
    c->framed = false;
    if (G.frame == c)
        G.frame = NULL;
    u64 t = cz_time_us();
    /* Only presentation of a non-preserved drawing buffer ends its depth
     * lifetime. Switching canvases mid-turn must keep the previous depth. */
    if (presenting && c->antialias && !c->framebuffer)
        glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &(GLenum){GL_DEPTH});
    int rc = cz_gl_end_frame(c->gl, NULL);
    c->draw_us += cz_time_us() - t;
    gpu_look();
    if (rc < 0) {
        CZ_LOGW("web", "webgl: a frame failed (%d)", rc);
        fail(c, cz_gl_context_lost(c->gl) ? 0x9242 : GL_INVALID_OPERATION);
    } else
        c->triangles += (u32)rc;
}

/* The page's coordinates on the target, which may be smaller than the canvas. */
static int across(const context_t *c, i64 x) { return (int)(x * c->w / c->cw); }
static int up(const context_t *c, i64 y) { return (int)(y * c->h / c->ch); }
static void place(context_t *c, const int v[4], void (*set)(int, int, int, int))
{
    if (c->framebuffer)
        set(v[0], v[1], v[2], v[3]);
    else {
        int x = across(c, v[0]), y = up(c, v[1]);
        set(x, y, across(c, (i64)v[0] + v[2]) - x, up(c, (i64)v[1] + v[3]) - y);
    }
}

static void clear_all(context_t *c)
{
    if (c->framebuffer) glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    if (c->scissor) glDisable(GL_SCISSOR_TEST);
    glColorMask(true, true, true, true);
    glDepthMask(true);
    glStencilMaskSeparate(GL_FRONT, 255);
    glClearColor(0, 0, 0, 0);
    glClearDepthf(1);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glColorMask(c->mask[0], c->mask[1], c->mask[2], c->mask[3]);
    glDepthMask(c->depth_mask);
    glStencilMaskSeparate(GL_FRONT, c->stencil_mask);
    glClearColor(c->color[0], c->color[1], c->color[2], c->color[3]);
    glClearDepthf(c->depth);
    glClearStencil(c->stencil);
    if (c->scissor) glEnable(GL_SCISSOR_TEST);
    if (c->framebuffer) glBindFramebuffer(GL_DRAW_FRAMEBUFFER, c->framebuffer);
}

/* Before anything that draws.  bits: it is a clear of these. */
static bool begin_frame(context_t *c, u32 bits)
{
    if (!c->framed) {
        if (G.frame)
            end_frame(G.frame, false);
        int rc = cz_gl_begin_frame_wait(c->gl, 2000);
        if (rc < 0) {
            fail(c, cz_gl_context_lost(c->gl) ? 0x9242 : GL_OUT_OF_MEMORY);
            return false;
        }
        c->framed = true;
        G.frame = c;
        c->frames++;
    }
    if (c->shown && !c->keep && !c->framebuffer) {
        /* What the page saw is gone, unless this clears it anyway. */
        bool whole = (bits & GL_COLOR_BUFFER_BIT) && (bits & GL_DEPTH_BUFFER_BIT) && !c->scissor && c->depth_mask &&
                     c->mask[0] && c->mask[1] && c->mask[2] && c->mask[3];
        if (!whole)
            clear_all(c);
        c->shown = false;
    }
    if (!c->framebuffer)
        c->drawn = true;
    return true;
}

/* Did the last call work?  Errors before it are kept: ask first. */
static bool fine(context_t *c)
{
    int e = glGetError();
    if (e == GL_OUT_OF_MEMORY && c->budget < PAYLOAD) {  /* a draw: the next one has more, so it is not for the log */
        cz_gl_set_limits(c->gl, c->budget *= 2, OBJECTS);
        if (!c->error)
            c->error = e;
    } else if (e)
        fail(c, e);
    return !e;
}

/* The last call had no memory: true if there may be more now, so that it is worth another try. */
static bool more_memory(context_t *c)
{
    int e = glGetError();
    if (e == GL_OUT_OF_MEMORY && c->budget < PAYLOAD) {
        c->budget *= 2;
        cz_gl_set_limits(c->gl, c->budget, OBJECTS);
        return true;
    }
    if (e)
        fail(c, e);
    return false;
}

/* All attributes in use come from one buffer in one step: the V3D reads it in place, however long it is. */
static bool in_place(void)
{
    int buffer = 0, stride = 0;
    for (u32 i = 0; i < 8; i++) {
        int on = 0, b = 0, step = 0;
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &on);
        if (!on)
            continue;
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &b);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &step);
        if (!b || !step || (buffer && (b != buffer || step != stride)))
            return false;
        buffer = b, stride = step;
    }
    return buffer;
}

static void draw(context_t *c, int mode, int first, int count, int type, u32 offset, int instances)
{
    if (mode < GL_POINTS || mode > GL_TRIANGLE_FAN)
        return fail(c, GL_INVALID_ENUM);
    if (first < 0 || count < 0 || instances < 0 || offset > 0x7fffffff)
        return fail(c, GL_INVALID_VALUE);
    bool parts = (mode == GL_TRIANGLES || mode == GL_POINTS) && instances == 1;
    if (!c->program || (!parts && (count > MOST || (i64)count * instances > ALL)))
        return fail(c, GL_INVALID_OPERATION);
    int bytes = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
    if (type && !bytes)
        return fail(c, GL_INVALID_ENUM);
    if (offset & (u32)(bytes ? bytes - 1 : 0))
        return fail(c, GL_INVALID_OPERATION);
    if (!count || !instances || !begin_frame(c, 0))
        return;
    c->draws++;
    if (mode == GL_TRIANGLES)
        count -= count % 3;
    int part = count;
    if (parts) {
        part = mode == GL_POINTS ? SPRITES : CHUNK;
        /* With a depth test only the first draw of a frame is the V3D's alone. */
        if (mode == GL_TRIANGLES && count > CHUNK && !type && glIsEnabled(GL_DEPTH_TEST) && in_place())
            part = MOST;
    }
    if (part < count)
        fine(c);                 /* an older error is not one of this draw */
    for (int at = 0; at < count; at += part) {
        int n = CZ_MIN(part, count - at);
        if (at && web_js_poll())
            return;
        if (type)
            glDrawElementsInstanced(mode, n, type, (const void *)((uintptr_t)offset + (uintptr_t)at * (uintptr_t)bytes), instances);
        else if (first > 0x7fffffff - count)
            return fail(c, GL_INVALID_OPERATION);
        else
            glDrawArraysInstanced(mode, first + at, n, instances);
        if (n == count || !fine(c))
            break;
    }
}

/* kind: 1 to 4 floats, 5 to 8 for 1 to 4 integers, 9, 10 and 16 for matrices of 3, 2 and 4 rows. */
static size_t numbers_of(u32 kind) { return kind >= 11 && kind <= 14 ? kind - 10 : kind == 10 ? 4 : kind > 4 && kind < 9 ? kind - 4 : kind; }

static void uniform(context_t *c, int at, int kind, int count, const value_t *v)
{
    (void)c;
    const float *f = &v->f;
    const int *i = &v->i;
    switch (kind) {
    case 1: glUniform1fv(at, count, f); return;
    case 2: glUniform2fv(at, count, f); return;
    case 3: glUniform3fv(at, count, f); return;
    case 4: glUniform4fv(at, count, f); return;
    case 5: if (count == 1) glUniform1i(at, *i); else glUniform1iv(at, count, i); return;
    case 6: glUniform2iv(at, count, i); return;
    case 7: glUniform3iv(at, count, i); return;
    case 8: glUniform4iv(at, count, i); return;
    case 9: glUniformMatrix3fv(at, count, GL_FALSE, f); return;
    case 10: glUniformMatrix2fv(at, count, GL_FALSE, f); return;
    case 11: glUniform1uiv(at, count, &v->u); return;
    case 12: glUniform2uiv(at, count, &v->u); return;
    case 13: glUniform3uiv(at, count, &v->u); return;
    case 14: glUniform4uiv(at, count, &v->u); return;
    case 16: glUniformMatrix4fv(at, count, GL_FALSE, f); return;
    }
}

static void delete(context_t *c, int kind, u32 name)
{
    switch (kind) {
    case K_BUFFER:
        glDeleteBuffers(1, &name);
        if (c->array == name)
            c->array = 0;
        return;
    case K_TEXTURE: glDeleteTextures(1, &name); return;
    case K_FRAMEBUFFER:
        glDeleteFramebuffers(1, &name);
        if (c->framebuffer == name) {
            c->framebuffer = 0;
            place(c, c->viewport, glViewport);
            place(c, c->box, glScissor);
        }
        if (c->reading == name)
            c->reading = 0;
        return;
    case K_RENDERBUFFER: glDeleteRenderbuffers(1, &name); return;
    case K_PROGRAM: glDeleteProgram(name); return;
    case K_SHADER: glDeleteShader(name); return;
    case K_SAMPLER: glDeleteSamplers(1, &name); return;
    case K_FEEDBACK: glDeleteTransformFeedbacks(1, &name); return;
    case K_ARRAYS: glDeleteVertexArrays(1, &name); return;
    }
}

/* What is read has the pixels that the page counts. */
static bool exact(const context_t *c) { return c->reading || (c->w == c->cw && c->h == c->ch); }

/* RGBA of a part, the lowest row first; `to` is empty, and stays so outside. */
static bool pixels(context_t *c, int x, int y, int w, int h, u32 *to)
{
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    if (exact(c)) {
        glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, to);
        return true;
    }
    u32 *all = cz_calloc((size_t)c->w * (size_t)c->h, 4);
    if (!all)
        return false;
    glReadPixels(0, 0, c->w, c->h, GL_RGBA, GL_UNSIGNED_BYTE, all);
    for (int j = 0; j < h; j++) {
        i64 row = (i64)y + j;
        if (row < 0 || row >= c->ch)
            continue;
        const u32 *from = all + up(c, row) * c->w;
        for (int i = 0; i < w; i++)
            if ((i64)x + i >= 0 && (i64)x + i < c->cw)
                to[j * w + i] = from[across(c, (i64)x + i)];
    }
    cz_free(all);
    return true;
}

/* copyTex(Sub)Image2D.  format: 0 for a part of a texture that is there. */
static void copy(context_t *c, int target, int level, int format, int tx, int ty, int x, int y, int w, int h)
{
    if (w < 0 || h < 0 || w > SIDE || h > SIDE)
        return fail(c, GL_INVALID_VALUE);
    bool grey = format == 0x1909 || format == 0x190A;    /* luminance, without and with alpha */
    if (format && format != GL_RGBA && format != GL_RGB && format != GL_ALPHA && !grey)
        return fail(c, GL_INVALID_ENUM);
    if (!begin_frame(c, 0))
        return;
    if (exact(c) && !grey) {
        if (format) glCopyTexImage2D(target, level, format, x, y, w, h, 0);
        else glCopyTexSubImage2D(target, level, tx, ty, x, y, w, h);
        return;
    }
    u8 *px = cz_calloc((size_t)CZ_MAX(1, w) * (size_t)CZ_MAX(1, h), 4);
    if (!px || !pixels(c, x, y, w, h, (u32 *)px)) {
        cz_free(px);
        return fail(c, GL_OUT_OF_MEMORY);
    }
    size_t n = (size_t)w * (size_t)h;
    if (grey)
        for (size_t i = 0; i < n; i++) {
            px[4 * i + 1] = px[4 * i + 2] = px[4 * i];
            if (format == 0x1909) px[4 * i + 3] = 255;
        }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    fine(c);
    /* The texture does not say what it is made of: the first of three that it takes. */
    static const int kinds[] = { GL_RGBA, GL_RGB, GL_ALPHA };
    for (int k = 0; k < 3; k++) {
        int as = format && !grey ? format : kinds[k], each = as == GL_RGBA ? 4 : as == GL_RGB ? 3 : 1;
        u8 *own = each == 4 ? px : cz_malloc(CZ_MAX(1, n) * (size_t)each);
        if (!own) {
            fail(c, GL_OUT_OF_MEMORY);
            break;
        }
        if (each < 4)
            for (size_t i = 0; i < n; i++)
                for (int q = 0; q < each; q++)
                    own[(size_t)each * i + (size_t)q] = px[4 * i + (size_t)(each == 1 ? 3 : q)];
        if (format) glTexImage2D(target, level, as, w, h, 0, as, GL_UNSIGNED_BYTE, own);
        else glTexSubImage2D(target, level, tx, ty, w, h, as, GL_UNSIGNED_BYTE, own);
        if (own != px) cz_free(own);
        int e = glGetError();
        if (!e || format || k == 2 || e == GL_INVALID_VALUE || e == GL_OUT_OF_MEMORY) {
            if (e) fail(c, e);
            break;
        }
    }
    cz_free(px);
}

static bool buffer_target(context_t *c, int target)
{
    return target == GL_ARRAY_BUFFER || target == GL_ELEMENT_ARRAY_BUFFER ||
           (c->es && (target == GL_UNIFORM_BUFFER || target == GL_TRANSFORM_FEEDBACK_BUFFER));
}

static void one(context_t *c, int op, const value_t *v)
{
    switch (op) {
    case C_ACTIVE:
        glActiveTexture(v[0].i);
        return;
    case C_ATTACH: glAttachShader(v[0].u, v[1].u); return;
    case C_BUFFER:
        if (!buffer_target(c, v[0].i))
            return fail(c, GL_INVALID_ENUM);
        /* The C API draws what it has gathered at each call, also if the buffer is bound already: three.js does that
         * twice for each object, and all tiles are loaded and stored for it. */
        if (v[0].i == GL_ARRAY_BUFFER) {
            if (c->array == v[1].u)
                return;
            c->array = v[1].u;
        }
        glBindBuffer(v[0].i, v[1].u);
        return;
    case C_FRAMEBUFFER:
        if (v[0].i != GL_FRAMEBUFFER && !(c->es && (v[0].i == GL_DRAW_FRAMEBUFFER || v[0].i == GL_READ_FRAMEBUFFER)))
            return fail(c, GL_INVALID_ENUM);
        glBindFramebuffer(v[0].i, v[1].u);
        if (v[0].i != GL_DRAW_FRAMEBUFFER)
            c->reading = v[1].u;
        if (v[0].i != GL_READ_FRAMEBUFFER) {
            c->framebuffer = v[1].u;
            place(c, c->viewport, glViewport);
            place(c, c->box, glScissor);
        }
        return;
    case C_RENDERBUFFER:
        glBindRenderbuffer(v[0].i, v[1].u);
        return;
    case C_TEXTURE:
        glBindTexture(v[0].i, v[1].u);
        return;
    case C_BLEND_COLOR: glBlendColor(v[0].f, v[1].f, v[2].f, v[3].f); return;
    case C_BLEND_EQUATION: glBlendEquationSeparate(v[0].i, v[1].i); return;
    case C_BLEND_FUNC: glBlendFuncSeparate(v[0].i, v[1].i, v[2].i, v[3].i); return;
    case C_CLEAR: if (begin_frame(c, v[0].u)) glClear(v[0].u); return;
    case C_CLEAR_COLOR:
        for (int i = 0; i < 4; i++)
            c->color[i] = v[i].f;
        glClearColor(v[0].f, v[1].f, v[2].f, v[3].f);
        return;
    case C_CLEAR_DEPTH: glClearDepthf(c->depth = v[0].f); return;
    case C_CLEAR_STENCIL: glClearStencil(c->stencil = v[0].i); return;
    case C_COLOR_MASK:
        for (int i = 0; i < 4; i++)
            c->mask[i] = v[i].i != 0;
        glColorMask(c->mask[0], c->mask[1], c->mask[2], c->mask[3]);
        return;
    case C_COMPILE: glCompileShader(v[0].u); return;
    case C_CULL: glCullFace(v[0].i); return;
    case C_DELETE: delete(c, v[0].i, v[1].u); return;
    case C_DEPTH_FUNC: glDepthFunc(v[0].i); return;
    case C_DEPTH_MASK: glDepthMask(c->depth_mask = v[0].i != 0); return;
    case C_DEPTH_RANGE: glDepthRangef(v[0].f, v[1].f); return;
    case C_DETACH: glDetachShader(v[0].u, v[1].u); return;
    case C_CAP:
        switch (v[0].i) {
        case GL_RASTERIZER_DISCARD:
            if (!c->es) return fail(c, GL_INVALID_ENUM);
            break;
        case GL_SCISSOR_TEST: c->scissor = v[1].i != 0; break;
        case GL_BLEND: case GL_CULL_FACE: case GL_DEPTH_TEST: case GL_POLYGON_OFFSET_FILL: case GL_STENCIL_TEST:
        case GL_SAMPLE_COVERAGE: case GL_SAMPLE_ALPHA_TO_COVERAGE: break;
        case 0x0BD0: return;     /* dither: nothing to see */
        default: return fail(c, GL_INVALID_ENUM);
        }
        (v[1].i ? glEnable : glDisable)(v[0].i);
        return;
    case C_ARRAY: (v[1].i ? glEnableVertexAttribArray : glDisableVertexAttribArray)(v[0].u); return;
    case C_DRAW: draw(c, v[0].i, v[1].i, v[2].i, 0, 0, 1); return;
    case C_DRAW_ALL: draw(c, v[0].i, v[1].i, v[2].i, 0, 0, v[3].i); return;
    case C_ELEMENTS: draw(c, v[0].i, 0, v[1].i, v[2].i ? v[2].i : -1, v[3].u, 1); return;
    case C_ELEMENTS_ALL: draw(c, v[0].i, 0, v[1].i, v[2].i ? v[2].i : -1, v[3].u, v[4].i); return;
    case C_FB_RENDERBUFFER:
        if (!(v[0].i == GL_READ_FRAMEBUFFER ? c->reading : c->framebuffer))
            return fail(c, GL_INVALID_OPERATION);
        glFramebufferRenderbuffer(v[0].i, v[1].i, v[2].i, v[3].u);
        return;
    case C_FB_TEXTURE:
        if (!(v[0].i == GL_READ_FRAMEBUFFER ? c->reading : c->framebuffer))
            return fail(c, GL_INVALID_OPERATION);
        glFramebufferTexture2D(v[0].i, v[1].i, v[2].i, v[3].u, v[4].i);
        return;
    case C_FRONT: glFrontFace(v[0].i); return;
    case C_MIPMAP:
        fine(c);
        do glGenerateMipmap(v[0].i); while (more_memory(c));
        return;
    case C_LINE: glLineWidth(v[0].f); return;
    case C_LINK: glLinkProgram(v[0].u); return;
    case C_STORE:                /* for upload() */
        if (v[0].i == GL_UNPACK_ALIGNMENT && (v[1].i == 1 || v[1].i == 2 || v[1].i == 4 || v[1].i == 8)) c->align = v[1].i;
        else if (v[0].i == 0x9240) c->flip = v[1].i != 0;
        else if (v[0].i == 0x9241) c->premultiply = v[1].i != 0;
        else fail(c, v[0].i == GL_UNPACK_ALIGNMENT ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return;
    case C_OFFSET: glPolygonOffset(v[0].f, v[1].f); return;
    case C_STORAGE: {
        int f = v[1].i == 0x8056 || v[1].i == 0x8057 ? GL_RGBA8 : v[1].i;    /* 4444 and 5551: more is allowed */
        if (c->es && f == 0x81A6)  /* DEPTH_COMPONENT24 */
            f = GL_DEPTH24_STENCIL8;
        glRenderbufferStorage(v[0].i, f, v[2].i, v[3].i);
        return;
    }
    case C_SCISSOR: case C_VIEWPORT:
        if (v[2].i < 0 || v[3].i < 0)
            return fail(c, GL_INVALID_VALUE);
        for (int i = 0; i < 4; i++)
            (op == C_SCISSOR ? c->box : c->viewport)[i] = v[i].i;
        if (op == C_SCISSOR) place(c, c->box, glScissor); else place(c, c->viewport, glViewport);
        return;
    case C_STENCIL_FUNC: glStencilFuncSeparate(v[0].i, v[1].i, v[2].i, v[3].u); return;
    case C_STENCIL_MASK:
        if (v[0].i != GL_BACK)
            c->stencil_mask = v[1].u;
        glStencilMaskSeparate(v[0].i, v[1].u);
        return;
    case C_STENCIL_OP: glStencilOpSeparate(v[0].i, v[1].i, v[2].i, v[3].i); return;
    case C_PARAMETER: glTexParameteri(v[0].i, v[1].i, v[2].i); return;
    case C_USE: {
        glUseProgram(v[0].u);
        int now = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &now);
        c->program = (u32)now;
        return;
    }
    case C_VALIDATE: glValidateProgram(v[0].u); return;
    case C_ATTRIB: glVertexAttrib4f(v[0].u, v[1].f, v[2].f, v[3].f, v[4].f); return;
    case C_POINTER:
        if (v[4].i < 0 || v[4].i > 255 || v[5].i < 0)
            return fail(c, GL_INVALID_VALUE);
        glVertexAttribPointer(v[0].u, v[1].i, v[2].i, v[3].i != 0, v[4].i, (const void *)(uintptr_t)v[5].u);
        return;
    case C_ARRAYS: glBindVertexArray(v[0].u); return;
    case C_DIVISOR: glVertexAttribDivisor(v[0].u, v[1].u); return;
    case C_COPY: copy(c, v[0].i, v[1].i, v[2].i ? v[2].i : -1, 0, 0, v[3].i, v[4].i, v[5].i, v[6].i); return;
    case C_COPY_PART: copy(c, v[0].i, v[1].i, 0, v[2].i, v[3].i, v[4].i, v[5].i, v[6].i, v[7].i); return;
    case C_COVERAGE: glSampleCoverage(v[0].f, v[1].i != 0); return;
    case C_HINT: glHint(v[0].i, v[1].i); return;
    }
}

/* With web.profile=1: how many of each command came, what they cost, and what of it was for nothing. */
static u32 commands[C_COUNT];
typedef struct { u32 buffer, form, offset; } place_t;        /* form: a hash of all else of an attribute */
static struct {
    u64 us[C_COUNT], gpu[C_COUNT];
    u32 passes[C_COUNT];         /* so many of them had the V3D run, once or more */
    u32 bound[2], again[2], pointers, pointers_again, uniforms_again;
    u32 draws, small, moved, moved_only;     /* moved: other attributes than the draw before; only: other buffers or offsets of the same form */
    u32 on;
    place_t at[8], last[8];
    u32 last_on, uploads, bytes;
    struct { u32 key, value; } *seen;        /* uniforms */
} M;
#define SEEN 4096

static u32 hash(u32 h, const void *p, size_t n)
{
    for (const u8 *b = p; n--; b++)
        h = (h ^ *b) * 16777619u;
    return h;
}

/* Before a command is done. */
static void measure(const context_t *c, int op, const value_t *v, size_t n)
{
    if (op == C_BUFFER) {
        const int k = v[0].i == GL_ELEMENT_ARRAY_BUFFER;
        M.again[k] += M.bound[k] == v[1].u;
        M.bound[k] = v[1].u;
    } else if (op == C_ARRAY && v[0].u < 8) {
        M.on = v[1].i ? M.on | 1u << v[0].u : M.on & ~(1u << v[0].u);
    } else if (op == C_POINTER && v[0].u < 8) {
        const place_t p = { M.bound[0], hash(2166136261u, v + 1, 16), v[5].u };
        M.pointers++;
        M.pointers_again += !memcmp(&p, &M.at[v[0].u], sizeof p);
        M.at[v[0].u] = p;
    } else if (op == C_UNIFORM) {
        if (!M.seen && !(M.seen = cz_calloc(SEEN, sizeof *M.seen)))
            return;
        const u32 key = c->program << 12 | (v[0].u & 0xfff), value = hash(2166136261u, v + 1, (n - 1) * 4), i = (key * 2654435761u) >> 20;
        M.uniforms_again += M.seen[i].key == key && M.seen[i].value == value;
        M.seen[i].key = key, M.seen[i].value = value;
    } else if (op == C_DRAW || op == C_ELEMENTS) {
        bool moved = M.on != M.last_on, form = moved;
        for (int i = 0; i < 8; i++)
            if (M.on >> i & 1) {
                moved |= memcmp(&M.at[i], &M.last[i], sizeof M.at[i]) != 0;
                form |= M.at[i].form != M.last[i].form;
            }
        memcpy(M.last, M.at, sizeof M.last);
        M.last_on = M.on;
        M.draws++;
        M.small += (op == C_DRAW ? v[2].i : v[1].i) <= 6;
        M.moved += moved;
        M.moved_only += moved && !form;
    }
}

static void say_measured(void)
{
    const u32 f = G.gpu.n;
    if (!f || !M.draws)
        return;
    static const struct { const char *name; int op; } what[] = { {"draw", C_DRAW}, {"elements", C_ELEMENTS}, {"buffer", C_BUFFER}, {"pointer", C_POINTER},
        {"array", C_ARRAY}, {"uniform", C_UNIFORM}, {"clear", C_CLEAR}, {"program", C_USE}, {"texture", C_TEXTURE}, {"able", C_CAP} };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(what); i++) {
        const int op = what[i].op;
        if (M.us[op])
            CZ_LOGI("web", "webgl %s: %u, %u us, V3D %u us in %u of them (a frame, of the last)", what[i].name, (unsigned)(commands[op] / f),
                    (unsigned)(M.us[op] / f), (unsigned)(M.gpu[op] / f), (unsigned)(M.passes[op] / f));
    }
    CZ_LOGI("web", "webgl: %u frames; draws %u, up to 6 vertices %u, attributes elsewhere than in the one before %u, of the same form %u; the same as before: buffers %u, of indices %u, "
            "pointers %u of %u, uniforms %u of %u; %u uploads to buffers, %u KB", (unsigned)f, (unsigned)M.draws, (unsigned)M.small, (unsigned)M.moved, (unsigned)M.moved_only,
            (unsigned)M.again[0], (unsigned)M.again[1], (unsigned)M.pointers_again, (unsigned)M.pointers, (unsigned)M.uniforms_again, (unsigned)commands[C_UNIFORM],
            (unsigned)M.uploads, (unsigned)(M.bytes >> 10));
}

static void say_commands(void)
{
    say_measured();
    cz_free(M.seen);
    memset(&M, 0, sizeof M);
    char line[320];
    int at = 0;
    for (int i = 0; i < C_COUNT && at < (int)sizeof line - 20; i++)
        if (commands[i])
            at += snprintf(line + at, sizeof line - (size_t)at, " %d:%u", i, (unsigned)commands[i]);
    if (at)
        CZ_LOGI("web", "webgl: commands%s", line);
    memset(commands, 0, sizeof commands);
}

/* A command can begin at an unaligned byte in the scripts' queue. Keep
 * the local snapshot, but let the freestanding compiler inline the loads
 * for fixed-size arguments and the common matrix payloads. The caller
 * has already checked the complete span against the command list. */
static inline void command_words(value_t *v, const char *s, size_t words)
{
    switch (words) {
    case 1:  __builtin_memcpy(v, s,  4); return;
    case 2:  __builtin_memcpy(v, s,  8); return;
    case 3:  __builtin_memcpy(v, s, 12); return;
    case 4:  __builtin_memcpy(v, s, 16); return;
    case 5:  __builtin_memcpy(v, s, 20); return;
    case 6:  __builtin_memcpy(v, s, 24); return;
    case 7:  __builtin_memcpy(v, s, 28); return;
    case 8:  __builtin_memcpy(v, s, 32); return;
    case 9:  __builtin_memcpy(v, s, 36); return;
    case 16: __builtin_memcpy(v, s, 64); return;
    default: memcpy(v, s, 4 * words); return;
    }
}

/* Consume only a validated prefix of consecutive float setters. The
 * command buffer belongs to this synchronous script call. No descriptor
 * survives it. Leave other kinds and malformed commands for run(), which
 * reports errors in their original order. */
static size_t float_run(const char *s, size_t i, size_t n)
{
    cz_webgl_uniform_t items[16];
    unsigned used = 0;
    while (used < CZ_ARRAY_SIZE(items) && n - i >= 4) {
        value_t h[4];
        __builtin_memcpy(h, s + 4*i, sizeof(h));
        unsigned kind = h[2].u, count = h[3].u;
        if (h[0].u != C_UNIFORM || !((kind >= 1 && kind <= 4) ||
            kind == 9 || kind == 10 || kind == 16)) break;
        size_t each = numbers_of(kind);
        if (!count || count > 2048 / each || count * each > n - i - 4) break;
        items[used++] = (cz_webgl_uniform_t){
            .loc=h[1].i, .kind=kind, .count=count, .data=s + 4*(i+4)
        };
        i += 4 + count * each;
    }
    if (used) {
        commands[C_UNIFORM] += used;
        cz_webgl_uniform_batch(items, used);
    }
    return i;
}

/* 1: the canvas looks different now. */
static int run(context_t *c, const char *s, size_t n)
{
    value_t v[3 + 16 * 128];
    const bool look = web_prof_begin() != 0;
    u64 t = 0, busy = 0;
    n /= 4;
    for (size_t i = 0; i < n;) {
        u32 op;
        __builtin_memcpy(&op, s + 4 * i++, 4);
        if (op >= C_COUNT || values[op] > n - i)
            break;
        if (op == C_UNIFORM && !look) {      /* web.profile looks at each of them */
            size_t next = float_run(s, i-1, n);
            if (next != i-1) {
                i = next;
                continue;
            }
        }
        size_t k = values[op];
        commands[op]++;
        command_words(v, s + 4 * i, k);
        i += k;
        if (op == C_UNIFORM) {   /* where, what, how many; the numbers */
            size_t each = numbers_of(v[1].u);
            if ((!c->es && v[1].u > 10 && v[1].u < 16) || !each || each > 16 || v[1].u == 15 ||
                !v[2].u || v[2].u > 2048 / each || each * v[2].u > n - i) {
                fail(c, GL_INVALID_VALUE);
                break;
            }
            command_words(v + 3, s + 4 * i, each * v[2].u);
            i += each * v[2].u;
            k += each * v[2].u;
        }
        if (look) {
            measure(c, (int)op, v, k);
            t = cz_time_us(), busy = cz_v3d_busy_us();
        }
        if (op == C_UNIFORM)
            uniform(c, v[0].i, v[1].i, v[2].i, v + 3);
        else
            one(c, (int)op, v);
        if (look) {
            const u64 ran = cz_v3d_busy_us() - busy;
            M.us[op] += cz_time_us() - t;
            M.gpu[op] += ran;
            M.passes[op] += ran != 0;
        }
        if ((op == C_DRAW || op == C_ELEMENTS || op == C_DRAW_ALL || op == C_ELEMENTS_ALL || op == C_COPY || op == C_COPY_PART || op == C_COMPILE || op == C_LINK || op == C_MIPMAP) && web_js_poll())
            break;
    }
    return c->drawn;
}

/* ---- data ---- */
static int numbers(const char *t, size_t n, i32 *v, int most)
{
    char b[160];
    n = CZ_MIN(n, sizeof b - 1);
    if (n) memcpy(b, t, n);
    b[n] = 0;
    int k = 0;
    for (char *p = b, *end; k < most; p = end) {
        long x = strtol(p, &end, 10);
        if (end == p) break;
        if (x < -2147483648L || x > 2147483647L) {
            memset(v, 0, (size_t)most*sizeof(*v));
            return -1;
        }
        v[k++] = (i32)x;
    }
    for (int i = k; i < most; i++)
        v[i] = 0;
    return k;
}

static int pixel_bytes(int format, int type)
{
    int channels = format == GL_RED ? 1 : format == GL_RG ? 2 : format == GL_RGB ? 3 : format == GL_RGBA ? 4 : 0;
    if (type == GL_FLOAT) return channels * 4;
    if (type == GL_HALF_FLOAT || type == GL_HALF_FLOAT_OES) return channels * 2;
    if (type == GL_UNSIGNED_BYTE && channels) return channels;
    if (type == GL_UNSIGNED_BYTE)
        switch (format) {
        case 0x190A: return 2;   /* luminance with alpha */
        case GL_ALPHA: case 0x1909: return 1;
        }
    if ((type == GL_UNSIGNED_SHORT_5_6_5 && format == GL_RGB) || ((type == 0x8033 || type == 0x8034) && format == GL_RGBA))
        return 2;
    return 0;
}

/* One row as RGBA. */
static void to_rgba(u8 *d, const u8 *s, int w, int format, int type, bool premultiply)
{
    for (int x = 0; x < w; x++, d += 4) {
        u16 p;
        if (type == 0x8033) {
            memcpy(&p, s + 2 * x, 2);
            d[0] = (u8)((p >> 12) * 17), d[1] = (u8)((p >> 8 & 15) * 17), d[2] = (u8)((p >> 4 & 15) * 17), d[3] = (u8)((p & 15) * 17);
        } else if (type == 0x8034) {
            memcpy(&p, s + 2 * x, 2);
            d[0] = (u8)((p >> 11) * 255 / 31), d[1] = (u8)((p >> 6 & 31) * 255 / 31), d[2] = (u8)((p >> 1 & 31) * 255 / 31);
            d[3] = p & 1 ? 255 : 0;
        } else if (format == GL_RGBA)
            memcpy(d, s + 4 * x, 4);
        else if (format == 0x190A)
            d[0] = d[1] = d[2] = s[2 * x], d[3] = s[2 * x + 1];
        else
            d[0] = d[1] = d[2] = s[x], d[3] = 255;
        if (premultiply)
            for (int i = 0; i < 3; i++)
                d[i] = (u8)((d[i] * d[3] + 127) / 255);
    }
}

static void upload(context_t *c, bool part, const i32 *v, const u8 *s, size_t n, bool given)
{
    int target = v[0], level = v[1], x = v[2], y = v[3], w = v[4], h = v[5], format = v[6], type = v[7], srgb = part ? 0 : v[8];
    if (w < 0 || h < 0 || w > SIDE || h > SIDE)
        return fail(c, GL_INVALID_VALUE);
    if (!c->es && (format == GL_RED || format == GL_RG || type == GL_HALF_FLOAT))
        return fail(c, GL_INVALID_ENUM);
    int px = pixel_bytes(format, type);
    if (!px)
        return fail(c, GL_INVALID_ENUM);
    size_t row = (size_t)w * (size_t)px, stride = (row + (size_t)c->align - 1) & ~(size_t)(c->align - 1);
    if ((part && !given) || (given && w && h && n < stride * (size_t)(h - 1) + row))
        return fail(c, GL_INVALID_OPERATION);
    bool alpha = format == GL_RGBA || format == 0x190A;
    if (c->premultiply && (type == GL_FLOAT || type == GL_HALF_FLOAT || type == GL_HALF_FLOAT_OES))
        return fail(c, GL_INVALID_OPERATION);
    bool convert = format == 0x1909 || format == 0x190A || type == 0x8033 || type == 0x8034 || (c->premultiply && alpha);
    int as = convert ? GL_RGBA : format, as_type = convert ? GL_UNSIGNED_BYTE : type;
    u8 *own = NULL;
    if (given && w && h && (convert || c->flip)) {
        size_t to = convert ? (size_t)w * 4 : row;
        own = cz_malloc(to * (size_t)h);
        if (!own)
            return fail(c, GL_OUT_OF_MEMORY);
        for (int j = 0; j < h; j++) {
            const u8 *from = s + stride * (size_t)(c->flip ? h - 1 - j : j);
            if (convert)
                to_rgba(own + to * (size_t)j, from, w, format, type, c->premultiply && alpha);
            else
                memcpy(own + to * (size_t)j, from, row);
            if ((j & 63) == 63 && cz_should_yield())
                cz_yield();
        }
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, own ? 1 : c->align);
    const void *from = own ? own : given ? s : NULL;
    if (part)
        glTexSubImage2D(target, level, x, y, w, h, as, as_type, from);
    else
        glTexImage2D(target, level, srgb ? srgb : as, w, h, 0, as, as_type, from);
    cz_free(own);
}

static void data_once(context_t *c, int kind, bool given, const char *s, size_t n, const i32 *v)
{
    switch (kind) {
    case DATA_BUFFER:            /* target, usage, and the size if there are no bytes */
        if (!buffer_target(c, v[0])) fail(c, GL_INVALID_ENUM);
        else if (!given && v[2] < 0) fail(c, GL_INVALID_VALUE);
        else glBufferData(v[0], given ? (ptrdiff_t)n : v[2], given && n ? s : NULL, v[1]);
        return;
    case DATA_BUFFER_PART:       /* target, where */
        if (!buffer_target(c, v[0])) fail(c, GL_INVALID_ENUM);
        else if (n) glBufferSubData(v[0], v[1], (ptrdiff_t)n, s);
        return;
    case DATA_VOLUME: case DATA_VOLUME_PART: {
        int w = v[6], h = v[7], d = v[8], bpp = pixel_bytes(v[9], v[10]);
        if (!c->es || !bpp || (v[0] != GL_TEXTURE_3D && v[0] != GL_TEXTURE_2D_ARRAY))
            return fail(c, GL_INVALID_ENUM);
        if (w < 0 || w > SIDE || h < 0 || h > SIDE || d < 0 || d > 256)
            return fail(c, GL_INVALID_VALUE);
        size_t row = (size_t)w*bpp, rows = (size_t)h*d;
        size_t stride = (row + c->align - 1) & ~(size_t)(c->align - 1);
        if ((given && rows && row && n < (rows-1)*stride + row) ||
            (!given && kind == DATA_VOLUME_PART) || c->flip || c->premultiply)
            return fail(c, GL_INVALID_OPERATION);
        if (rows * w > PAYLOAD / CZ_MAX(4, bpp)) return fail(c, GL_OUT_OF_MEMORY);
        glPixelStorei(GL_UNPACK_ALIGNMENT, c->align);
        if (kind == DATA_VOLUME)
            glTexImage3D(v[0], v[1], v[2], w, h, d, 0, v[9], v[10], given ? s : NULL);
        else
            glTexSubImage3D(v[0], v[1], v[3], v[4], v[5], w, h, d, v[9], v[10], s);
        return;
    }
    case DATA_TEXTURE: upload(c, false, v, (const u8 *)s, n, given); return;
    case DATA_TEXTURE_PART: upload(c, true, v, (const u8 *)s, n, given); return;
    }
}

static void data(context_t *c, int kind, bool given, const char *s, size_t n, const i32 *v)
{
    if (kind == DATA_BUFFER || kind == DATA_BUFFER_PART) M.uploads++, M.bytes += (u32)n;
    fine(c);
    do data_once(c, kind, given, s, n, v); while (more_memory(c));
}

/* ---- answers ---- */
static bool room(size_t n)
{
    cz_free(G.text);
    G.text = cz_calloc(1, n);
    return G.text != NULL;
}

static void say(web_reply_t *out)
{
    out->kind = WEB_TEXT;
    out->text = G.text;
    out->len = strlen(G.text);
}

static u32 create(int kind)
{
    u32 name = 0;
    switch (kind) {
    case K_BUFFER: glGenBuffers(1, &name); break;
    case K_TEXTURE: glGenTextures(1, &name); break;
    case K_FRAMEBUFFER: glGenFramebuffers(1, &name); break;
    case K_RENDERBUFFER: glGenRenderbuffers(1, &name); break;
    case K_PROGRAM: name = glCreateProgram(); break;
    case K_SAMPLER: glGenSamplers(1, &name); break;
    case K_FEEDBACK: glGenTransformFeedbacks(1, &name); break;
    case K_ARRAYS: glGenVertexArrays(1, &name); break;
    }
    return name;
}

static bool known(int kind, u32 name)
{
    switch (kind) {
    case K_BUFFER: return glIsBuffer(name);
    case K_TEXTURE: return glIsTexture(name);
    case K_FRAMEBUFFER: return glIsFramebuffer(name);
    case K_RENDERBUFFER: return glIsRenderbuffer(name);
    case K_PROGRAM: return glIsProgram(name);
    case K_SHADER: return glIsShader(name);
    case K_SAMPLER: return glIsSampler(name);
    case K_FEEDBACK: return glIsTransformFeedback(name);
    case K_ARRAYS: return glIsVertexArray(name);
    }
    return false;
}

/* The value of a uniform: its type and its numbers, as text. */
static void value(u32 program, int at, web_reply_t *out)
{
    out->kind = WEB_NOTHING;
    char name[128];
    int k, count = 0;
    u32 type = 0;
    int all = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &all);
    for (int i = 0; i < all; i++) {
        glGetActiveUniform(program, (u32)i, sizeof name, &k, &count, &type, name);
        int first = glGetUniformLocation(program, name);
        if (first >= 0 && at >= first && at < first + count)
            break;
        type = 0;
    }
    if (!type)
        return;
    float f[16] = {0};
    i32 v[4] = {0};
    int n = 0;
    switch (type) {
    case GL_FLOAT: n = 1; break;
    case GL_FLOAT_VEC2: n = 2; break;
    case GL_FLOAT_VEC3: n = 3; break;
    case GL_FLOAT_VEC4: case GL_FLOAT_MAT2: n = 4; break;
    case GL_FLOAT_MAT3: n = 9; break;
    case GL_FLOAT_MAT4: n = 16; break;
    }
    if (!room(320))
        return;
    int l = snprintf(G.text, 320, "%u", (unsigned)type);
    if (n) {
        glGetUniformfv(program, at, f);
        for (int i = 0; i < n; i++)
            l += snprintf(G.text + l, 320 - (size_t)l, " %.9g", (double)f[i]);
    } else {
        if (type == GL_UNSIGNED_INT || (type >= GL_UNSIGNED_INT_VEC2 && type <= GL_UNSIGNED_INT_VEC4)) {
            u32 words[4] = {0};
            glGetUniformuiv(program, at, words);
            n = type == GL_UNSIGNED_INT ? 1 : (int)(type - GL_UNSIGNED_INT_VEC2 + 2);
            for (int i = 0; i < n; ++i)
                l += snprintf(G.text + l, 320 - (size_t)l, " %u", words[i]);
            return say(out);
        }
        glGetUniformiv(program, at, v);
        n = type == GL_INT_VEC2 || type == GL_BOOL_VEC2 ? 2 : type == GL_INT_VEC3 || type == GL_BOOL_VEC3 ? 3 : type == GL_INT_VEC4 || type == GL_BOOL_VEC4 ? 4 : 1;
        for (int i = 0; i < n; i++)
            l += snprintf(G.text + l, 320 - (size_t)l, " %d", v[i]);
    }
    say(out);
}

/* Extra commands share ASK's synchronous flush and context selection.
 * Numeric fields travel separately from names and binary uploads. */
enum { ES_STORAGE2, ES_STORAGE3, ES_DRAWS, ES_READ_BUFFER, ES_BIND_SAMPLER, ES_SAMPLER_I, ES_SAMPLER_F, ES_SAMPLER_GET, ES_BASE, ES_RANGE, ES_INDEXED, ES_BLOCK_AT, ES_BLOCK_BIND, ES_BLOCK_NAME, ES_BLOCK_PARAM, ES_UNIFORM_INDEX, ES_UNIFORM_PARAM, ES_TF_BIND, ES_TF_VARYINGS, ES_TF_START, ES_TF_PAUSE, ES_TF_RESUME, ES_TF_END, ES_TF_GET, ES_BLIT };
static void es_command(context_t *c, int op, const char *s, size_t sn, const i32 *v, int n, web_reply_t *out)
{
    static const u8 arity[] = {5,6,5,1,2,3,3,2,3,5,2,1,3,2,3,1,3,2,3,1,0,0,0,2,10};
    if (!c->es || (unsigned)op >= CZ_ARRAY_SIZE(arity) || n != arity[op])
        return fail(c, GL_INVALID_OPERATION);
    int k = 0;
    char name[128] = {0};
    if (op == ES_BLOCK_AT || op == ES_UNIFORM_INDEX) {
        out->number = -1;
        if (sn >= sizeof name || (sn && memchr(s, 0, sn))) return fail(c, GL_INVALID_VALUE);
        if (sn) memcpy(name, s, sn);
    }
    switch (op) {
    case ES_STORAGE2: case ES_STORAGE3: {
        int depth = op == ES_STORAGE2 ? 1 : v[5];
        if (v[3] < 1 || v[3] > SIDE || v[4] < 1 || v[4] > SIDE || depth < 1 || depth > 256)
            return fail(c, GL_INVALID_VALUE);
        if ((size_t)v[3]*v[4]*depth > PAYLOAD / 4) return fail(c, GL_OUT_OF_MEMORY);
        fine(c);
        do {
            if (op == ES_STORAGE2) glTexStorage2D(v[0],v[1],v[2],v[3],v[4]);
            else glTexStorage3D(v[0],v[1],v[2],v[3],v[4],depth);
        } while (more_memory(c));
        return;
    }
    case ES_DRAWS:
        if (v[0] < 0 || v[0] > 4) return fail(c, GL_INVALID_VALUE);
        glDrawBuffers(v[0], v+1);
        return;
    case ES_READ_BUFFER: glReadBuffer(v[0]); return;
    case ES_BIND_SAMPLER: glBindSampler(v[0], v[1]); return;
    case ES_SAMPLER_I: glSamplerParameteri(v[0], v[1], v[2]); return;
    case ES_SAMPLER_F: glSamplerParameterf(v[0], v[1], ((value_t){.i=v[2]}).f); return;
    case ES_SAMPLER_GET: {
        float f = 0;
        glGetSamplerParameterfv(v[0], v[1], &f);
        if (!room(32)) return fail(c, GL_OUT_OF_MEMORY);
        snprintf(G.text, 32, "%.9g", (double)f);
        return say(out);
    }
    case ES_BASE: case ES_RANGE:
        if (v[0] != GL_UNIFORM_BUFFER && v[0] != GL_TRANSFORM_FEEDBACK_BUFFER)
            return fail(c, GL_INVALID_ENUM);
        if (op == ES_BASE) glBindBufferBase(v[0], v[1], v[2]);
        else glBindBufferRange(v[0], v[1], v[2], v[3], v[4]);
        return;
    case ES_INDEXED:
        if (v[0] != GL_UNIFORM_BUFFER_BINDING && v[0] != GL_UNIFORM_BUFFER_START &&
            v[0] != GL_UNIFORM_BUFFER_SIZE && v[0] != GL_TRANSFORM_FEEDBACK_BUFFER_BINDING &&
            v[0] != GL_TRANSFORM_FEEDBACK_BUFFER_START && v[0] != GL_TRANSFORM_FEEDBACK_BUFFER_SIZE)
            return fail(c, GL_INVALID_ENUM);
        glGetIntegeri_v(v[0], v[1], &k);
        break;
    case ES_BLOCK_AT: k = (int)glGetUniformBlockIndex(v[0], name); break;
    case ES_BLOCK_BIND: glUniformBlockBinding(v[0], v[1], v[2]); return;
    case ES_BLOCK_NAME:
        glGetActiveUniformBlockName(v[0], v[1], sizeof name, NULL, name);
        if (!room(sizeof name)) return fail(c, GL_OUT_OF_MEMORY);
        strcpy(G.text, name);
        return say(out);
    case ES_BLOCK_PARAM:
        if (v[2] == GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES) {
            int indices[128] = {0};
            glGetActiveUniformBlockiv(v[0], v[1], GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &k);
            if (k < 0 || (unsigned)k > CZ_ARRAY_SIZE(indices)) return fail(c, GL_INVALID_OPERATION);
            glGetActiveUniformBlockiv(v[0], v[1], v[2], indices);
            if (!room((size_t)k*13 + 1)) return fail(c, GL_OUT_OF_MEMORY);
            int len = 0;
            for (int j = 0; j < k; ++j)
                len += snprintf(G.text+len, 13, "%s%d", j ? " " : "", indices[j]);
            return say(out);
        }
        glGetActiveUniformBlockiv(v[0], v[1], v[2], &k);
        break;
    case ES_UNIFORM_INDEX: {
        const char *ptr = name;
        unsigned index = GL_INVALID_INDEX;
        glGetUniformIndices(v[0], 1, &ptr, &index);
        k = (int)index;
        break;
    }
    case ES_UNIFORM_PARAM: {
        unsigned idx = v[1];
        glGetActiveUniformsiv(v[0], 1, &idx, v[2], &k);
        break;
    }
    case ES_TF_BIND: glBindTransformFeedback(v[0], v[1]); return;
    case ES_TF_VARYINGS: {
        const char *names[8];
        char buf[8*64];
        if (v[1] < 0 || v[1] > 8 || sn >= sizeof buf || (sn && memchr(s, 0, sn)))
            return fail(c, GL_INVALID_VALUE);
        if (sn) memcpy(buf, s, sn);
        buf[sn] = 0;
        char *cur = buf;
        for (int i = 0; i < v[1]; ++i) {
            char *end = strchr(cur, '\n');
            if (!!end != (i + 1 < v[1])) return fail(c, GL_INVALID_VALUE);
            if (end) *end = 0;
            if (!*cur || strlen(cur) >= 64) return fail(c, GL_INVALID_VALUE);
            names[i] = cur;
            if (end) cur = end + 1;
        }
        glTransformFeedbackVaryings(v[0], v[1], names, v[2]);
        return;
    }
    case ES_BLIT: {
        i32 at[8];
        for (int i = 0; i < 8; i++) {   /* the canvas may have a smaller target than the page counts */
            bool to = i > 3, whole = to ? c->framebuffer != 0 : c->reading != 0;
            at[i] = whole ? v[i] : i & 1 ? up(c, v[i]) : across(c, v[i]);
        }
        if (begin_frame(c, 0))
            glBlitFramebuffer(at[0], at[1], at[2], at[3], at[4], at[5], at[6], at[7], (u32)v[8], v[9]);
        return;
    }
    case ES_TF_START: glBeginTransformFeedback(v[0]); return;
    case ES_TF_PAUSE: glPauseTransformFeedback(); return;
    case ES_TF_RESUME: glResumeTransformFeedback(); return;
    case ES_TF_END: glEndTransformFeedback(); return;
    case ES_TF_GET: {
        unsigned type = 0;
        glGetTransformFeedbackVarying(v[0],v[1],sizeof name,NULL,&k,&type,name);
        if (!type) { out->kind = WEB_NOTHING; return; }
        if (!room(160)) return fail(c, GL_OUT_OF_MEMORY);
        snprintf(G.text, 160, "%d %u %s", k,type,name);
        return say(out);
    }
    }
    out->number = k;
}

static void ask(context_t *c, int what, i32 id, const char *s, size_t sn, const i32 *two, web_reply_t *out)
{
    i32 more = two[0];
    char name[128];
    int k = 0;
    if (what == ASK_UNIFORM || what == ASK_ATTRIB || what == ASK_BIND_ATTRIB) {
        out->number = -1;
        if (sn >= sizeof name)
            return fail(c, GL_INVALID_VALUE);
        memcpy(name, s, sn);
        name[sn] = 0;
    }
    switch (what) {
    case ASK_ERROR:
        k = c->error;
        c->error = 0;
        if (!k) fine(c), k = c->error, c->error = 0;
        out->number = k;
        return;
    case ASK_CREATE:
        if (!c->es && id > K_ARRAYS) return fail(c, GL_INVALID_ENUM);
        out->number = create(id);
        return;
    case ASK_SHADER:
        if (id != GL_VERTEX_SHADER && id != GL_FRAGMENT_SHADER) fail(c, GL_INVALID_ENUM);
        else out->number = glCreateShader(id);
        return;
    case ASK_SOURCE:
        if (sn > SOURCE_MAX) {
            fail(c, GL_OUT_OF_MEMORY);
            return;
        }
        k = (int)sn;
        glShaderSource((u32)id, 1, &s, &k);
        return;
    case ASK_SHADER_IV: glGetShaderiv((u32)id, more, &k); out->number = k; return;
    case ASK_PROGRAM_IV:
        if (more != GL_LINK_STATUS && more != GL_DELETE_STATUS && more != GL_VALIDATE_STATUS && more != GL_ATTACHED_SHADERS &&
            more != GL_ACTIVE_ATTRIBUTES && more != GL_ACTIVE_UNIFORMS &&
            !(c->es && (more == GL_ACTIVE_UNIFORM_BLOCKS || more == GL_TRANSFORM_FEEDBACK_BUFFER_MODE ||
                        more == GL_TRANSFORM_FEEDBACK_VARYINGS)))
            return fail(c, GL_INVALID_ENUM);
        glGetProgramiv((u32)id, more, &k);
        out->number = k;
        return;
    case ASK_SHADER_LOG: case ASK_PROGRAM_LOG:
        if (!room(1024))
            return;
        if (what == ASK_SHADER_LOG) glGetShaderInfoLog((u32)id, 1024, &k, G.text);
        else glGetProgramInfoLog((u32)id, 1024, &k, G.text);
        say(out);
        return;
    case ASK_UNIFORM: out->number = glGetUniformLocation((u32)id, name); return;
    case ASK_ATTRIB: out->number = glGetAttribLocation((u32)id, name); return;
    case ASK_BIND_ATTRIB: glBindAttribLocation((u32)id, (u32)more, name); return;
    case ASK_ACTIVE_UNIFORM: case ASK_ACTIVE_ATTRIB: {
        int count = 0;
        u32 type = 0;
        name[0] = 0;
        if (what == ASK_ACTIVE_UNIFORM) glGetActiveUniform((u32)id, (u32)more, sizeof name, &k, &count, &type, name);
        else glGetActiveAttrib((u32)id, (u32)more, sizeof name, &k, &count, &type, name);
        if (!type || !room(sizeof name + 32)) {
            out->kind = WEB_NOTHING;
            return;
        }
        snprintf(G.text, sizeof name + 32, "%d %u %s", count, (unsigned)type, name);
        say(out);
        return;
    }
    case ASK_STATUS:
        out->number = glCheckFramebufferStatus(id);
        return;
    case ASK_INTEGERS: case ASK_FLOATS: {
        i32 v[16] = {0};
        float f[16] = {0};
        if (id == GL_VIEWPORT || id == GL_SCISSOR_BOX)       /* as the page has set them */
            memcpy(v, id == GL_VIEWPORT ? c->viewport : c->box, 4 * sizeof v[0]);
        else if (what == ASK_INTEGERS) glGetIntegerv(id, v);
        else glGetFloatv(id, f);
        if (!room(80))
            return;
        if (what == ASK_INTEGERS) snprintf(G.text, 80, "%d %d %d %d", v[0], v[1], v[2], v[3]);
        else snprintf(G.text, 80, "%.9g %.9g %.9g %.9g", (double)f[0], (double)f[1], (double)f[2], (double)f[3]);
        say(out);
        return;
    }
    case ASK_ENABLED: out->number = glIsEnabled(id); return;
    case ASK_LOST: out->number = cz_gl_context_lost(c->gl); return;
    case ASK_IS: out->number = known(id, (u32)more); return;
    case ASK_BUFFER: glGetBufferParameteriv(id, more, &k); out->number = k; return;
    case ASK_ATTACHMENT: glGetFramebufferAttachmentParameteriv(id, more, two[1], &k); out->number = k; return;
    case ASK_RENDERBUFFER: glGetRenderbufferParameteriv(id, more, &k); out->number = k; return;
    case ASK_PARAMETER: glGetTexParameteriv(id, more, &k); out->number = k; return;
    case ASK_VERTEX: {
        int v[4] = {0};
        glGetVertexAttribiv((u32)id, more, v);
        out->number = v[0];
        return;
    }
    case ASK_OFFSET: {
        void *p = NULL;
        glGetVertexAttribPointerv((u32)id, more, &p);
        out->number = (i32)(uintptr_t)p;
        return;
    }
    case ASK_VERTEX_NOW: {
        float f[4] = {0};
        glGetVertexAttribfv((u32)id, GL_CURRENT_VERTEX_ATTRIB, f);
        if (!room(80))
            return;
        snprintf(G.text, 80, "%.9g %.9g %.9g %.9g", (double)f[0], (double)f[1], (double)f[2], (double)f[3]);
        say(out);
        return;
    }
    case ASK_ATTACHED: {
        u32 v[2] = {0};
        glGetAttachedShaders((u32)id, 2, &k, v);
        if (!room(32))
            return;
        if (k) snprintf(G.text, 32, k > 1 ? "%u %u" : "%u", (unsigned)v[0], (unsigned)v[1]);
        say(out);
        return;
    }
    case ASK_VALUE: value((u32)id, more, out); return;
    }
}

/* RGBA of a part, the lowest row first; empty outside. */
static void read(context_t *c, const i32 *v, web_reply_t *out)
{
    int x = v[0], y = v[1], w = v[2], h = v[3];
    out->kind = WEB_NOTHING;
    if (w <= 0 || h <= 0)
        return;
    if (w > 4096 || h > 4096 || w * h > SIDE * SIDE || !room((size_t)w * (size_t)h * 4))
        return fail(c, GL_OUT_OF_MEMORY);
    if (!pixels(c, x, y, w, h, (u32 *)G.text))
        return fail(c, GL_OUT_OF_MEMORY);
    out->kind = WEB_TEXT;
    out->text = G.text;
    out->len = (size_t)w * (size_t)h * 4;
}

/* A row for the page: c->w pixels become c->page_w.  px has room for one more. */
static void fit(const context_t *c, u32 *to, u32 *px)
{
    if (c->page_w == c->w) {
        memcpy(to, px, (size_t)c->w * 4);
        return;
    }
    px[c->w] = px[c->w - 1];
    const u32 M = 0xff00ff, step = ((u32)c->w << 16) / (u32)c->page_w;
    for (u32 x = 0, at = (step - 0x10000) / 2; x < (u32)c->page_w; x++, at += step) {
        u32 a = px[at >> 16], b = px[(at >> 16) + 1], k = at >> 8 & 255;
        *to++ = (((a & M) * (256 - k) + (b & M) * k) >> 8 & M) | (((a >> 8 & M) * (256 - k) + (b >> 8 & M) * k) & ~M);
    }
}

/* The page wants colours multiplied with alpha, and none above it. */
void web_gl_tame(u32 *px, int n, bool straight)
{
    for (int x = 0; x < n; x++) {
        u32 p = px[x], a = p >> 24;
        if (a == 255)
            continue;
        u32 r = p & 255, g = p >> 8 & 255, b = p >> 16 & 255;
        if (straight)
            r = (r * a + 127) / 255, g = (g * a + 127) / 255, b = (b * a + 127) / 255;
        px[x] = a << 24 | CZ_MIN(b, a) << 16 | CZ_MIN(g, a) << 8 | CZ_MIN(r, a);
    }
}

#include "gl_present.h"

/* The page can also write a canvas outside its WebGL context. */
void web_gl_canvas_changed(void)
{
    G.presented = NULL;
}

/* The existing page buffer is also the reference for the previous PUT.
 * Compare before overwriting and keep unchanged rows outside the upload.
 * An identical frame still sends one row to preserve canvas notification. */
static void changed_rows(context_t *c, const u16 *from, int *top, int *rows)
{
    u32 line[TARGET];
    int first = c->h, last = 0;
    size_t bytes = (size_t)c->page_w * 4;
    for (int y = 0; y < c->h; ++y) {
        u32 *row = c->rgba + (size_t)y * c->page_w;
        web_gl_present565(line, from + (size_t)y * c->w, c->w, c->page_w, 1);
        if (!memcmp(row, line, bytes)) continue;
        memcpy(row, line, bytes);
        if (first == c->h) first = y;
        last = y;
    }
    *top = first == c->h ? 0 : first;
    *rows = last - *top + 1;
}

/* The end of a turn: what has been drawn becomes the picture of the canvas. */
static void show(context_t *c, i32 node, bool presenting)
{
    end_frame(c, presenting);
    fine(c);                     /* for the log, if the page does not ask */
    if (!c->drawn)
        return;
    c->drawn = false;
    const u16 *from = c->alpha ? NULL : cz_gl_output(c->gl);
    const u8 *from4 = c->alpha ? cz_gl_output_rgba(c->gl) : NULL;
    if (!from && !from4)
        return;
    u64 t = cz_time_us();
    web_prof_at(WEB_AT_COPY);
    c->node = node;
    if (web_layer_show(&(web_gl_picture_t){ node, c->w, c->h, c->page_w, c->straight, from, (const u32 *)(const void *)from4 })) {
        G.presented = NULL;      /* the page gets the layer's last picture later, not from c->rgba */
        c->shown = true;
        c->show_us += cz_time_us() - t;
        web_prof_at(WEB_AT_SHOWN);
        return;
    }
    int top = 0, rows = c->h;
    if (from && G.presented == c && G.presented_node == node) {
        changed_rows(c, from, &top, &rows);
    } else if (from) {
        web_gl_present565(c->rgba, from, c->w, c->page_w, c->h);
    } else {
        for (int y = 0; y < c->h; ++y) {
            u32 px[TARGET + 1];
            memcpy(px, from4 + (size_t)y * (size_t)c->w * 4, (size_t)c->w * 4);
            web_gl_tame(px, c->w, c->straight);
            fit(c, c->rgba + (size_t)y * (size_t)c->page_w, px);
        }
    }
    char at[64];
    int l = snprintf(at, sizeof at, "%d %d 0 0 %d %d 0 %d", c->page_w, rows, c->page_w, rows, top);
    web_reply_t out;
    web_prof_at(WEB_AT_PUT);
    c->put = true;
    G.putting = true;
    web_js_host(WEB_DOM_PUT, (i32[]){node, 1, 0}, (const char *)(c->rgba + (size_t)top * (size_t)c->page_w),
                (size_t)c->page_w * (size_t)rows * 4, at, (size_t)l, &out);
    G.putting = false;
    G.presented = from && out.number == 1 ? c : NULL;
    G.presented_node = node;
    c->show_us += cz_time_us() - t;
}

bool web_gl_putting(void) { return G.putting; }

static const context_t *only(void)
{
    const context_t *c = NULL;
    for (int i = 0; i < CONTEXTS; i++)
        if (G.c[i].gl) {
            if (c)
                return NULL;
            c = &G.c[i];
        }
    return c && c->put ? c : NULL;
}

bool web_gl_last(web_gl_picture_t *p)
{
    const context_t *c = only();
    if (c)
        *p = (web_gl_picture_t){ c->node, c->w, c->h, c->page_w, c->straight, c->alpha ? NULL : (const u16 *)c->rgba, c->alpha ? c->rgba : NULL };
    return c != NULL;
}

void web_gl_kept(u32 *to)
{
    const context_t *c = only();
    if (c)
        memcpy(to, c->rgba, (size_t)c->page_w * (size_t)c->h * 4);
}

/* ---- contexts ---- */
static int start(const i32 *a, const char *s, size_t sn)
{
    if (!cz_is_emulated() && cz_v3d_init() < 0)
        return -1;
    i32 more[2];                 /* the size of the canvas */
    numbers(s, sn, more, 2);
    int i = 0;
    while (i < CONTEXTS && G.c[i].gl)
        i++;
    if (a[0] == 0)               /* could there be one? */
        return i == CONTEXTS ? -1 : ((a[2] & 16) && !cz_is_emulated() ? 1 : 0);
    if (i == CONTEXTS || a[0] < 0 || a[1] <= 0 || a[0] > TARGET || a[1] > TARGET || more[0] <= 0 || more[1] <= 0)
        return -1;
    if (!G.gpu.on && !cz_is_emulated() && web_prof_begin()) {
        G.gpu.on = true;
        G.gpu.busy0 = cz_v3d_busy_us();
        cz_v3d_perf_enable(true);
    }
    context_t *c = &G.c[i];
    memset(c, 0, sizeof *c);
    c->page_w = a[0];
    c->rgba = cz_malloc((size_t)a[0] * (size_t)a[1] * 4);
    c->w = (a[0] + WIDE - 1) / WIDE * WIDE, c->h = a[1];
    c->es = (a[2] & 8) != 0;
    c->keep = a[2] & 1, c->alpha = a[2] & 2, c->straight = a[2] & 4;
    c->gl = !c->rgba ? NULL : c->alpha ? cz_gl_create_rgba(c->w, c->h) : cz_gl_create_cached(c->w, c->h);
    if (!c->gl) {
        cz_free(c->rgba);
        c->rgba = NULL;
        return -1;
    }
    cz_gl_set_limits(c->gl, c->budget = FIRST, OBJECTS);
    cz_gl_buffers_only(c->gl);
    c->cw = more[0], c->ch = more[1];
    c->viewport[2] = c->box[2] = c->cw;
    c->viewport[3] = c->box[3] = c->ch;
    c->depth = 1;
    c->depth_mask = true;
    c->mask[0] = c->mask[1] = c->mask[2] = c->mask[3] = true;
    c->stencil_mask = ~0u;
    c->align = 4;
    /* The C API starts as a desktop GL for sketches. */
    c->antialias = (a[2] & 16) && !c->keep && !cz_is_emulated();
    if (c->antialias)
        glEnable(GL_MULTISAMPLE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDepthFunc(GL_LESS);
    clear_all(c);
    return i;
}

/* The canvas has another size: a target for it, empty.  False: the old one stays, and is stretched. */
static bool resize(context_t *c, const i32 *v)
{
    web_gl_canvas_changed();
    c->cw = CZ_MAX(1, v[0]), c->ch = CZ_MAX(1, v[1]);
    int w = (v[2] + WIDE - 1) / WIDE * WIDE;
    bool other = v[2] > 0 && v[3] > 0 && v[2] <= TARGET && v[3] <= TARGET;
    end_frame(c, false);
    if (other) {
        u32 *rgba = cz_malloc((size_t)v[2] * (size_t)v[3] * 4);
        other = rgba && !cz_gl_resize(c->gl, w, v[3]);
        if (other) {
            cz_free(c->rgba);
            c->rgba = rgba;
            c->page_w = v[2], c->w = w, c->h = v[3];
            c->put = false;
        } else
            cz_free(rgba);
    }
    place(c, c->viewport, glViewport);
    place(c, c->box, glScissor);
    u32 f = c->framebuffer;
    if (f) glBindFramebuffer(GL_DRAW_FRAMEBUFFER, c->framebuffer = 0);
    if (begin_frame(c, 0))
        clear_all(c);
    if (f) glBindFramebuffer(GL_DRAW_FRAMEBUFFER, c->framebuffer = f);
    return other;
}

void web_gl_call(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, web_reply_t *out)
{
    if (op == WEB_GL_NEW) {
        out->number = start(a, s, sn);
        return;
    }
    if (a[0] < 0 || a[0] >= CONTEXTS || !G.c[a[0]].gl)
        return;
    context_t *c = &G.c[a[0]];
    i32 v[12];
    out->number = 0;
    cz_gl_bind(c->gl);
    web_prof_at(WEB_AT_GL);
    u64 t0 = cz_time_us();
    switch (op) {
    case WEB_GL_RUN:
        if ((sn && !s) || sn % sizeof(value_t) || sn > 8192*sizeof(value_t))
            return fail(c, GL_INVALID_VALUE);
        out->number = run(c, s, sn);
        break;
    case WEB_GL_DATA: {
        const int counts[] = {3,2,9,8,11,11};
        if ((unsigned)a[1] >= CZ_ARRAY_SIZE(counts) || tn >= 160 ||
            numbers(t,tn,v,12) != counts[a[1]] || (sn && !s) || sn > PAYLOAD)
            return fail(c, GL_INVALID_VALUE);
        data(c, a[1], a[2] != 0, s, sn, v);
        break;
    }
    case WEB_GL_ASK:
        if (a[1] == ASK_ES) {
            if (tn >= 160 || (sn && !s)) return fail(c, GL_INVALID_VALUE);
            es_command(c, a[2], s, sn, v, numbers(t,tn,v,12), out);
        } else {
            numbers(t, tn, v, 2);
            ask(c, a[1], a[2], s, sn, v, out);
        }
        return;
    case WEB_GL_READ:
        if (a[1] == 1) {
            out->kind = WEB_NOTHING;
            if (!c->es || numbers(t,tn,v,4) != 3 || !buffer_target(c,v[0]) ||
                v[1] < 0 || v[2] <= 0 || (unsigned)v[2] > PAYLOAD)
                return fail(c, GL_INVALID_VALUE);
            if (!room((size_t)v[2])) return fail(c, GL_OUT_OF_MEMORY);
            glGetBufferSubData(v[0], v[1], v[2], G.text);
            if (fine(c)) {
                out->kind = WEB_TEXT;
                out->text = G.text;
                out->len = (size_t)v[2];
            }
            return;
        }
        numbers(t, tn, v, 4); read(c, v, out); return;
    case WEB_GL_SHOW:
        if (a[2] > 0) {          /* the canvas has another size now; it is shown when the page has made room for it */
            numbers(t, tn, v, 4);
            out->number = resize(c, v);
            web_prof_at(WEB_AT_GL_END);
            return;
        }
        show(c, a[1], a[2] == 0);    /* -1 takes a snapshot mid-turn */
        web_prof_at(WEB_AT_GL_END);
        return;
    }
    c->draw_us += cz_time_us() - t0;
    web_prof_at(WEB_AT_GL_END);
}

void web_gl_shown(void)
{
    for (int i = 0; i < CONTEXTS; i++)
        if (G.c[i].gl && !G.c[i].framed && !G.c[i].drawn)
            G.c[i].shown = true;
}

void web_gl_end(void)
{
    if (web_prof_begin()) say_commands();
    gpu_say();
    for (int i = 0; i < CONTEXTS; i++) {
        context_t *c = &G.c[i];
        if (!c->gl)
            continue;
        end_frame(c, false);
        if (c->frames)
            CZ_LOGI("web", "webgl: %dx%d for %dx%d, %u frames, %u draws, %u triangles; a frame: %u us of GL, %u us to the page",
                    c->w, c->h, c->cw, c->ch, (unsigned)c->frames, (unsigned)c->draws, (unsigned)c->triangles,
                    (unsigned)(c->draw_us / c->frames), (unsigned)(c->show_us / c->frames));
        cz_gl_bind(c->gl);
        cz_gl_destroy(c->gl);
        cz_free(c->rgba);
    }
    cz_free(G.text);
    memset(&G, 0, sizeof G);
}
#endif
#endif
