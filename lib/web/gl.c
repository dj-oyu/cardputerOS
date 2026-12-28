/* WebGL of the page's canvases: what webgl.js asks for, checked and handed to
 * the WebGL C API (cz/webgl.h, docs/modules/webgl.md).  Nothing is drawn here:
 * what that API lacks is ordered in docs/TINYGL_API_CANDIDATES.md.
 * Everything runs on the scripts' thread, which owns the contexts. */
#ifdef CZ_WEB
#include <cz/webgl.h>            /* before anything that includes cz/gl.h */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/v3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

#ifdef CZ_OXIDE_SHELL
#define CONTEXTS   8
#define PAYLOAD    (8u << 20)    /* buffers and textures of a context */
#define OBJECTS    352
#define CHUNK      3072          /* vertices of one draw: the scripts can be stopped in between */
#define MOST       65535         /* of strips, fans and lines, which stay in one piece */
#define SIDE       1024          /* of a texture */
#define SOURCE_MAX (64u << 10)
/* The V3D stores rows of whole 16 bytes, also behind the end of a narrower
 * buffer: a target of another width would overwrite the heap (C12 in the list
 * of orders).  So the target of a canvas is a little wider than its picture, and
 * others are refused.  All of it is drawn on: a smaller viewport is slow. */
#define WIDE       8             /* pixels */
#define NAMES      65            /* of textures; there are fewer renderbuffers and framebuffers */
#define LEVELS     11

/* The commands of webgl.js, in its order. */
enum { C_ACTIVE, C_ATTACH, C_BUFFER, C_FRAMEBUFFER, C_RENDERBUFFER, C_TEXTURE, C_BLEND_COLOR, C_BLEND_EQUATION, C_BLEND_FUNC,
       C_CLEAR, C_CLEAR_COLOR, C_CLEAR_DEPTH, C_CLEAR_STENCIL, C_COLOR_MASK, C_COMPILE, C_CULL, C_DELETE, C_DEPTH_FUNC,
       C_DEPTH_MASK, C_DEPTH_RANGE, C_DETACH, C_CAP, C_ARRAY, C_DRAW, C_ELEMENTS, C_FB_RENDERBUFFER, C_FB_TEXTURE,
       C_FRONT, C_MIPMAP, C_LINE, C_LINK, C_STORE, C_OFFSET, C_STORAGE, C_SCISSOR, C_STENCIL_FUNC, C_STENCIL_MASK,
       C_STENCIL_OP, C_PARAMETER, C_UNIFORM, C_USE, C_VALIDATE, C_ATTRIB, C_POINTER, C_VIEWPORT, C_COUNT };
static const u8 values[C_COUNT] = {
    [C_ACTIVE] = 1, [C_ATTACH] = 2, [C_BUFFER] = 2, [C_FRAMEBUFFER] = 2, [C_RENDERBUFFER] = 2, [C_TEXTURE] = 2, [C_BLEND_COLOR] = 4,
    [C_BLEND_EQUATION] = 2, [C_BLEND_FUNC] = 4, [C_CLEAR] = 1, [C_CLEAR_COLOR] = 4, [C_CLEAR_DEPTH] = 1, [C_CLEAR_STENCIL] = 1,
    [C_COLOR_MASK] = 4, [C_COMPILE] = 1, [C_CULL] = 1, [C_DELETE] = 2, [C_DEPTH_FUNC] = 1, [C_DEPTH_MASK] = 1, [C_DEPTH_RANGE] = 2,
    [C_DETACH] = 2, [C_CAP] = 2, [C_ARRAY] = 2, [C_DRAW] = 3, [C_ELEMENTS] = 4, [C_FB_RENDERBUFFER] = 4, [C_FB_TEXTURE] = 5,
    [C_FRONT] = 1, [C_MIPMAP] = 1, [C_LINE] = 1, [C_LINK] = 1, [C_STORE] = 2, [C_OFFSET] = 2, [C_STORAGE] = 4, [C_SCISSOR] = 4,
    [C_STENCIL_FUNC] = 4, [C_STENCIL_MASK] = 2, [C_STENCIL_OP] = 4, [C_PARAMETER] = 3, [C_UNIFORM] = 3 /* and the numbers */,
    [C_USE] = 1, [C_VALIDATE] = 1, [C_ATTRIB] = 5, [C_POINTER] = 6, [C_VIEWPORT] = 4,
};
enum { ASK_ERROR, ASK_CREATE, ASK_SHADER, ASK_SOURCE, ASK_SHADER_IV, ASK_PROGRAM_IV, ASK_SHADER_LOG, ASK_PROGRAM_LOG, ASK_UNIFORM,
       ASK_ATTRIB, ASK_BIND_ATTRIB, ASK_ACTIVE_UNIFORM, ASK_ACTIVE_ATTRIB, ASK_STATUS, ASK_INTEGERS, ASK_FLOATS, ASK_ENABLED, ASK_LOST };
enum { K_BUFFER, K_TEXTURE, K_FRAMEBUFFER, K_RENDERBUFFER, K_PROGRAM, K_SHADER };
enum { DATA_BUFFER, DATA_BUFFER_PART, DATA_TEXTURE, DATA_TEXTURE_PART };

typedef union { u32 u; i32 i; float f; } value_t;
typedef struct {
    cz_gl_ctx_t *gl;
    int  w, h;                   /* of the target */
    int  page_w;                 /* of the picture for the page, up to 7 pixels narrower */
    int  cw, ch;                 /* of the canvas, which coordinates are meant for */
    bool keep;                   /* preserveDrawingBuffer */
    bool shown;                  /* on the page since the last frame */
    bool framed;                 /* between begin_frame and end_frame */
    bool drawn;                  /* the canvas has changed since the last WEB_GL_SHOW */
    int  error;                  /* one that the C API does not see */
    u32  framebuffer, program;
    int  viewport[4], box[4];    /* as the page has set them */
    float color[4], depth;
    int  stencil;
    bool mask[4], depth_mask, scissor;
    u32  stencil_mask;
    int  align;
    bool flip, premultiply;
    int  unit;
    u32  bound[4], renderbuffer;
    u16  wide[NAMES][LEVELS], rb_wide[NAMES];                  /* widths of what may become a target */
    struct { u32 name; u8 level; bool texture; } attached[NAMES]; /* of a framebuffer */
    u32 *rgba;                   /* w x h, for the page */
    u32  frames, draws, triangles;
    u64  draw_us, show_us;
} context_t;

static struct {
    context_t c[CONTEXTS];
    context_t *frame;            /* the one between begin and end: they share the V3D's vertices */
    char *text;                  /* of the last answer */
} G;

static void fail(context_t *c, int error) { if (!c->error) c->error = error; }

/* ---- frames ---- */
static void end_frame(context_t *c)
{
    if (!c->framed)
        return;
    c->framed = false;
    if (G.frame == c)
        G.frame = NULL;
    u64 t = cz_time_us();
    int rc = cz_gl_end_frame(c->gl, NULL);
    c->draw_us += cz_time_us() - t;
    if (rc < 0)
        CZ_LOGW("web", "webgl: a frame failed (%d)", rc);
    else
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
    if (c->framebuffer) glBindFramebuffer(GL_FRAMEBUFFER, 0);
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
    if (c->framebuffer) glBindFramebuffer(GL_FRAMEBUFFER, c->framebuffer);
}

/* Before anything that draws.  bits: it is a clear of these. */
static bool begin_frame(context_t *c, u32 bits)
{
    if (!c->framed) {
        if (G.frame)
            end_frame(G.frame);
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
    if (e)
        fail(c, e);
    return !e;
}

static bool target_fits(const context_t *c)
{
    u32 f = c->framebuffer;
    if (!f)
        return true;
    if (f >= NAMES || c->attached[f].name >= NAMES)
        return false;
    return (c->attached[f].texture ? c->wide[c->attached[f].name][c->attached[f].level] : c->rb_wide[c->attached[f].name]) % WIDE == 0;
}

static void draw(context_t *c, int mode, int first, int count, int type, u32 offset)
{
    if (mode < GL_POINTS || mode > GL_TRIANGLE_FAN)
        return fail(c, GL_INVALID_ENUM);
    if (first < 0 || count < 0 || offset > 0x7fffffff)
        return fail(c, GL_INVALID_VALUE);
    if (!c->program || (mode != GL_TRIANGLES && count > MOST))
        return fail(c, GL_INVALID_OPERATION);
    int bytes = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
    if (type && !bytes)
        return fail(c, GL_INVALID_ENUM);
    if (offset & (u32)(bytes ? bytes - 1 : 0))
        return fail(c, GL_INVALID_OPERATION);
    if (!target_fits(c))
        return fail(c, GL_INVALID_FRAMEBUFFER_OPERATION);
    if (!count || !begin_frame(c, 0))
        return;
    c->draws++;
    if (mode == GL_TRIANGLES)
        count -= count % 3;
    for (int at = 0; at < count; at += CHUNK) {
        int n = mode == GL_TRIANGLES ? CZ_MIN(CHUNK, count - at) : count;
        if (at && (web_js_poll() || c->error))
            return;
        if (type)
            glDrawElements(mode, n, type, (const void *)((uintptr_t)offset + (uintptr_t)at * (uintptr_t)bytes));
        else if (first > 0x7fffffff - count)
            return fail(c, GL_INVALID_OPERATION);
        else
            glDrawArrays(mode, first + at, n);
        if (n == count)
            break;
        fine(c);
    }
}

static void uniform(context_t *c, int at, int kind, int count, const value_t *v)
{
    (void)c;
    const float *f = &v->f;
    int i = v->i;
    switch (kind) {
    case 1: glUniform1fv(at, count, f); return;
    case 2: glUniform2fv(at, count, f); return;
    case 3: glUniform3fv(at, count, f); return;
    case 4: glUniform4fv(at, count, f); return;
    case 5: if (count == 1) glUniform1i(at, i); else glUniform1iv(at, count, &v->i); return;
    case 9: glUniformMatrix3fv(at, count, GL_FALSE, f); return;
    case 16: glUniformMatrix4fv(at, count, GL_FALSE, f); return;
    }
}

static void delete(context_t *c, int kind, u32 name)
{
    switch (kind) {
    case K_BUFFER: glDeleteBuffers(1, &name); return;
    case K_TEXTURE: glDeleteTextures(1, &name); return;
    case K_FRAMEBUFFER:
        glDeleteFramebuffers(1, &name);
        if (c->framebuffer == name) {
            c->framebuffer = 0;
            place(c, c->viewport, glViewport);
            place(c, c->box, glScissor);
        }
        return;
    case K_RENDERBUFFER: glDeleteRenderbuffers(1, &name); return;
    case K_PROGRAM: glDeleteProgram(name); return;
    case K_SHADER: glDeleteShader(name); return;
    }
}

static void one(context_t *c, int op, const value_t *v)
{
    switch (op) {
    case C_ACTIVE:
        if (v[0].i < GL_TEXTURE0 || v[0].i >= GL_TEXTURE0 + 4)
            return fail(c, GL_INVALID_ENUM);
        c->unit = v[0].i - GL_TEXTURE0;
        glActiveTexture(v[0].i);
        return;
    case C_ATTACH: glAttachShader(v[0].u, v[1].u); return;
    case C_BUFFER:
        if (v[0].i != GL_ARRAY_BUFFER && v[0].i != GL_ELEMENT_ARRAY_BUFFER)
            return fail(c, GL_INVALID_ENUM);
        glBindBuffer(v[0].i, v[1].u);
        return;
    case C_FRAMEBUFFER:
        glBindFramebuffer(v[0].i, v[1].u);
        if (v[0].i == GL_FRAMEBUFFER) {
            c->framebuffer = v[1].u;
            place(c, c->viewport, glViewport);
            place(c, c->box, glScissor);
        }
        return;
    case C_RENDERBUFFER:
        fine(c);
        glBindRenderbuffer(v[0].i, v[1].u);
        if (fine(c)) c->renderbuffer = v[1].u;
        return;
    case C_TEXTURE:
        fine(c);
        glBindTexture(v[0].i, v[1].u);
        if (fine(c)) c->bound[c->unit] = v[1].u;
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
        case GL_SCISSOR_TEST: c->scissor = v[1].i != 0; break;
        case GL_BLEND: case GL_CULL_FACE: case GL_DEPTH_TEST: case GL_POLYGON_OFFSET_FILL: case GL_STENCIL_TEST: break;
        case 0x0BD0: case 0x809E: case 0x80A0: return;      /* dither, the two of multisampling: nothing to see */
        default: return fail(c, GL_INVALID_ENUM);
        }
        (v[1].i ? glEnable : glDisable)(v[0].i);
        return;
    case C_ARRAY: (v[1].i ? glEnableVertexAttribArray : glDisableVertexAttribArray)(v[0].u); return;
    case C_DRAW: draw(c, v[0].i, v[1].i, v[2].i, 0, 0); return;
    case C_ELEMENTS: draw(c, v[0].i, 0, v[1].i, v[2].i ? v[2].i : -1, v[3].u); return;
    case C_FB_RENDERBUFFER:
        if (!c->framebuffer)
            return fail(c, GL_INVALID_OPERATION);
        fine(c);
        glFramebufferRenderbuffer(v[0].i, v[1].i, v[2].i, v[3].u);
        if (fine(c) && v[1].i == GL_COLOR_ATTACHMENT0 && c->framebuffer < NAMES)
            c->attached[c->framebuffer].name = v[3].u, c->attached[c->framebuffer].texture = false;
        return;
    case C_FB_TEXTURE:
        if (!c->framebuffer)
            return fail(c, GL_INVALID_OPERATION);
        if (v[4].i < 0 || v[4].i >= LEVELS)
            return fail(c, GL_INVALID_VALUE);
        fine(c);
        glFramebufferTexture2D(v[0].i, v[1].i, v[2].i, v[3].u, v[4].i);
        if (fine(c) && c->framebuffer < NAMES)
            c->attached[c->framebuffer].name = v[3].u, c->attached[c->framebuffer].level = (u8)v[4].i, c->attached[c->framebuffer].texture = true;
        return;
    case C_FRONT: glFrontFace(v[0].i); return;
    case C_MIPMAP: {
        fine(c);
        glGenerateMipmap(v[0].i);
        u32 t = c->bound[c->unit];
        if (fine(c) && t < NAMES)
            for (int i = 1; i < LEVELS; i++)
                c->wide[t][i] = c->wide[t][i - 1] > 1 ? c->wide[t][i - 1] / 2 : c->wide[t][i - 1];
        return;
    }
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
        fine(c);
        glRenderbufferStorage(v[0].i, f, v[2].i, v[3].i);
        if (fine(c) && c->renderbuffer < NAMES)
            c->rb_wide[c->renderbuffer] = (u16)v[2].i;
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
    }
}

/* 1: the canvas looks different now. */
static int run(context_t *c, const char *s, size_t n)
{
    value_t v[3 + 16 * 128];
    n /= 4;
    for (size_t i = 0; i < n;) {
        u32 op;
        memcpy(&op, s + 4 * i++, 4);
        if (op >= C_COUNT || values[op] > n - i)
            break;
        size_t k = values[op];
        memcpy(v, s + 4 * i, 4 * k);
        i += k;
        if (op == C_UNIFORM) {   /* where, what, how many; the numbers */
            size_t each = v[1].u == 5 ? 1 : v[1].u;
            if (!each || each > 16 || v[2].u > 2048 / each || each * v[2].u > n - i)
                break;
            memcpy(v + 3, s + 4 * i, 4 * each * v[2].u);
            i += each * v[2].u;
            uniform(c, v[0].i, v[1].i, v[2].i, v + 3);
            continue;
        }
        one(c, (int)op, v);
        if ((op == C_DRAW || op == C_ELEMENTS || op == C_COMPILE || op == C_LINK || op == C_MIPMAP) && web_js_poll())
            break;
    }
    return c->drawn;
}

/* ---- data ---- */
static int numbers(const char *t, size_t n, i32 *v, int most)
{
    char b[160];
    n = CZ_MIN(n, sizeof b - 1);
    memcpy(b, t, n);
    b[n] = 0;
    int k = 0;
    for (char *p = b, *end; k < most; p = end) {
        long x = strtol(p, &end, 10);
        if (end == p)
            break;
        v[k++] = (i32)x;
    }
    for (int i = k; i < most; i++)
        v[i] = 0;
    return k;
}

static int pixel_bytes(int format, int type)
{
    if (type == GL_UNSIGNED_BYTE)
        switch (format) {
        case GL_RGBA: return 4;
        case GL_RGB: return 3;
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
    int target = v[0], level = v[1], x = v[2], y = v[3], w = v[4], h = v[5], format = v[6], type = v[7];
    if (w < 0 || h < 0 || w > SIDE || h > SIDE)
        return fail(c, GL_INVALID_VALUE);
    int px = pixel_bytes(format, type);
    if (!px)
        return fail(c, GL_INVALID_ENUM);
    size_t row = (size_t)w * (size_t)px, stride = (row + (size_t)c->align - 1) & ~(size_t)(c->align - 1);
    if (given && w && h && n < stride * (size_t)(h - 1) + row)
        return fail(c, GL_INVALID_OPERATION);
    bool alpha = format == GL_RGBA || format == 0x190A;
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
    else {
        fine(c);
        glTexImage2D(target, level, as, w, h, 0, as, as_type, from);
        if (fine(c) && c->bound[c->unit] < NAMES)
            c->wide[c->bound[c->unit]][level] = (u16)w;    /* level: it worked */
    }
    cz_free(own);
}

static void data(context_t *c, int kind, bool given, const char *s, size_t n, const i32 *v)
{
    switch (kind) {
    case DATA_BUFFER:            /* target, usage, and the size if there are no bytes */
        if (v[0] != GL_ARRAY_BUFFER && v[0] != GL_ELEMENT_ARRAY_BUFFER) fail(c, GL_INVALID_ENUM);
        else if (!given && v[2] < 0) fail(c, GL_INVALID_VALUE);
        else glBufferData(v[0], given ? (ptrdiff_t)n : v[2], given && n ? s : NULL, v[1]);
        return;
    case DATA_BUFFER_PART:       /* target, where */
        if (v[0] != GL_ARRAY_BUFFER && v[0] != GL_ELEMENT_ARRAY_BUFFER) fail(c, GL_INVALID_ENUM);
        else if (n) glBufferSubData(v[0], v[1], (ptrdiff_t)n, s);
        return;
    case DATA_TEXTURE: upload(c, false, v, (const u8 *)s, n, given); return;
    case DATA_TEXTURE_PART: upload(c, true, v, (const u8 *)s, n, given); return;
    }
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
    }
    return name;
}

static void ask(context_t *c, int what, i32 id, const char *s, size_t sn, i32 more, web_reply_t *out)
{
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
        out->number = k ? k : glGetError();
        return;
    case ASK_CREATE: out->number = create(id); return;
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
            more != GL_ACTIVE_ATTRIBUTES && more != GL_ACTIVE_UNIFORMS)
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
        if (out->number == GL_FRAMEBUFFER_COMPLETE && !target_fits(c))
            out->number = GL_FRAMEBUFFER_UNSUPPORTED;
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
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    if (c->framebuffer || (c->w == c->cw && c->h == c->ch))
        glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, G.text);
    else {
        u32 *all = cz_calloc((size_t)c->w * (size_t)c->h, 4), *to = (u32 *)G.text;
        if (!all)
            return fail(c, GL_OUT_OF_MEMORY);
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
    }
    out->kind = WEB_TEXT;
    out->text = G.text;
    out->len = (size_t)w * (size_t)h * 4;
}

/* The end of a turn: what has been drawn becomes the picture of the canvas. */
static void show(context_t *c, i32 node)
{
    end_frame(c);
    if (!c->drawn)
        return;
    c->drawn = false;
    const u16 *from = cz_gl_output(c->gl);
    if (!from)
        return;
    u64 t = cz_time_us();
    web_prof_at(WEB_AT_COPY);
    size_t n = (size_t)c->page_w * (size_t)c->h;
    u32 *to = c->rgba;
    u32 step = ((u32)c->w << 16) / (u32)c->page_w;
    for (int y = 0; y < c->h; y++, from += c->w) {
        u16 line[CZ_LCD_WIDTH];  /* the target is not in the cache: pixel by pixel it takes several times as long */
        u32 px[CZ_LCD_WIDTH + 1];
        memcpy(line, from, (size_t)c->w * 2);
        for (int x = 0; x < c->w; x++) {
            u32 p = line[x], r = p >> 11, g = p >> 5 & 63, b = p & 31;
            px[x] = 0xff000000u | (b << 3 | b >> 2) << 16 | (g << 2 | g >> 4) << 8 | (r << 3 | r >> 2);
        }
        if (c->page_w == c->w) {
            memcpy(to, px, (size_t)c->w * 4);
            to += c->w;
            continue;
        }
        px[c->w] = px[c->w - 1];
        for (u32 x = 0, at = (step - 0x10000) / 2; x < (u32)c->page_w; x++, at += step) {
            u32 a = px[at >> 16], b = px[(at >> 16) + 1], k = at >> 8 & 255;
            *to++ = 0xff000000u | (((a & 0xff00ff) * (256 - k) + (b & 0xff00ff) * k) >> 8 & 0xff00ff) |
                    (((a & 0xff00) * (256 - k) + (b & 0xff00) * k) >> 8 & 0xff00);
        }
    }
    char at[64];
    int l = snprintf(at, sizeof at, "%d %d 0 0 %d %d 0 0", c->page_w, c->h, c->page_w, c->h);
    web_reply_t out;
    web_prof_at(WEB_AT_PUT);
    web_js_host(WEB_DOM_PUT, (i32[]){node, 0, 0}, (const char *)c->rgba, n * 4, at, (size_t)l, &out);
    c->show_us += cz_time_us() - t;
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
        return i < CONTEXTS ? 0 : -1;
    if (i == CONTEXTS || a[0] < 0 || a[1] <= 0 || a[0] > CZ_LCD_WIDTH || a[1] > CZ_LCD_HEIGHT || more[0] <= 0 || more[1] <= 0)
        return -1;
    context_t *c = &G.c[i];
    memset(c, 0, sizeof *c);
    c->page_w = a[0];
    c->rgba = cz_malloc((size_t)a[0] * (size_t)a[1] * 4);
    c->w = (a[0] + WIDE - 1) / WIDE * WIDE, c->h = a[1];
    c->gl = c->rgba ? cz_gl_create(c->w, c->h) : NULL;
    if (!c->gl) {
        cz_free(c->rgba);
        c->rgba = NULL;
        return -1;
    }
    cz_gl_set_limits(c->gl, PAYLOAD, OBJECTS);
    cz_gl_buffers_only(c->gl);
    c->cw = more[0], c->ch = more[1];
    c->keep = a[2] != 0;
    c->viewport[2] = c->box[2] = c->cw;
    c->viewport[3] = c->box[3] = c->ch;
    c->depth = 1;
    c->depth_mask = true;
    c->mask[0] = c->mask[1] = c->mask[2] = c->mask[3] = true;
    c->stencil_mask = ~0u;
    c->align = 4;
    /* The C API starts as a desktop GL for sketches. */
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDepthFunc(GL_LESS);
    clear_all(c);
    return i;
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
    i32 v[8];
    out->number = 0;
    cz_gl_bind(c->gl);
    web_prof_at(WEB_AT_GL);
    u64 t0 = cz_time_us();
    switch (op) {
    case WEB_GL_RUN: out->number = run(c, s, sn); break;
    case WEB_GL_DATA: numbers(t, tn, v, 8); data(c, a[1], a[2] != 0, s, sn, v); break;
    case WEB_GL_ASK: numbers(t, tn, v, 1); ask(c, a[1], a[2], s, sn, v[0], out); return;
    case WEB_GL_READ: numbers(t, tn, v, 4); read(c, v, out); return;
    case WEB_GL_SHOW:
        if (a[2] > 0) {          /* the canvas has another size now; the target stays and is stretched */
            numbers(t, tn, v, 2);
            c->cw = CZ_MAX(1, v[0]), c->ch = CZ_MAX(1, v[1]);
            place(c, c->viewport, glViewport);
            place(c, c->box, glScissor);
            begin_frame(c, 0);
            clear_all(c);
        }
        show(c, a[1]);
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
    for (int i = 0; i < CONTEXTS; i++) {
        context_t *c = &G.c[i];
        if (!c->gl)
            continue;
        end_frame(c);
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
