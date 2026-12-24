/* OpenGL 1.x for sketches: what programs written for desktop OpenGL expect,
 * with OpenGL's meaning and its initial state.
 *
 * Each call goes one of two ways.  Triangles that TinyGL (gui/tinygl) and the
 * vertex shader can do go straight there ("fast"): unlit, or lit by a
 * directional GL_LIGHT0 without highlights.  Everything else is put together
 * here on the CPU: other lights are computed for every vertex, lines, points
 * and text become quads.  Textures, fog, blending and the alpha test are the
 * fragment shader's work (drivers/vc/v3d_fx_shader.h) either way.
 *
 * All calls that a display list can hold go through op(): it records them or
 * runs them, so a list is a sequence of the same calls with their values. */
#include "natives.h"
#include <cz/mem.h>
#include <cz/kernel.h>
#include <cz/gfx.h>
#include <cz/v3d_tex.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define G (&RUN->gl1)
#define S (G->s)
#define OPS(X) \
    X(BEGIN) X(END) X(VERTEX) X(NORMAL) X(COLOR) X(TEXCOORD) X(EDGE) X(MATERIAL) \
    X(MATRIXMODE) X(IDENTITY) X(PUSH) X(POP) X(TRANSLATE) X(SCALE) X(ROTATE) X(MULT) X(LOAD) X(FRUSTUM) X(ORTHO) \
    X(ENABLE) X(DISABLE) X(LIGHT) X(LIGHTMODEL) X(COLORMATERIAL) X(SHADEMODEL) X(CULL) X(FRONTFACE) X(POLYMODE) X(OFFSET) \
    X(LINEWIDTH) X(POINTSIZE) X(STIPPLE) X(BLEND) X(BLENDEQ) X(ALPHAFUNC) X(DEPTHFUNC) X(DEPTHMASK) X(COLORMASK) \
    X(CLEARCOLOR) X(CLEARDEPTH) X(CLEAR) X(FOG) X(BIND) X(TEXPARAM) X(TEXENV) X(TEXGEN) X(RASTER) X(WINDOWPOS) X(GLYPH) X(MOVE) \
    X(SCISSOR) X(VIEWPORT) X(PUSHATTRIB) X(POPATTRIB) X(CALL)
enum {
#define X(n) DO_##n,
    OPS(X)
#undef X
    DO_COUNT
};
typedef void (*op_fn)(tgl_vm_t *vm, const tgl_cell_t *a);
#define OP(n) static void do_##n(tgl_vm_t *vm, const tgl_cell_t *a)
#define X(n) OP(n);
OPS(X)
#undef X
static const op_fn ops[DO_COUNT] = {
#define X(n) do_##n,
    OPS(X)
#undef X
};

/* ---- display lists ------------------------------------------------------------------ */
#define LIST_BYTES (8u << 20)
static void record(tgl_vm_t *vm, int k, const tgl_cell_t *a, u32 n)
{
    gl1_list_t *l = &G->list[G->recording];
    if (l->n + 1 + n > l->cap) {
        const u32 cap = CZ_MAX(l->cap * 2, 256u);
        u32 *at = G->list_bytes + (cap - l->cap) * 4 > LIST_BYTES ? NULL : cz_realloc(l->at, cap * sizeof(u32));
        if (!at) { tgl_trap(vm, "the display lists are too large"); return; }
        G->list_bytes += (cap - l->cap) * 4;
        l->at = at;
        l->cap = cap;
    }
    l->at[l->n++] = (u32)k | n << 8;
    for (u32 i = 0; i < n; i++) l->at[l->n++] = a[i].u;
}
static inline void op(tgl_vm_t *vm, int k, const tgl_cell_t *a, u32 n)
{
    if (G->recording) {
        record(vm, k, a, n);
        if (!G->also_run || vm->trapped) return;
    }
    ops[k](vm, a);
}
#define FV(...) ((const tgl_cell_t[]){ __VA_ARGS__ })
#define AF(x) { .f = (x) }
#define AI(x) { .i = (x) }
#define CALL_OP(k, ...) op(vm, DO_##k, FV(__VA_ARGS__), sizeof(FV(__VA_ARGS__)) / sizeof(tgl_cell_t))

static void forget_list(gl1_t *g, int n)
{
    g->list_bytes -= g->list[n].cap * 4;
    cz_free(g->list[n].at);
    g->list[n] = (gl1_list_t){ 0 };
}
OP(CALL)
{
    const int n = I(0);
    if (n <= 0 || n >= GL1_LISTS || !G->list[n].n) return;          /* OpenGL ignores it */
    if (G->depth >= 64) { tgl_trap(vm, "display lists call each other too deep"); return; }
    G->depth++;
    const gl1_list_t *l = &G->list[n];
    for (u32 i = 0; i < l->n && !vm->trapped;) {
        const u32 w = l->at[i];
        ops[w & 255](vm, (const tgl_cell_t *)(const void *)&l->at[i + 1]);
        i += 1 + (w >> 8);
        if (!(i & 1023) && vm->poll) vm->poll(vm);
    }
    G->depth--;
}

/* ---- checks ----------------------------------------------------------------------------- */
static bool outside(tgl_vm_t *vm)
{
    if (!RUN->in_begin) return true;
    tgl_trap(vm, "not allowed between glBegin and glEnd");
    return false;
}
/* A state change: allowed here, and the draw states are out of date. */
static bool change(tgl_vm_t *vm) { G->changed = true; return outside(vm); }
/* The same for a matrix. */
static bool moves(tgl_vm_t *vm) { G->moved = true; return outside(vm); }
/* "glFog: use GL_LINEAR, GL_EXP or GL_EXP2 (got 0x1234)" */
static void wrong(tgl_vm_t *vm, const char *what, int got) { tgl_trap(vm, "%s (got %s)", what, tgl_const_name((u32)got)); }
static float clamp01(float v) { return __builtin_fminf(__builtin_fmaxf(v, 0), 1); }

/* ---- matrices ------------------------------------------------------------------------------ */
OP(MATRIXMODE)
{
    if (!outside(vm)) return;
    if (I(0) != GL_MODELVIEW && I(0) != GL_PROJECTION && I(0) != GL_TEXTURE) { wrong(vm, "use GL_MODELVIEW, GL_PROJECTION or GL_TEXTURE", I(0)); return; }
    RUN->matrix = I(0) == GL_PROJECTION ? 1 : I(0) == GL_TEXTURE ? 2 : 0;
    glMatrixMode(I(0));
}
OP(IDENTITY) { if (moves(vm)) glLoadIdentity(); }
OP(PUSH)
{
    if (!outside(vm)) return;
    if (RUN->pushed[RUN->matrix] >= CZ_GL_MATRIX_DEPTH - 1) {
        tgl_trap(vm, "the matrix stack is full (glPushMatrix without glPopMatrix?)");
        return;
    }
    RUN->pushed[RUN->matrix]++;
    glPushMatrix();
}
OP(POP)
{
    if (!moves(vm)) return;
    if (!RUN->pushed[RUN->matrix]) { tgl_trap(vm, "glPopMatrix without glPushMatrix"); return; }
    RUN->pushed[RUN->matrix]--;
    glPopMatrix();
}
OP(TRANSLATE) { if (moves(vm) && tgl_finite(vm, a, 3)) glTranslatef(F(0), F(1), F(2)); }
OP(SCALE)     { if (moves(vm) && tgl_finite(vm, a, 3)) glScalef(F(0), F(1), F(2)); }
OP(ROTATE)    { if (moves(vm) && tgl_finite(vm, a, 4)) glRotatef(-F(0), F(1), F(2), F(3)); }
OP(MULT)      { if (moves(vm) && tgl_finite(vm, a, 16)) glMultMatrixf(&a[0].f); }
OP(LOAD)      { if (moves(vm) && tgl_finite(vm, a, 16)) glLoadMatrixf(&a[0].f); }
OP(FRUSTUM)
{
    if (!moves(vm) || !tgl_finite(vm, a, 6)) return;
    if (F(0) == F(1) || F(2) == F(3) || F(4) <= 0 || F(5) <= F(4)) { tgl_trap(vm, "bad view volume (0 < near < far)"); return; }
    glFrustum(F(0), F(1), F(2), F(3), F(4), F(5));
}
OP(ORTHO)
{
    if (!moves(vm) || !tgl_finite(vm, a, 6)) return;
    if (F(0) == F(1) || F(2) == F(3) || F(4) == F(5)) { tgl_trap(vm, "bad view volume (two sides are equal)"); return; }
    glOrtho(F(0), F(1), F(2), F(3), F(4), F(5));
}
OP(VIEWPORT)
{
    if (!change(vm)) return;
    if (I(2) < 0 || I(3) < 0 || I(2) > 2048 || I(3) > 2048 || abs(I(0)) > 2048 || abs(I(1)) > 2048) { tgl_trap(vm, "bad viewport"); return; }
    for (int i = 0; i < 4; i++) S.view.xywh[i] = I(i);
}
/* From the window's pixels to the screen's, y from the bottom in both. */
static void on_screen(const gl1_t *g, const int v[4], int out[4])
{
    const int x0 = (int)lrintf((float)v[0] * g->scale + g->at[0]), x1 = (int)lrintf((float)(v[0] + v[2]) * g->scale + g->at[0]);
    const int y0 = (int)lrintf((float)v[1] * g->scale + g->at[1]), y1 = (int)lrintf((float)(v[1] + v[3]) * g->scale + g->at[1]);
    out[0] = x0; out[1] = y0; out[2] = x1 - x0; out[3] = y1 - y0;
}
/* The sketch thinks of a w x h window: as large as fits, in the middle. */
void gl1_window(tgl_run_t *r, int w, int h)
{
    gl1_t *g = &r->gl1;
    int *const v = g->s.view.xywh, *const c = g->s.scissor.xywh;
    if (!v[0] && !v[1] && v[2] == g->win[0] && v[3] == g->win[1]) { v[2] = w; v[3] = h; }
    if (!c[0] && !c[1] && c[2] == g->win[0] && c[3] == g->win[1]) { c[2] = w; c[3] = h; }
    g->win[0] = w; g->win[1] = h;
    g->scale = CZ_MIN((float)r->w / (float)w, (float)r->h / (float)h);
    g->at[0] = ((float)r->w - (float)w * g->scale) / 2;
    g->at[1] = ((float)r->h - (float)h * g->scale) / 2;
    g->changed = true;
}
static void m_mul(float *r, const float *a, const float *b)
{
    for (int c = 0; c < 4; c++)
        for (int k = 0; k < 4; k++) {
            float s = 0;
            for (int i = 0; i < 4; i++) s += a[i * 4 + k] * b[c * 4 + i];
            r[c * 4 + k] = s;
        }
}
static void m_apply(const float *m, const float *v, float *r)
{
    for (int i = 0; i < 4; i++) r[i] = m[i] * v[0] + m[4 + i] * v[1] + m[8 + i] * v[2] + m[12 + i] * v[3];
}
static bool unit(float *v)
{
    const float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 1e-9f) || !isfinite(l)) return false;
    for (int i = 0; i < 3; i++) v[i] /= l;
    return true;
}
static float dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void cross(float *r, const float *a, const float *b)
{
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
}

/* ---- capabilities ------------------------------------------------------------------------------ */
static const struct { u16 gl; u32 bit; } caps[] = {
    { 0x0B50, ON_LIGHTING }, { 0x0B57, ON_COLMAT }, { 0x0B71, ON_DEPTH }, { 0x0B44, ON_CULL }, { 0x0BE2, ON_BLEND },
    { 0x0BC0, ON_ALPHA }, { 0x0B60, ON_FOG }, { 0x0DE1, ON_TEX }, { 0x0C11, ON_SCISSOR }, { 0x8037, ON_OFFSET_FILL },
    { 0x2A02, ON_OFFSET_LINE }, { 0x2A01, ON_OFFSET_POINT }, { 0x0C60, ON_GEN_S }, { 0x0C61, ON_GEN_T }, { 0x0B24, ON_STIPPLE },
    { 0x0B10, ON_ROUND },
    /* nothing to do: normals are always normalized, there is no antialiasing */
    { 0x0BA1, 0 }, { 0x803A, 0 }, { 0x0B20, 0 }, { 0x0B41, 0 }, { 0x0BD0, 0 }, { 0x809D, 0 }, { 0x0D80, 0 },
};
/* The bit of a glEnable() value, 0 when it has no effect; false after a trap. */
static bool cap_bit(tgl_vm_t *vm, int c, u32 *bit)
{
    if (c >= 0x4000 && c < 0x4008) { *bit = 1u << (c - 0x4000); return true; }
    for (u32 i = 0; i < CZ_ARRAY_SIZE(caps); i++) if (caps[i].gl == c) { *bit = caps[i].bit; return true; }
    if (c == 0x0B90) tgl_trap(vm, "there is no stencil buffer: use glScissor, or blending for shadows");
    else if (c >= 0x3000 && c < 0x3006) tgl_trap(vm, "there are no extra clip planes: use glScissor or the near and far planes");
    else if (c == 0x0DE0) tgl_trap(vm, "use GL_TEXTURE_2D with a texture of height 1 instead of GL_TEXTURE_1D");
    else if (c == 0x0C62 || c == 0x0C63) tgl_trap(vm, "glTexGen works for GL_S and GL_T only");
    else wrong(vm, "this cannot be enabled here", c);
    return false;
}
/* glColor sets the material while GL_COLOR_MATERIAL is on. */
static void track(gl1_state_t *s)
{
    if (!(s->on & ON_COLMAT)) return;
    const float *const c = s->cur.color;
    if (s->light.track == 3 && s->light.track_face == 3) {      /* as good as always */
        gl1_mat_t *const m = s->light.m;
        memcpy(m[0].amb, c, 16); memcpy(m[0].diff, c, 16);
        memcpy(m[1].amb, c, 16); memcpy(m[1].diff, c, 16);
        return;
    }
    for (int k = 0; k < 2; k++) {
        if (!(s->light.track_face & 1 << k)) continue;
        gl1_mat_t *m = &s->light.m[k];
        if (s->light.track & 1) memcpy(m->amb, s->cur.color, 16);
        if (s->light.track & 2) memcpy(m->diff, s->cur.color, 16);
        if (s->light.track & 4) memcpy(m->spec, s->cur.color, 16);
        if (s->light.track & 8) memcpy(m->emis, s->cur.color, 16);
    }
}
OP(ENABLE)  { u32 b; if (change(vm) && cap_bit(vm, I(0), &b)) { S.on |= b; track(&S); } }
OP(DISABLE) { u32 b; if (change(vm) && cap_bit(vm, I(0), &b)) { track(&S); S.on &= ~b; } }

/* ---- lights and materials --------------------------------------------------------------------------- */
enum { AMBIENT = 0x1200, DIFFUSE, SPECULAR, POSITION, SPOT_DIRECTION, SPOT_EXPONENT, SPOT_CUTOFF, ATT0, ATT1, ATT2,
       EMISSION = 0x1600, SHININESS, AMBIENT_AND_DIFFUSE };
OP(LIGHT)
{
    const int n = I(0) - GL_LIGHT0;
    if (!change(vm)) return;
    if (n < 0 || n > 7) { wrong(vm, "the lights are GL_LIGHT0 to GL_LIGHT7", I(0)); return; }
    if (!tgl_finite(vm, a + 2, 4)) return;
    gl1_light_t *l = &S.light.l[n];
    const float *v = &a[2].f, *mv = cz_gl_matrix(RUN->gl, 0);
    switch (I(1)) {
    case AMBIENT: memcpy(l->amb, v, 16); break;
    case DIFFUSE: memcpy(l->diff, v, 16); break;
    case SPECULAR: memcpy(l->spec, v, 16); break;
    case POSITION:
        if (v[3] == 0 && v[0] == 0 && v[1] == 0 && v[2] == 0) { tgl_trap(vm, "the light has no direction"); return; }
        m_apply(mv, v, l->pos);
        break;
    case SPOT_DIRECTION: for (int i = 0; i < 3; i++) l->dir[i] = mv[i] * v[0] + mv[4 + i] * v[1] + mv[8 + i] * v[2]; break;
    case SPOT_EXPONENT: l->exp = CZ_CLAMP(v[0], 0.f, 128.f); break;
    case SPOT_CUTOFF:
        if (v[0] != 180 && !(v[0] >= 0 && v[0] <= 90)) { tgl_trap(vm, "GL_SPOT_CUTOFF is 0 to 90, or 180"); return; }
        l->cut = v[0];
        break;
    case ATT0: case ATT1: case ATT2: l->att[I(1) - ATT0] = CZ_MAX(v[0], 0.f); break;
    default: wrong(vm, "glLight does not know this name", I(1));
    }
}
static int faces(tgl_vm_t *vm, int f)       /* bit 0 front, bit 1 back; 0 after a trap */
{
    if (f == 0x0404) return 1;
    if (f == 0x0405) return 2;
    if (f == 0x0408) return 3;
    wrong(vm, "use GL_FRONT, GL_BACK or GL_FRONT_AND_BACK", f);
    return 0;
}
static void leave_fast(tgl_vm_t *vm);
static void begin(tgl_vm_t *vm);
OP(MATERIAL)
{
    if (!tgl_finite(vm, a + 2, 4)) return;
    const int f = faces(vm, I(0));
    if (!f) return;
    const bool again = RUN->in_begin && G->fast;
    if (again) leave_fast(vm);          /* what was begun keeps the old one   */
    for (int k = 0; k < 2; k++) {
        if (!(f & 1 << k)) continue;
        gl1_mat_t *m = &S.light.m[k];
        switch (I(1)) {
        case AMBIENT: memcpy(m->amb, &a[2], 16); break;
        case AMBIENT_AND_DIFFUSE: memcpy(m->amb, &a[2], 16);    /* fall through */
        case DIFFUSE: memcpy(m->diff, &a[2], 16); break;
        case SPECULAR: memcpy(m->spec, &a[2], 16); break;
        case EMISSION: memcpy(m->emis, &a[2], 16); break;
        case SHININESS:
            if (!(F(2) >= 0 && F(2) <= 128)) { tgl_trap(vm, "GL_SHININESS is 0 to 128"); return; }
            m->shine = F(2);
            break;
        default: wrong(vm, "glMaterial does not know this name", I(1)); return;
        }
    }
    track(&S);
    G->changed = true;
    if (again && !G->n) begin(vm);      /* between two triangles: fast again  */
}
OP(COLORMATERIAL)
{
    if (!change(vm)) return;
    const int f = faces(vm, I(0));
    if (!f) return;
    track(&S);
    switch (I(1)) {
    case AMBIENT: S.light.track = 1; break;
    case DIFFUSE: S.light.track = 2; break;
    case AMBIENT_AND_DIFFUSE: S.light.track = 3; break;
    case SPECULAR: S.light.track = 4; break;
    case EMISSION: S.light.track = 8; break;
    default: wrong(vm, "glColorMaterial does not know this name", I(1)); return;
    }
    S.light.track_face = f;
    track(&S);
}
OP(LIGHTMODEL)
{
    if (!change(vm) || !tgl_finite(vm, a + 1, 4)) return;
    if (I(0) == 0x0B53) memcpy(S.light.ambient, &a[1], 16);
    else if (I(0) == 0x0B51) S.light.local = F(1) != 0;
    else if (I(0) == 0x0B52) S.light.two_side = F(1) != 0;
    else if (I(0) != 0x81F8) wrong(vm, "glLightModel does not know this name", I(0));
}
/* OpenGL's lighting equation for one vertex, in eye space. */
static void shine(const gl1_t *g, const float *e, const float *normal, int side, float *out)
{
    const gl1_mat_t *m = &g->s.light.m[side];
    float n[3] = { normal[0], normal[1], normal[2] }, sum[3];
    if (side) for (int i = 0; i < 3; i++) n[i] = -n[i];
    for (int i = 0; i < 3; i++) sum[i] = m->emis[i] + m->amb[i] * g->s.light.ambient[i];
    for (u32 on = g->s.on & ON_LIGHTS; on; on &= on - 1) {
        const gl1_light_t *l = &g->s.light.l[__builtin_ctz(on)];
        float to[3] = { l->pos[0], l->pos[1], l->pos[2] }, much = 1;
        if (l->pos[3] != 0) {
            for (int i = 0; i < 3; i++) to[i] = to[i] / l->pos[3] - e[i];
            const float d = sqrtf(dot(to, to)), att = l->att[0] + d * (l->att[1] + d * l->att[2]);
            much = att > 0 ? 1 / att : 1;
        }
        if (!unit(to)) to[2] = 1;
        if (l->cut != 180) {
            float axis[3] = { l->dir[0], l->dir[1], l->dir[2] };
            unit(axis);
            const float c = -dot(to, axis);
            if (c < cosf(l->cut * (3.14159265f / 180))) continue;
            much *= powf(CZ_MAX(c, 0.f), l->exp);
        }
        const float d = dot(n, to);
        float spec = 0;
        if (d > 0) {
            float h[3] = { 0, 0, 1 };
            if (g->s.light.local) { for (int i = 0; i < 3; i++) h[i] = -e[i]; unit(h); }
            for (int i = 0; i < 3; i++) h[i] += to[i];
            const float k = unit(h) ? dot(n, h) : 0;
            spec = k > 0 ? powf(k, m->shine) : m->shine == 0;
        }
        for (int i = 0; i < 3; i++) sum[i] += much * (l->amb[i] * m->amb[i] + CZ_MAX(d, 0.f) * l->diff[i] * m->diff[i] + spec * l->spec[i] * m->spec[i]);
    }
    for (int i = 0; i < 3; i++) out[i] = clamp01(sum[i]);
    out[3] = clamp01(m->diff[3]);
}

/* ---- other state ----------------------------------------------------------------------------------------- */
OP(SHADEMODEL)
{
    if (!change(vm)) return;
    if (I(0) != 0x1D00 && I(0) != 0x1D01) { wrong(vm, "use GL_SMOOTH or GL_FLAT", I(0)); return; }
    S.light.flat = I(0) == 0x1D00;
}
OP(CULL)      { if (change(vm)) { const int f = faces(vm, I(0)); if (f) S.poly.cull = f; } }
OP(FRONTFACE)
{
    if (!change(vm)) return;
    if (I(0) != 0x0900 && I(0) != 0x0901) { wrong(vm, "use GL_CCW or GL_CW", I(0)); return; }
    S.poly.front = I(0);
}
OP(POLYMODE)
{
    if (!change(vm)) return;
    const int f = faces(vm, I(0));
    if (I(1) < 0x1B00 || I(1) > 0x1B02) { wrong(vm, "use GL_FILL, GL_LINE or GL_POINT", I(1)); return; }
    for (int k = 0; k < 2; k++) if (f & 1 << k) S.poly.mode[k] = I(1);
}
OP(OFFSET)    { if (change(vm) && tgl_finite(vm, a, 2)) { S.poly.offs[0] = F(0); S.poly.offs[1] = F(1); } }
OP(LINEWIDTH)
{
    if (!change(vm)) return;
    if (!(F(0) > 0)) { tgl_trap(vm, "the width must be above 0"); return; }
    S.line.width = CZ_CLAMP(floorf(F(0) + .5f), 1.f, 64.f);
}
OP(POINTSIZE)
{
    if (!change(vm)) return;
    if (!(F(0) > 0)) { tgl_trap(vm, "the size must be above 0"); return; }
    S.point.size = CZ_CLAMP(floorf(F(0) + .5f), 1.f, 64.f);
}
OP(STIPPLE)   { if (change(vm)) { S.line.factor = (u32)CZ_CLAMP(I(0), 1, 256); S.line.pattern = a[1].u & 0xffffu; } }
static int blend_factor(tgl_vm_t *vm, int f, bool src)
{
    static const u8 rest[] = { CZ_V3D_BLEND_SRC_COLOR, CZ_V3D_BLEND_INV_SRC_COLOR, CZ_V3D_BLEND_SRC_ALPHA, CZ_V3D_BLEND_INV_SRC_ALPHA,
                               CZ_V3D_BLEND_DST_ALPHA, CZ_V3D_BLEND_INV_DST_ALPHA, CZ_V3D_BLEND_DST_COLOR, CZ_V3D_BLEND_INV_DST_COLOR, CZ_V3D_BLEND_SRC_ALPHA_SATURATE };
    if (f == 0 || f == 1) return f;
    if (f >= 0x0300 && f <= 0x0308 && (src || f != 0x0308)) return rest[f - 0x0300];
    wrong(vm, "glBlendFunc does not know this factor", f);
    return 0;
}
OP(BLEND)     { if (change(vm)) { S.color.src = blend_factor(vm, I(0), true); S.color.dst = blend_factor(vm, I(1), false); } }
OP(BLENDEQ)
{
    if (!change(vm)) return;
    switch (I(0)) {
    case 0x8006: S.color.eq = CZ_V3D_FX_EQ_ADD; break;
    case 0x8007: S.color.eq = CZ_V3D_FX_EQ_MIN; break;
    case 0x8008: S.color.eq = CZ_V3D_FX_EQ_MAX; break;
    case 0x800A: S.color.eq = CZ_V3D_FX_EQ_SUB; break;
    case 0x800B: S.color.eq = CZ_V3D_FX_EQ_REVSUB; break;
    default: wrong(vm, "glBlendEquation does not know this", I(0));
    }
}
static bool compare(tgl_vm_t *vm, int f)
{
    if (f >= 0x0200 && f <= 0x0207) return true;
    wrong(vm, "use GL_LESS, GL_LEQUAL, GL_EQUAL, GL_GREATER, GL_GEQUAL, GL_NOTEQUAL, GL_ALWAYS or GL_NEVER", f);
    return false;
}
OP(ALPHAFUNC) { if (change(vm) && compare(vm, I(0))) { S.color.alpha = I(0) & 7; S.color.ref = clamp01(F(1)); } }
OP(DEPTHFUNC) { if (change(vm) && compare(vm, I(0))) S.depth.func = I(0) & 7; }
OP(DEPTHMASK) { if (change(vm)) S.depth.mask = I(0) != 0; }
OP(COLORMASK) { if (change(vm)) { S.color.mask = 0; for (int i = 0; i < 4; i++) if (!I(i)) S.color.mask |= 1u << i; } }
OP(CLEARCOLOR) { if (outside(vm) && tgl_finite(vm, a, 4)) for (int i = 0; i < 4; i++) S.color.clear[i] = clamp01(F(i)); }
OP(CLEARDEPTH) { if (outside(vm)) S.depth.clear = clamp01(F(0)); }
OP(SCISSOR)
{
    if (!change(vm)) return;
    if (I(2) < 0 || I(3) < 0) { tgl_trap(vm, "bad size"); return; }
    for (int i = 0; i < 4; i++) S.scissor.xywh[i] = CZ_CLAMP(I(i), -4096, 4096);
}
OP(FOG)
{
    if (!change(vm) || !tgl_finite(vm, a + 1, 4)) return;
    switch (I(0)) {
    case 0x0B62: S.fog.density = CZ_MAX(F(1), 0.f); break;
    case 0x0B63: S.fog.start = F(1); break;
    case 0x0B64: S.fog.end = F(1); break;
    case 0x0B65:
        if (F(1) != 0x2601 && F(1) != 0x0800 && F(1) != 0x0801) { wrong(vm, "use GL_LINEAR, GL_EXP or GL_EXP2", (int)F(1)); return; }
        S.fog.mode = (int)F(1);
        break;
    case 0x0B66: for (int i = 0; i < 4; i++) S.fog.color[i] = clamp01(F(1 + i)); break;
    case 0x8450: break;
    default: wrong(vm, "glFog does not know this name", I(0));
    }
}

/* ---- textures: state ------------------------------------------------------------------------------------- */
static bool tex_target(tgl_vm_t *vm, int t)
{
    if (t == 0x0DE1) return true;
    tgl_trap(vm, "only GL_TEXTURE_2D textures");
    return false;
}
OP(BIND)
{
    if (!change(vm) || !tex_target(vm, I(0))) return;
    if (I(1) < 0 || I(1) >= GL1_TEXTURES) { tgl_trap(vm, "texture names go up to %d: get them from glGenTextures", GL1_TEXTURES - 1); return; }
    S.tex.bound = I(1);
    G->tex[I(1)].named = true;
}
OP(TEXPARAM)
{
    if (!change(vm) || !tex_target(vm, I(0))) return;
    gl1_tex_t *t = &G->tex[S.tex.bound];
    const int v = (int)F(2);
    switch (I(1)) {
    case 0x2800:
        if (v != 0x2600 && v != 0x2601) { wrong(vm, "GL_TEXTURE_MAG_FILTER is GL_NEAREST or GL_LINEAR", v); return; }
        t->mag = v;
        break;
    case 0x2801:
        if (v != 0x2600 && v != 0x2601 && (v < 0x2700 || v > 0x2703)) { wrong(vm, "GL_TEXTURE_MIN_FILTER is GL_NEAREST, GL_LINEAR or one of the four with MIPMAP", v); return; }
        t->min = v;
        break;
    case 0x2802: case 0x2803:
        if (v != 0x2900 && v != 0x2901 && v != 0x812F && v != 0x8370) { wrong(vm, "the wrap modes are GL_REPEAT, GL_CLAMP, GL_CLAMP_TO_EDGE and GL_MIRRORED_REPEAT", v); return; }
        t->wrap[I(1) - 0x2802] = v == 0x2901 ? CZ_V3D_TEX_REPEAT : v == 0x8370 ? CZ_V3D_TEX_MIRROR : CZ_V3D_TEX_CLAMP;
        break;
    case 0x8191: t->make = v != 0; break;
    case 0x8066: case 0x84FE: case 0x813A: case 0x813B: case 0x813C: case 0x813D: case 0x8501: break;    /* priorities, levels, anisotropy */
    default: wrong(vm, "glTexParameter does not know this name", I(1));
    }
}
OP(TEXENV)
{
    if (!change(vm) || !tgl_finite(vm, a + 2, 4)) return;
    if (I(0) != 0x2300) { wrong(vm, "use GL_TEXTURE_ENV", I(0)); return; }
    if (I(1) == 0x2201) { for (int i = 0; i < 4; i++) S.tex.env_color[i] = clamp01(F(2 + i)); return; }
    if (I(1) != 0x2200) { wrong(vm, "glTexEnv knows GL_TEXTURE_ENV_MODE and GL_TEXTURE_ENV_COLOR", I(1)); return; }
    switch ((int)F(2)) {
    case 0x2100: S.tex.env = CZ_V3D_FX_ENV_MODULATE; break;
    case 0x2101: S.tex.env = CZ_V3D_FX_ENV_DECAL; break;
    case 0x1E01: S.tex.env = CZ_V3D_FX_ENV_REPLACE; break;
    case 0x0BE2: S.tex.env = CZ_V3D_FX_ENV_BLEND; break;
    case 0x0104: S.tex.env = CZ_V3D_FX_ENV_ADD; break;
    default: wrong(vm, "use GL_MODULATE, GL_REPLACE, GL_DECAL, GL_BLEND or GL_ADD", (int)F(2));
    }
}
OP(TEXGEN)
{
    if (!change(vm) || !tgl_finite(vm, a + 2, 4)) return;
    const int k = I(0) - 0x2000;
    if (k != 0 && k != 1) { tgl_trap(vm, "glTexGen works for GL_S and GL_T only"); return; }
    if (I(1) == 0x2500) {
        const int v = (int)F(2);
        if (v != 0x2400 && v != 0x2401 && v != 0x2402) { wrong(vm, "use GL_OBJECT_LINEAR, GL_EYE_LINEAR or GL_SPHERE_MAP", v); return; }
        S.tex.gen[k] = v;
    } else if (I(1) == 0x2501) memcpy(S.tex.plane[k][0], &a[2], 16);
    else if (I(1) == 0x2502) {          /* times the inverse of the modelview  */
        const float *m = cz_gl_matrix(RUN->gl, 0), *p = &a[2].f;
        float inv[9], len = 0;
        /* rotation, translation and scales: the inverse's rows are the columns over their squared length */
        for (int c = 0; c < 3; c++) {
            len = dot(m + 4 * c, m + 4 * c);
            for (int r = 0; r < 3; r++) inv[c * 3 + r] = len > 0 ? m[4 * c + r] / len : 0;
        }
        float *q = S.tex.plane[k][1];
        for (int r = 0; r < 3; r++) q[r] = p[0] * inv[r] + p[1] * inv[3 + r] + p[2] * inv[6 + r];
        q[3] = p[3] - (q[0] * m[12] + q[1] * m[13] + q[2] * m[14]);
    } else wrong(vm, "glTexGen does not know this name", I(1));
}

/* ---- the attribute stack ----------------------------------------------------------------------------------- */
OP(PUSHATTRIB)
{
    if (!outside(vm)) return;
    if (G->nstack >= GL1_ATTRIBS) { tgl_trap(vm, "the attribute stack is full (glPushAttrib without glPopAttrib?)"); return; }
    G->stack[G->nstack].mask = a[0].u;
    G->stack[G->nstack++].s = S;
}
OP(POPATTRIB)
{
    if (!change(vm)) return;
    if (!G->nstack) { tgl_trap(vm, "glPopAttrib without glPushAttrib"); return; }
    const u32 m = G->stack[--G->nstack].mask;
    const gl1_state_t *o = &G->stack[G->nstack].s;
    u32 on = 0;
    if (m & 0x1) S.cur = o->cur;
    if (m & 0x2) { S.point = o->point; on |= ON_ROUND; }
    if (m & 0x4) { S.line = o->line; on |= ON_STIPPLE; }
    if (m & 0x8) { S.poly = o->poly; on |= ON_CULL | ON_OFFSET_FILL | ON_OFFSET_LINE | ON_OFFSET_POINT; }
    if (m & 0x40) { S.light = o->light; on |= ON_LIGHTING | ON_COLMAT | ON_LIGHTS; }
    if (m & 0x80) { S.fog = o->fog; on |= ON_FOG; }
    if (m & 0x100) { S.depth = o->depth; on |= ON_DEPTH; }
    if (m & 0x2000) on = ~0u;
    if (m & 0x4000) { S.color = o->color; on |= ON_BLEND | ON_ALPHA; }
    if (m & 0x40000) { S.tex = o->tex; on |= ON_TEX | ON_GEN_S | ON_GEN_T; }
    if (m & 0x80000) { S.scissor = o->scissor; on |= ON_SCISSOR; }
    S.on = (S.on & ~on) | (o->on & on);
    if (m & 0x800) do_VIEWPORT(vm, FV(AI(o->view.xywh[0]), AI(o->view.xywh[1]), AI(o->view.xywh[2]), AI(o->view.xywh[3])));
}

/* ---- from the state to draws --------------------------------------------------------------------------------- */
static const float IDENTITY[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
static void window_clip(const tgl_run_t *r, bool view, i16 out[4])
{
    const gl1_state_t *s = &r->gl1.s;
    int x0 = 0, y0 = 0, x1 = r->w, y1 = r->h;       /* y from the bottom       */
    int box[2][4];
    on_screen(&r->gl1, s->scissor.xywh, box[0]);
    on_screen(&r->gl1, s->view.xywh, box[1]);
    for (int k = 0; k < 2; k++) {
        if (!(k ? view : (s->on & ON_SCISSOR) != 0)) continue;
        x0 = CZ_MAX(x0, box[k][0]); y0 = CZ_MAX(y0, box[k][1]);
        x1 = CZ_MIN(x1, box[k][0] + box[k][2]); y1 = CZ_MIN(y1, box[k][1] + box[k][3]);
    }
    x1 = CZ_MAX(x1, x0); y1 = CZ_MAX(y1, y0);
    out[0] = (i16)x0; out[1] = (i16)(r->h - y1); out[2] = (i16)(x1 - x0); out[3] = (i16)(y1 - y0);
}
static u32 tex_mode(const gl1_tex_t *t)
{
    /* no smaller levels: OpenGL would switch the texture off */
    static const u8 mip[4] = { CZ_V3D_TEX_NEAREST_MIP_NEAREST, CZ_V3D_TEX_LINEAR_MIP_NEAREST, CZ_V3D_TEX_NEAREST_MIP_LINEAR, CZ_V3D_TEX_LINEAR_MIP_LINEAR };
    const u32 min = t->min == 0x2600 ? CZ_V3D_TEX_NEAREST : t->min == 0x2601 ? CZ_V3D_TEX_LINEAR
                  : t->built ? mip[t->min - 0x2700] : CZ_V3D_TEX_LINEAR;
    return CZ_V3D_TEX_MODE(t->wrap[0], t->wrap[1], min, t->mag == 0x2600);
}
/* The state of triangles (view) or of what is already in window space. */
static void build_draw(tgl_run_t *r, cz_v3d_gl_draw_t *d, bool view)
{
    gl1_t *g = &r->gl1;
    const gl1_state_t *s = &g->s;
    const gl1_tex_t *t = &g->tex[s->tex.bound];
    memset(d, 0, sizeof(*d));
    d->mode = CZ_V3D_PRIM_TRIANGLES;
    d->depth_test = s->on & ON_DEPTH;
    memcpy(d->mvp, view ? g->mvp : IDENTITY, sizeof(d->mvp));
    int box[4];
    on_screen(g, s->view.xywh, box);
    d->vp[0] = (float)box[0];
    d->vp[1] = (float)(r->h - box[1] - box[3]);
    d->vp[2] = (float)CZ_MAX(box[2], 1);
    d->vp[3] = (float)CZ_MAX(box[3], 1);
    u32 key = s->color.mask << 23, faces = 3;
    if (g->textured) {
        const u32 env = s->tex.env == CZ_V3D_FX_ENV_DECAL && !(t->base & 2) ? CZ_V3D_FX_ENV_REPLACE : (u32)s->tex.env;
        key |= CZ_V3D_FX_TEX | (t->base & 1 ? CZ_V3D_FX_TEX_RGB : 0) | (t->base & 2 ? CZ_V3D_FX_TEX_A : 0) | env << 3;
    }
    if ((s->on & ON_FOG) && !g->cpu_fog && view) key |= (s->fog.mode == 0x2601 ? 1u : s->fog.mode == 0x0800 ? 2u : 3u) << 6;
    if ((s->on & ON_ALPHA) && s->color.alpha != 7) {
        static const u8 f[8] = { 0, CZ_V3D_FX_ALPHA_LESS, CZ_V3D_FX_ALPHA_EQUAL, CZ_V3D_FX_ALPHA_LEQUAL, CZ_V3D_FX_ALPHA_GREATER, CZ_V3D_FX_ALPHA_NOTEQUAL, CZ_V3D_FX_ALPHA_GEQUAL, 0 };
        key |= (u32)f[s->color.alpha] << 8;
    }
    if ((s->on & ON_BLEND) && !(s->color.src == CZ_V3D_BLEND_ONE && s->color.dst == CZ_V3D_BLEND_ZERO && s->color.eq == CZ_V3D_FX_EQ_ADD))
        key |= CZ_V3D_FX_BLEND | (u32)s->color.src << 12 | (u32)s->color.dst << 16 | (u32)s->color.eq << 20;
    if (view && (s->on & ON_CULL)) faces = (s->poly.cull == 2) == (s->poly.front == 0x0901) ? 1 : 2;
    const bool offset = s->on & (view ? ON_OFFSET_FILL : ON_OFFSET_LINE);
    const int func = s->on & ON_DEPTH ? s->depth.func : 7;
    const bool write = (s->on & ON_DEPTH) && s->depth.mask;
    if (!key && !offset && !(s->on & ON_SCISSOR) && faces != 2 &&
        (!(s->on & ON_DEPTH) || (write && (func == 1 || func == 3)))) {
        d->cull_back = faces == 1;
        d->how = func == 1 ? CZ_V3D_HOW_LESS : 0;
        return;
    }
    d->how = CZ_V3D_HOW_FX;
    d->fx.shader = key;
    d->fx.zfunc = (u8)func;
    d->fx.zwrite = write;
    d->fx.faces = (u8)faces;
    window_clip(r, view, d->fx.clip);
    if (offset) { d->fx.offset = 1; memcpy(d->fx.offs, s->poly.offs, sizeof(d->fx.offs)); }
    if (g->textured) {
        d->fx.tex = (u32)t->hw;
        d->fx.tex_mode = tex_mode(t);
        if (CZ_V3D_FX_ENV(key) == CZ_V3D_FX_ENV_BLEND) memcpy(d->fx.env, s->tex.env_color, sizeof(d->fx.env));
    }
    if (CZ_V3D_FX_ALPHA(key)) d->fx.alpha_ref = s->color.ref;
    if (CZ_V3D_FX_FOG(key)) {
        memcpy(d->fx.fog_rgb, s->fog.color, sizeof(d->fx.fog_rgb));
        const float w = s->fog.end - s->fog.start;
        if (CZ_V3D_FX_FOG(key) == CZ_V3D_FX_FOG_LINEAR) {
            const float k = w != 0 ? 1 / w : 1e6f;
            d->fx.fog[0] = k;
            d->fx.fog[1] = s->fog.end * k;
        } else d->fx.fog[0] = CZ_V3D_FX_FOG(key) == CZ_V3D_FX_FOG_EXP ? -s->fog.density * 1.44269504f : s->fog.density * 1.20112241f;
    }
}

/* Everything that follows from the state, before the first vertex. */
static void prepare(tgl_vm_t *vm)
{
    tgl_run_t *r = RUN;
    gl1_t *g = &r->gl1;
    const gl1_state_t *s = &g->s;
    const float *mv = cz_gl_matrix(r->gl, 0), *pj = cz_gl_matrix(r->gl, 1);
    memcpy(g->mv, mv, sizeof(g->mv));
    m_mul(g->mvp, pj, mv);
    g->lit = s->on & ON_LIGHTING;
    g->textured = (s->on & ON_TEX) && g->tex[s->tex.bound].hw;
    g->gen = s->on & (ON_GEN_S | ON_GEN_T);
    if (g->lit || g->gen) cz_gl_normal_matrix(mv, g->nmat);
    /* the pixels' fog goes by W, which is the distance only in this case */
    const bool eye = pj[3] == 0 && pj[7] == 0 && pj[11] == -1 && pj[15] == 0;
    g->cpu_fog = (s->on & ON_FOG) && !eye;
    if (g->cpu_fog && g->textured) { tgl_trap(vm, "fog on textures needs gluPerspective or glFrustum as the projection"); return; }
    g->sides = g->lit && s->light.two_side;
    if (g->textured) g->tex[s->tex.bound].used = true;
    build_draw(r, &g->tri, true);
    build_draw(r, &g->flat, false);
    glViewport((int)g->tri.vp[0], (int)g->tri.vp[1], (int)g->tri.vp[2], (int)g->tri.vp[3]);
    g->changed = g->moved = g->known = false;
}
static inline void ready(tgl_vm_t *vm) { if (G->changed || G->moved) prepare(vm); }

/* Can the vertex shader do it?  Then `t` is the state for TinyGL. */
static bool fast_state(const gl1_t *g, cz_gl_state_t *t, bool *color)
{
    const gl1_state_t *s = &g->s;
    memset(t, 0, sizeof(*t));
    if (g->mode < GL_TRIANGLES || (g->tri.how & CZ_V3D_HOW_FX) || g->cpu_fog || s->light.flat || s->poly.mode[0] != 0x1B02 || s->poly.mode[1] != 0x1B02) return false;
    t->depth_test = g->tri.depth_test;
    t->cull_back = g->tri.cull_back;
    t->less = g->tri.how & CZ_V3D_HOW_LESS;
    *color = true;
    if (!g->lit) return true;
    const gl1_mat_t *m = &s->light.m[0];
    const gl1_light_t *l = &s->light.l[0];
    if (g->sides || (s->on & ON_LIGHTS) != 1 || l->pos[3] != 0 || l->cut != 180) return false;
    for (int i = 0; i < 3; i++) if (m->emis[i] != 0 || m->spec[i] * l->spec[i] != 0) return false;
    const bool tracked = (s->on & ON_COLMAT) && (s->light.track_face & 1);
    if (tracked && s->light.track != 3) return false;
    *color = tracked;
    t->lit = true;
    float d[3] = { l->pos[0], l->pos[1], l->pos[2] };
    unit(d);
    for (int i = 0; i < 3; i++) {
        t->dir[i] = -d[i];
        t->amb[i] = (tracked ? 1 : m->amb[i]) * (l->amb[i] + s->light.ambient[i]);
        t->diff[i] = (tracked ? 1 : m->diff[i]) * l->diff[i];
    }
    return true;
}

/* ---- vertices put together here --------------------------------------------------------------------------------- */
static cz_v3d_gl_vertex_t packed(const float *p, const float *c, const float *st)
{
    return (cz_v3d_gl_vertex_t){ p[0], p[1], p[2], st[0], st[1], c[3], c[0], c[1], c[2] };
}
static void flush(tgl_vm_t *vm)
{
    gl1_t *g = G;
    if (!g->nbatch) return;
    cz_v3d_gl_draw_t d = g->batch_flat ? g->flat : g->tri;
    d.how |= (u8)g->batch_how;
    if (g->batch_strip) d.mode = CZ_V3D_PRIM_TRIANGLE_STRIP;
    else g->nstrip = 0;
    if (!cz_gl_add(RUN->gl, &d, g->batch, g->nbatch, !g->batch_new)) g->nstrip = 0;
    g->nbatch = 0;
    g->batch_new = false;
}
/* One vertex of a strip.  Strips of the same state become one draw, joined by
 * triangles without an area. */
static void strip_vertex(tgl_vm_t *vm, const gl1_vert_t *v)
{
    gl1_t *g = G;
    const cz_v3d_gl_vertex_t p = packed(v->p, v->c[0], v->st);
    if (g->nbatch && (!g->batch_strip || g->nbatch + 4 > GL1_BATCH)) flush(vm);
    g->batch_flat = false;
    g->batch_how = 0;
    if (!g->n++) {
        const bool on = g->nstrip >= 3 && !memcmp(&g->strip_state, &g->tri, sizeof(g->tri));
        if (on) {                       /* an odd number so far: one more     */
            const u32 extra = 2 + (g->nstrip & 1);
            g->batch[g->nbatch] = g->strip_end;
            for (u32 i = 1; i < extra; i++) g->batch[g->nbatch + i] = p;
            g->nbatch += extra;
            g->nstrip += extra;
            cz_gl_joints(RUN->gl, extra + 2);
        } else {
            flush(vm);
            g->batch_new = true;
            g->nstrip = 0;
            g->strip_state = g->tri;
        }
    }
    g->batch_strip = true;
    g->batch[g->nbatch++] = g->strip_end = p;
    g->nstrip++;
}
static cz_v3d_gl_vertex_t *room(tgl_vm_t *vm, bool flat, u32 how, u32 n)
{
    gl1_t *g = G;
    if (g->batch_strip || g->batch_flat != flat || g->batch_how != how || g->nbatch + n > GL1_BATCH) flush(vm);
    g->batch_flat = flat;
    g->batch_how = how;
    g->batch_strip = false;
    cz_v3d_gl_vertex_t *v = &g->batch[g->nbatch];
    g->nbatch += n;
    return v;
}

static float fog_left(const gl1_state_t *s, float z)
{
    z = fabsf(z);
    if (s->fog.mode == 0x2601) return s->fog.end == s->fog.start ? z < s->fog.end : clamp01((s->fog.end - z) / (s->fog.end - s->fog.start));
    const float k = s->fog.density * z;
    return expf(s->fog.mode == 0x0800 ? -k : -k * k);
}
static void fog_in(const gl1_state_t *s, float z, float *c)
{
    const float f = fog_left(s, z);
    for (int i = 0; i < 3; i++) c[i] = f * c[i] + (1 - f) * s->fog.color[i];
}

static void sphere_map(const float *e, const float *n, float st[2])
{
    float u[3] = { e[0], e[1], e[2] };
    unit(u);
    const float k = 2 * dot(n, u), r[3] = { u[0] - k * n[0], u[1] - k * n[1], u[2] - k * n[2] + 1 };
    const float m = 2 * sqrtf(dot(r, r));
    st[0] = m > 0 ? r[0] / m + .5f : .5f;
    st[1] = m > 0 ? r[1] / m + .5f : .5f;
}
/* The current colour, normal and texture coordinates for a place. */
static void shade_vertex(gl1_t *g, tgl_run_t *r, float x, float y, float z, gl1_vert_t *o)
{
    const gl1_state_t *s = &g->s;
    const float p[4] = { x, y, z, 1 };
    float e[4], n[3];
    o->p[0] = x; o->p[1] = y; o->p[2] = z;
    memcpy(o->c[0], s->cur.color, 16);
    const bool eye = g->lit || g->gen || g->cpu_fog;
    if (eye) m_apply(g->mv, p, e);
    if (g->lit || g->gen) {
        const float *m = g->nmat, *c = s->cur.normal;
        for (int i = 0; i < 3; i++) n[i] = m[i] * c[0] + m[3 + i] * c[1] + m[6 + i] * c[2];
        if (!unit(n)) n[2] = 1;
    }
    if (g->lit) {
        shine(g, e, n, 0, o->c[0]);
        if (g->sides) shine(g, e, n, 1, o->c[1]);
    }
    if (g->cpu_fog) { fog_in(s, e[2], o->c[0]); if (g->sides) fog_in(s, e[2], o->c[1]); }
    o->st[0] = o->st[1] = 0;
    if (!g->textured) return;
    float st[4] = { s->cur.st[0], s->cur.st[1], 0, 1 }, sphere[2], out[4];
    if (g->gen) {
        if (s->tex.gen[0] == 0x2402 || s->tex.gen[1] == 0x2402) sphere_map(e, n, sphere);
        for (int k = 0; k < 2; k++) {
            if (!(s->on & (k ? ON_GEN_T : ON_GEN_S))) continue;
            const float *q = s->tex.gen[k] == 0x2401 ? p : e, *w = s->tex.plane[k][s->tex.gen[k] == 0x2401 ? 0 : 1];
            st[k] = s->tex.gen[k] == 0x2402 ? sphere[k] : dot(w, q) + w[3];
        }
    }
    m_apply(cz_gl_matrix(r->gl, 2), st, out);
    const float q = out[3] != 0 ? out[3] : 1;
    o->st[0] = out[0] / q;
    o->st[1] = out[1] / q;
}

/* A rectangle in pixels, y from the top, as two triangles. */
static void rect(tgl_vm_t *vm, u32 how, float x0, float y0, float x1, float y1, float z, const float *c, const float *st)
{
    const float *vp = G->flat.vp;
    x0 = (x0 - vp[0]) / vp[2] * 2 - 1; x1 = (x1 - vp[0]) / vp[2] * 2 - 1;
    y0 = 1 - (y0 - vp[1]) / vp[3] * 2; y1 = 1 - (y1 - vp[1]) / vp[3] * 2;
    const float p[4][3] = { { x0, y0, z }, { x1, y0, z }, { x1, y1, z }, { x0, y1, z } };
    static const u8 k[6] = { 0, 1, 2, 0, 2, 3 };
    cz_v3d_gl_vertex_t *v = room(vm, true, how, 6);
    for (int i = 0; i < 6; i++) v[i] = packed(p[k[i]], c, st);
}

typedef struct { float clip[4], c[4], st[2], eye; } end_t;      /* one end of a line */
static end_t project(const gl1_t *g, const gl1_vert_t *v, int side)
{
    end_t e;
    const float p[4] = { v->p[0], v->p[1], v->p[2], 1 };
    m_apply(g->mvp, p, e.clip);
    memcpy(e.c, v->c[side], 16);
    memcpy(e.st, v->st, 8);
    e.eye = dot((const float[3]){ g->mv[2], g->mv[6], g->mv[10] }, p) + g->mv[14];
    return e;
}
static end_t between(const end_t *a, const end_t *b, float t)
{
    end_t r;
    const float *x = (const float *)a, *y = (const float *)b;
    float *o = (float *)&r;
    for (u32 i = 0; i < sizeof(r) / 4; i++) o[i] = x[i] + (y[i] - x[i]) * t;
    return r;
}
static void point(tgl_vm_t *vm, const gl1_vert_t *v, int side)
{
    gl1_t *g = G;
    end_t e = project(g, v, side);
    const float w = e.clip[3], *vp = g->flat.vp, s = g->s.point.size;
    if (!(w > 0) || fabsf(e.clip[0]) > w || fabsf(e.clip[1]) > w || fabsf(e.clip[2]) > w) return;
    if ((g->s.on & ON_FOG) && !g->cpu_fog) fog_in(&g->s, e.eye, e.c);
    const float x = vp[0] + (e.clip[0] / w + 1) * .5f * vp[2], y = vp[1] + (1 - e.clip[1] / w) * .5f * vp[3], z = e.clip[2] / w;
    if ((g->s.on & ON_ROUND) && s >= 3) {           /* a disc, in rows         */
        const float r = s / 2, top = floorf(y - r + .5f);
        for (int k = 0; k < (int)s; k++) {
            const float dy = top + (float)k + .5f - y, h = r * r - dy * dy;
            if (h > 0) rect(vm, CZ_V3D_HOW_POINTS, x - sqrtf(h), top + (float)k, x + sqrtf(h), top + (float)k + 1, z, e.c, e.st);
        }
        return;
    }
    /* whole pixels, as OpenGL has it: odd sizes around a pixel, even ones around a corner */
    const bool odd = (int)s & 1;
    const float x0 = (odd ? floorf(x) - (s - 1) / 2 : floorf(x + .5f) - s / 2);
    const float y0 = (odd ? floorf(y) - (s - 1) / 2 : ceilf(y - .5f) - s / 2);
    rect(vm, CZ_V3D_HOW_POINTS, x0, y0, x0 + s, y0 + s, z, e.c, e.st);
}
/* To the nearest 1/16 pixel.  The vertex shader cuts what is less towards the
 * centre of the viewport, so the place is a little beyond. */
static float sixteenth(float ndc, float size)
{
    const float u = floorf(ndc * size * 8 + .5f);
    return (u + (u > 0 ? .25f : u < 0 ? -.25f : 0)) / (size * 8);
}
/* A piece of a line in window space.  Its quad is `width` pixels across the
 * axis it runs along less, as OpenGL draws a line. */
static void stroke(tgl_vm_t *vm, const end_t *a, const end_t *b)
{
    gl1_t *g = G;
    const float *vp = g->flat.vp, w = g->s.line.width;
    const float ax = a->clip[0] / a->clip[3], ay = a->clip[1] / a->clip[3], az = a->clip[2] / a->clip[3];
    const float bx = b->clip[0] / b->clip[3], by = b->clip[1] / b->clip[3], bz = b->clip[2] / b->clip[3];
    const bool wide = fabsf(bx - ax) * vp[2] >= fabsf(by - ay) * vp[3];
    const float ox = wide ? 0 : w / vp[2], oy = wide ? w / vp[3] : 0;
    /* A line on the border of two pixels takes the left and the lower one, as
     * Mesa has it, but one along the left or lower edge of the picture stays in it.
     * Its ends too: the chip paints a pixel whose centre is on a right edge, not on a left one. */
    const float ex = .125f / vp[2], ey = .125f / vp[3];
    const float mx = !wide && ax < ex - 1 && bx < ex - 1 ? ex : -ex, my = wide && ay < ey - 1 && by < ey - 1 ? ey : -ey;
    float p[4][3] = { { ax - ox + mx, ay - oy + my, az }, { ax + ox + mx, ay + oy + my, az },
                            { bx + ox + mx, by + oy + my, bz }, { bx - ox + mx, by - oy + my, bz } };
    for (int i = 0; i < 4; i++)
        for (int c = 0; c < 2; c++) p[i][c] = sixteenth(p[i][c], vp[2 + c]);
    static const u8 k[6] = { 0, 1, 2, 0, 2, 3 };
    cz_v3d_gl_vertex_t *v = room(vm, true, CZ_V3D_HOW_LINES, 6);
    for (int i = 0; i < 6; i++) v[i] = packed(p[k[i]], (k[i] == 1 || k[i] == 0 ? a : b)->c, (k[i] == 1 || k[i] == 0 ? a : b)->st);
}
/* Cuts what lies outside the view, then the stipple's gaps and, where the
 * colour changes along a line that runs into the depth, some pieces. */
static void line(tgl_vm_t *vm, const gl1_vert_t *va, const gl1_vert_t *vb, const float *flat, int side)
{
    gl1_t *g = G;
    end_t a = project(g, va, side), b = project(g, vb, side);
    if (flat) { memcpy(a.c, flat, 16); memcpy(b.c, flat, 16); }
    float t0 = 0, t1 = 1;
    for (int k = 0; k < 7; k++) {
        const float sign = k & 1 ? -1 : 1;
        const float da = k < 6 ? a.clip[3] + sign * a.clip[k >> 1] : a.clip[3] - 1e-6f, db = k < 6 ? b.clip[3] + sign * b.clip[k >> 1] : b.clip[3] - 1e-6f;
        if (da < 0 && db < 0) return;
        if (da < 0) t0 = CZ_MAX(t0, da / (da - db));
        if (db < 0) t1 = CZ_MIN(t1, da / (da - db));
    }
    if (!(t0 < t1)) return;
    if (t0 > 0 || t1 < 1) { const end_t x = a, y = b; if (t0 > 0) a = between(&x, &y, t0); if (t1 < 1) b = between(&x, &y, t1); }
    const float wa = a.clip[3], wb = b.clip[3];
    if (!(wa > 0) || !(wb > 0)) return;
    const bool fog = (g->s.on & ON_FOG) && !g->cpu_fog;
    const float ratio = wa > wb ? wa / wb : wb / wa;
    int parts = 1;
    if (ratio > 1.05f && (fog || g->textured || memcmp(a.c, b.c, 16))) parts = CZ_CLAMP((int)(ratio * 4), 2, 16);
    const float *vp = g->flat.vp;
    const float dx = fabsf(b.clip[0] / wb - a.clip[0] / wa) * vp[2] / 2, dy = fabsf(b.clip[1] / wb - a.clip[1] / wa) * vp[3] / 2;
    const float len = CZ_MAX(dx, dy);
    /* the place `u` of the way across the screen, 0 to 1 */
    #define AT(u) between(&a, &b, (u) * wa / (wb + (u) * (wa - wb)))
    if (!(g->s.on & ON_STIPPLE) || g->s.line.pattern == 0xffff) {
        end_t from = a;
        if (fog) fog_in(&g->s, from.eye, from.c);
        for (int i = 1; i <= parts; i++) {
            end_t to = i == parts ? b : AT((float)i / (float)parts);
            if (fog) fog_in(&g->s, to.eye, to.c);
            stroke(vm, &from, &to);
            from = to;
        }
        return;
    }
    const float unit_px = (float)g->s.line.factor;
    float at = 0;
    while (at < len) {
        const float in = floorf((g->dash + at) / unit_px + 1e-4f);
        float end = (in + 1) * unit_px - g->dash;
        const bool on = g->s.line.pattern >> ((u32)in & 15) & 1;
        while (end < len && (g->s.line.pattern >> ((u32)(in + 1 + (end - ((in + 1) * unit_px - g->dash)) / unit_px + .5f) & 15) & 1) == on) end += unit_px;
        if (end <= at) end = at + 1;
        if (on) {
            end_t from = AT(at / len), to = AT(CZ_MIN(end, len) / len);
            if (fog) { fog_in(&g->s, from.eye, from.c); fog_in(&g->s, to.eye, to.c); }
            stroke(vm, &from, &to);
        }
        at = end;
    }
    #undef AT
    g->dash = fmodf(g->dash + len, unit_px * 16);
}

/* A triangle; edges: bit k is the side from corner k to the next; flat: the
 * corner that has the colour. */
static void triangle(tgl_vm_t *vm, const gl1_vert_t *a, const gl1_vert_t *b, const gl1_vert_t *c, u32 edges, const gl1_vert_t *flat)
{
    gl1_t *g = G;
    const gl1_state_t *s = &g->s;
    const gl1_vert_t *v[3] = { a, b, c };
    int side = 0;
    const bool fill = s->poly.mode[0] == 0x1B02 && s->poly.mode[1] == 0x1B02;
    if (g->sides || !fill) {
        float q[3][3];                  /* x y w: right behind the eye too    */
        for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) {
            const int row = k == 2 ? 3 : k;
            q[i][k] = g->mvp[row] * v[i]->p[0] + g->mvp[4 + row] * v[i]->p[1] + g->mvp[8 + row] * v[i]->p[2] + g->mvp[12 + row];
        }
        float n[3];
        cross(n, q[1], q[2]);
        const bool front = (dot(q[0], n) > 0) == (s->poly.front == 0x0901);
        side = !front;
        g->poly_side = side;
        if (!fill && (s->on & ON_CULL) && (s->poly.cull & (front ? 1 : 2))) { g->poly_side = -1; return; }
    }
    const int mode = s->poly.mode[side], c_at = g->sides ? side : 0;
    if (mode == 0x1B01) {
        for (int i = 0; i < 3; i++) if (edges & 1u << i) line(vm, v[i], v[(i + 1) % 3], s->light.flat ? flat->c[c_at] : NULL, c_at);
        return;
    }
    if (mode == 0x1B00) {
        for (int i = 0; i < 3; i++) if (edges & 1u << i) point(vm, v[i], c_at);
        return;
    }
    cz_v3d_gl_vertex_t *o = room(vm, false, 0, 3);
    for (int i = 0; i < 3; i++) o[i] = packed(v[i]->p, (s->light.flat ? flat : v[i])->c[c_at], v[i]->st);
}

static void assemble(tgl_vm_t *vm, const gl1_vert_t *nv)
{
    gl1_t *g = G;
    gl1_vert_t *v = g->v;
    const u32 n = g->n++;
    const float *flat = g->s.light.flat ? nv->c[0] : NULL;      /* the last vertex has it */
    switch (g->mode) {
    case 0: point(vm, nv, 0); break;
    case 1:
        if (n & 1) { g->dash = 0; line(vm, &v[0], nv, flat, 0); } else v[0] = *nv;
        break;
    case 2: case 3:
        if (!n) v[2] = *nv; else line(vm, &v[0], nv, flat, 0);
        v[0] = *nv;
        break;
    case GL_TRIANGLES:
        if (n % 3 == 2) triangle(vm, &v[0], &v[1], nv, 7, nv); else v[n % 3] = *nv;
        break;
    case GL_TRIANGLE_STRIP:
        if (n >= 2) { if (n & 1) triangle(vm, &v[1], &v[0], nv, 7, nv); else triangle(vm, &v[0], &v[1], nv, 7, nv); }
        if (n) v[0] = v[1];
        v[1] = *nv;
        if (!n) v[0] = *nv;
        break;
    case GL_TRIANGLE_FAN: case TGL_GL_POLYGON:
        if (n >= 2) {
            const bool fan = g->mode == GL_TRIANGLE_FAN;
            /* the last side of a polygon is drawn at glEnd */
            triangle(vm, &v[0], &v[1], nv, fan ? 7 : n == 2 ? 3 : 2, fan ? nv : &v[0]);
        }
        if (!n) v[0] = *nv;
        v[1] = *nv;
        break;
    case GL_QUADS:
        if (n % 4 == 3) { triangle(vm, &v[0], &v[1], &v[2], 3, nv); triangle(vm, &v[0], &v[2], nv, 6, nv); }
        else v[n % 4] = *nv;
        break;
    default:                            /* quad strip: 0 1 3 2                */
        if (n >= 3 && (n & 1)) { triangle(vm, &v[0], &v[1], nv, 3, nv); triangle(vm, &v[0], nv, &v[2], 6, nv); v[0] = v[2]; v[1] = *nv; }
        else if (n < 2) v[n] = *nv;
        else v[2] = *nv;
        break;
    }
}

/* TinyGL has the state. */
static void begin_fast(tgl_vm_t *vm)
{
    gl1_t *g = G;
    const gl1_state_t *s = &g->s;
    g->nstrip = 0;
    float *const now = g->now = cz_gl_current(RUN->gl);
    for (int i = 0; i < 3; i++) now[3 + i] = g->fast_color ? s->cur.color[i] : 1;
    if (g->fast_lit) glNormal3f(s->cur.normal[0], s->cur.normal[1], s->cur.normal[2]);
    glBegin(g->mode == TGL_GL_POLYGON ? GL_TRIANGLE_FAN : g->mode == TGL_GL_QUAD_STRIP ? GL_TRIANGLE_STRIP : g->mode);
    g->quick = !g->recording;
}
/* The state is known: start the primitive one way or the other. */
static void begin(tgl_vm_t *vm)
{
    gl1_t *g = G;
    const gl1_state_t *s = &g->s;
    g->n = 0;
    if (g->known && !g->changed && g->mode >= GL_TRIANGLES) {
        g->fast = true;
        g->nothing = g->strip = false;
        begin_fast(vm);
        return;
    }
    ready(vm);
    if (vm->trapped) return;
    cz_gl_state_t t;
    g->nothing = (s->color.mask == 15 && !((s->on & ON_DEPTH) && s->depth.mask)) || ((s->on & ON_ALPHA) && s->color.alpha == 0) ||
                 (g->mode >= GL_TRIANGLES && (s->on & ON_CULL) && s->poly.cull == 3);
    g->fast = !g->nothing && fast_state(g, &t, &g->fast_color);
    g->strip = !g->fast && (g->mode == GL_TRIANGLE_STRIP || g->mode == TGL_GL_QUAD_STRIP) && !s->light.flat && !g->sides &&
               s->poly.mode[0] == 0x1B02 && s->poly.mode[1] == 0x1B02;
    if (!g->fast) return;
    g->fast_lit = t.lit;
    g->known = !(s->on & ON_FOG);       /* cpu_fog goes by the projection     */
    cz_gl_set_state(RUN->gl, &t);
    begin_fast(vm);
}
/* The colour that only `now` has. */
static void catch_up(gl1_t *g)
{
    if (!g->quick || !g->fast_color) return;
    float *const c = g->s.cur.color;
    const float *const now = g->now + 3;
    if (now[0] == c[0] && now[1] == c[1] && now[2] == c[2]) return;     /* its alpha is there already */
    c[0] = now[0]; c[1] = now[1]; c[2] = now[2];
    track(&g->s);
}
/* Inside glBegin: go on here with what TinyGL has not finished. */
static void leave_fast(tgl_vm_t *vm)
{
    gl1_t *g = G;
    cz_v3d_gl_vertex_t old[3];
    u32 total;
    catch_up(g);
    g->quick = false;
    ready(vm);
    const u32 k = cz_gl_take_open(RUN->gl, old, &total);
    glEnd();
    g->fast = g->strip = false;
    g->n = 0;
    if (!k) return;
    const bool strip = g->mode == GL_TRIANGLE_STRIP || g->mode == TGL_GL_QUAD_STRIP, fan = g->mode == GL_TRIANGLE_FAN || g->mode == TGL_GL_POLYGON;
    gl1_state_t keep = g->s;
    for (u32 i = 0; i < k; i++) {
        memcpy(g->s.cur.normal, &old[i].nx, 12);
        if (g->fast_color) memcpy(g->s.cur.color, &old[i].r, 12);
        track(&g->s);
        shade_vertex(g, RUN, old[i].x, old[i].y, old[i].z, &g->v[i]);
    }
    g->s = keep;
    g->n = strip || fan ? total : k;
    if (g->mode == TGL_GL_QUAD_STRIP && (total & 1)) {          /* 0 1 done, 2 waits */
        if (total == 1) return;
        g->mode = GL_TRIANGLE_STRIP;
    }
}
OP(BEGIN)
{
    if (RUN->in_begin) { tgl_trap(vm, "glBegin inside glBegin (glEnd is missing)"); return; }
    if (I(0) < 0 || I(0) > TGL_GL_POLYGON) { wrong(vm, "glBegin does not know this mode", I(0)); return; }
    RUN->in_begin = true;
    G->mode = I(0);
    G->dash = 0;
    G->edge = true;
    begin(vm);
}
OP(END)
{
    gl1_t *g = G;
    if (!RUN->in_begin) { tgl_trap(vm, "glEnd without glBegin"); return; }
    RUN->in_begin = false;
    if (g->fast) { catch_up(g); g->quick = false; glEnd(); return; }
    if (g->nothing) return;
    if (g->mode == 2 && g->n > 1) line(vm, &g->v[0], &g->v[2], g->s.light.flat ? g->v[2].c[0] : NULL, 0);
    if (g->mode == TGL_GL_POLYGON && g->n > 2 && (g->s.poly.mode[0] != 0x1B02 || g->s.poly.mode[1] != 0x1B02)) {
        const gl1_vert_t *const v = g->v;
        const int side = g->poly_side, at = g->sides ? side : 0;
        if (side >= 0 && g->s.poly.mode[side] == 0x1B01) line(vm, &v[1], &v[0], g->s.light.flat ? v[0].c[at] : NULL, at);
    }
    flush(vm);
}
static inline void put(tgl_vm_t *vm, float x, float y, float z)
{
    gl1_t *g = G;
    if (g->fast) { glVertex3f(x, y, z); return; }
    if (g->nothing) return;
    ready(vm);        /* glMaterial since the last vertex   */
    gl1_vert_t v;
    shade_vertex(g, RUN, x, y, z, &v);
    if (g->strip) strip_vertex(vm, &v); else assemble(vm, &v);
}
/* These four are also called straight from machine code (natives.h). */
void tgl_gl_vertex(tgl_vm_t *vm, float x, float y, float z)
{
    if ((x + y + z) * 0.f != 0) { tgl_trap(vm, "an argument is not a finite number"); return; }
    if (G->quick) { cz_gl_vertex(RUN->gl, x, y, z); return; }
    if (G->recording) { CALL_OP(VERTEX, AF(x), AF(y), AF(z)); return; }
    if (!RUN->in_begin) { tgl_trap(vm, "glVertex outside glBegin and glEnd"); return; }
    put(vm, x, y, z);
}
void tgl_gl_end(tgl_vm_t *vm) { if (G->recording) CALL_OP(END, AI(0)); else do_END(vm, NULL); }
void tgl_gl_normal(tgl_vm_t *vm, float x, float y, float z)
{
    if ((x + y + z) * 0.f != 0) { tgl_trap(vm, "an argument is not a finite number"); return; }
    gl1_t *g = G;
    if (g->recording) { CALL_OP(NORMAL, AF(x), AF(y), AF(z)); return; }
    float *n = g->s.cur.normal;
    n[0] = x; n[1] = y; n[2] = z;
    if (!g->fast_lit || !RUN->in_begin) return;
    if (g->quick && fabsf(x * x + y * y + z * z - 1) < 1e-3f) { n = g->now; n[0] = x; n[1] = y; n[2] = z; }
    else glNormal3f(x, y, z);
}
void tgl_gl_color4(tgl_vm_t *vm, float r, float g, float b, float al)
{
    float *c = S.cur.color;
    if (G->quick && G->fast_color) {
        float *const now = G->now + 3;
        now[0] = clamp01(r); now[1] = clamp01(g); now[2] = clamp01(b);
        c[3] = clamp01(al);
        return;
    }
    if (G->recording) { CALL_OP(COLOR, AF(r), AF(g), AF(b), AF(al)); return; }
    c[0] = clamp01(r); c[1] = clamp01(g); c[2] = clamp01(b); c[3] = clamp01(al);
    if (RUN->in_begin && G->fast && G->fast_color) glColor3f(c[0], c[1], c[2]);
    track(&S);
}
void tgl_gl_color3(tgl_vm_t *vm, float r, float g, float b) { tgl_gl_color4(vm, r, g, b, 1); }
void tgl_gl_texcoord(tgl_vm_t *vm, float s, float t)
{
    if ((s + t) * 0.f != 0) { tgl_trap(vm, "an argument is not a finite number"); return; }
    if (G->recording) { CALL_OP(TEXCOORD, AF(s), AF(t)); return; }
    S.cur.st[0] = s; S.cur.st[1] = t;
}
OP(VERTEX)   { if (!RUN->in_begin) { tgl_trap(vm, "glVertex outside glBegin and glEnd"); return; } put(vm, F(0), F(1), F(2)); }
/* from a list being recorded and run, or replayed: not recorded again */
#define REPLAY(call) do { const int rec = G->recording; G->recording = 0; call; G->recording = rec; } while (0)
OP(NORMAL)   { REPLAY(tgl_gl_normal(vm, F(0), F(1), F(2))); }
OP(COLOR)    { REPLAY(tgl_gl_color4(vm, F(0), F(1), F(2), F(3))); }
OP(TEXCOORD) { REPLAY(tgl_gl_texcoord(vm, F(0), F(1))); }
OP(EDGE)     { (void)vm; (void)a; }

/* ---- clearing --------------------------------------------------------------------------------------------------------- */
OP(CLEAR)
{
    tgl_run_t *r = RUN;
    gl1_t *g = &r->gl1;
    const u32 what = a[0].u;
    if (!outside(vm)) return;
    if (what & ~0x4700u) { tgl_trap(vm, "glClear takes GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT"); return; }
    if (what & 0x600u) { tgl_trap(vm, "there is no stencil or accumulation buffer to clear"); return; }
    bool color = what & 0x4000u, depth = (what & 0x100u) && S.depth.mask;
    if (S.color.mask == 15) color = false;
    const bool whole = !(S.on & ON_SCISSOR);
    if (color && whole && !S.color.mask && (depth || cz_gl_empty(r->gl))) {     /* the frame starts here */
        memcpy(r->clear, S.color.clear, sizeof(r->clear));
        cz_gl_restart(r->gl);
        g->nstrip = 0;
        g->cleared = true;
        if (depth || S.depth.clear == 1) { color = false; depth = depth && S.depth.clear != 1; }
        else color = false;
    } else if (depth && !color && whole && S.depth.clear == 1 && cz_gl_empty(r->gl)) depth = false;
    if (!color && !depth) return;
    cz_v3d_gl_draw_t d;
    memset(&d, 0, sizeof(d));
    d.mode = CZ_V3D_PRIM_TRIANGLES;
    d.how = CZ_V3D_HOW_FX | CZ_V3D_HOW_POINTS;
    memcpy(d.mvp, IDENTITY, sizeof(d.mvp));
    d.vp[2] = (float)r->w; d.vp[3] = (float)r->h;
    d.fx.shader = (color ? S.color.mask : 15u) << 23;
    d.fx.zfunc = 7;
    d.fx.zwrite = depth;
    d.fx.faces = 3;
    window_clip(r, false, d.fx.clip);
    const float z = S.depth.clear * 2 - 1, st[2] = { 0, 0 };
    static const float p[6][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 } };
    cz_v3d_gl_vertex_t v[6];
    for (int i = 0; i < 6; i++) v[i] = packed((const float[3]){ p[i][0], p[i][1], z }, S.color.clear, st);
    cz_gl_add(r->gl, &d, v, 6, true);
    g->nstrip = 0;
}

/* ---- text ---------------------------------------------------------------------------------------------------------------- */
OP(RASTER)
{
    gl1_t *g = G;
    if (!change(vm) || !tgl_finite(vm, a, 3)) return;
    prepare(vm);
    if (vm->trapped) return;
    gl1_vert_t v;
    shade_vertex(g, RUN, F(0), F(1), F(2), &v);
    const end_t e = project(g, &v, 0);
    const float w = e.clip[3], *vp = g->flat.vp;
    S.cur.raster_ok = w > 0 && fabsf(e.clip[0]) <= w && fabsf(e.clip[1]) <= w && fabsf(e.clip[2]) <= w;
    if (!S.cur.raster_ok) return;
    S.cur.raster[0] = vp[0] + (e.clip[0] / w + 1) * .5f * vp[2];
    S.cur.raster[1] = (float)RUN->h - (vp[1] + (1 - e.clip[1] / w) * .5f * vp[3]);       /* from the bottom */
    S.cur.raster[2] = e.clip[2] / w;
    S.cur.raster[3] = e.eye;
    memcpy(S.cur.raster_color, v.c[0], 16);
}
OP(WINDOWPOS)
{
    if (!outside(vm) || !tgl_finite(vm, a, 3)) return;
    S.cur.raster_ok = true;
    S.cur.raster[0] = F(0) * G->scale + G->at[0]; S.cur.raster[1] = F(1) * G->scale + G->at[1]; S.cur.raster[2] = clamp01(F(2)) * 2 - 1; S.cur.raster[3] = 0;
    memcpy(S.cur.raster_color, S.cur.color, 16);
}
OP(MOVE) { (void)vm; S.cur.raster[0] += F(0); S.cur.raster[1] += F(1); }
OP(GLYPH)
{
    gl1_t *g = G;
    if (!outside(vm)) return;
    const cz_font_t *f = I(0) ? &cz_font_8x16 : &cz_font_6x8;
    const u32 ch = a[1].u - f->first;
    const int wide = I(0) ? 7 : 6, low = I(0) ? 4 : 1;          /* the baseline's height in the cell */
    if (S.cur.raster_ok && ch <= f->last - f->first) {
        ready(vm);
        if (vm->trapped) return;
        const cz_v3d_gl_draw_t keep = g->flat;
        if (g->textured) {              /* text has no use for one            */
            g->textured = false;
            build_draw(RUN, &g->flat, false);
            g->textured = true;
        }
        g->flat.vp[0] = g->flat.vp[1] = 0;
        g->flat.vp[2] = (float)RUN->w; g->flat.vp[3] = (float)RUN->h;
        float c[4];
        memcpy(c, S.cur.raster_color, 16);
        if ((S.on & ON_FOG) && !g->cpu_fog) fog_in(&g->s, S.cur.raster[3], c);
        const float x = floorf(S.cur.raster[0] + 1e-3f), y = (float)RUN->h - floorf(S.cur.raster[1] + 1e-3f) - (float)(f->height - low);
        const u8 *bits = f->bitmap + ch * f->height;
        static const float st[2];
        for (int row = 0; row < f->height; row++)
            for (int i = 0; i < 8; i++) {
                if (!(bits[row] >> (7 - i) & 1)) continue;
                int n = 1;
                while (i + n < 8 && bits[row] >> (7 - i - n) & 1) n++;
                rect(vm, CZ_V3D_HOW_POINTS, x + (float)i, y + (float)row, x + (float)(i + n), y + (float)row + 1, S.cur.raster[2], c, st);
                i += n;
            }
        flush(vm);
        g->flat = keep;
    }
    S.cur.raster[0] += (float)wide;
}
void gl1_glyph(tgl_vm_t *vm, int font, int ch) { CALL_OP(GLYPH, AI(font), AI(ch)); }

/* ---- the natives ----------------------------------------------------------------------------------------------------------- */
void gl1_glBegin(tgl_vm_t *vm, int mode) { CALL_OP(BEGIN, AI(mode)); }
void gl1_glEnd(tgl_vm_t *vm) { CALL_OP(END, AI(0)); }
void gl1_glVertex(tgl_vm_t *vm, float x, float y, float z) { tgl_gl_vertex(vm, x, y, z); }
void gl1_glNormal(tgl_vm_t *vm, float x, float y, float z) { tgl_gl_normal(vm, x, y, z); }
void gl1_glColor(tgl_vm_t *vm, float r, float g, float b) { tgl_gl_color3(vm, r, g, b); }
void gl1_glTranslate(tgl_vm_t *vm, float x, float y, float z) { CALL_OP(TRANSLATE, AF(x), AF(y), AF(z)); }
void gl1_raster_move(tgl_vm_t *vm, float dx, float dy) { CALL_OP(MOVE, AF(dx), AF(dy)); }
void gl1_glTexCoord(tgl_vm_t *vm, float s, float t) { tgl_gl_texcoord(vm, s, t); }

#define PASS(name, k, n) N(name) { op(vm, DO_##k, a, n); }
N(glBegin) { if (G->recording) op(vm, DO_BEGIN, a, 1); else do_BEGIN(vm, a); }
N(glEnd) { tgl_gl_end(vm); }
PASS(glMatrixMode, MATRIXMODE, 1) PASS(glLoadIdentity, IDENTITY, 0)
PASS(glPushMatrix, PUSH, 0) PASS(glPopMatrix, POP, 0) PASS(glTranslatef, TRANSLATE, 3) PASS(glScalef, SCALE, 3) PASS(glRotatef, ROTATE, 4)
PASS(glTranslated, TRANSLATE, 3) PASS(glScaled, SCALE, 3) PASS(glRotated, ROTATE, 4)
PASS(glFrustum, FRUSTUM, 6) PASS(glOrtho, ORTHO, 6) PASS(glViewport, VIEWPORT, 4) PASS(glEnable, ENABLE, 1) PASS(glDisable, DISABLE, 1)
PASS(glShadeModel, SHADEMODEL, 1) PASS(glCullFace, CULL, 1) PASS(glFrontFace, FRONTFACE, 1) PASS(glPolygonMode, POLYMODE, 2)
PASS(glPolygonOffset, OFFSET, 2) PASS(glLineWidth, LINEWIDTH, 1) PASS(glPointSize, POINTSIZE, 1) PASS(glLineStipple, STIPPLE, 2)
PASS(glBlendFunc, BLEND, 2) PASS(glBlendEquation, BLENDEQ, 1) PASS(glAlphaFunc, ALPHAFUNC, 2) PASS(glDepthFunc, DEPTHFUNC, 1)
PASS(glDepthMask, DEPTHMASK, 1) PASS(glColorMask, COLORMASK, 4) PASS(glClearColor, CLEARCOLOR, 4) PASS(glClearDepth, CLEARDEPTH, 1)
PASS(glClear, CLEAR, 1) PASS(glScissor, SCISSOR, 4) PASS(glColorMaterial, COLORMATERIAL, 2) PASS(glBindTexture, BIND, 2)
PASS(glPushAttrib, PUSHATTRIB, 1) PASS(glPopAttrib, POPATTRIB, 0) PASS(glCallList, CALL, 1)
PASS(glRasterPos3f, RASTER, 3)
N(glRasterPos2f) { CALL_OP(RASTER, AF(F(0)), AF(F(1)), AF(0)); }
N(glRasterPos2i) { CALL_OP(RASTER, AF((float)I(0)), AF((float)I(1)), AF(0)); }
N(glRasterPos3i) { CALL_OP(RASTER, AF((float)I(0)), AF((float)I(1)), AF((float)I(2))); }
N(glWindowPos2i) { CALL_OP(WINDOWPOS, AF((float)I(0)), AF((float)I(1)), AF(0)); }
N(glWindowPos2f) { CALL_OP(WINDOWPOS, AF(F(0)), AF(F(1)), AF(0)); }
N(tgl_gl_nothing) { }

/* one value or four: xxxf, xxxi, xxxfv, xxxiv */
static bool four(tgl_vm_t *vm, u32 addr, u32 n, bool ints, float *v)
{
    const void *q = tgl_mem(vm, addr, n * 4);
    v[0] = v[1] = v[2] = 0; v[3] = 1;
    if (!q) return false;
    memcpy(v, q, n * 4);
    if (ints) for (u32 i = 0; i < n; i++) { i32 k; memcpy(&k, &v[i], 4); v[i] = (float)k; }
    return true;
}
static u32 values(int pname)            /* how many the name takes            */
{
    switch (pname) {
    case AMBIENT: case DIFFUSE: case SPECULAR: case POSITION: case EMISSION: case AMBIENT_AND_DIFFUSE: case 0x0B53: case 0x0B66: case 0x2201: case 0x2501: case 0x2502: return 4;
    case SPOT_DIRECTION: return 3;
    default: return 1;
    }
}
#define P1(k, x) CALL_OP(k, AI(I(0)), AF(x), AF(0), AF(0), AF(0))
#define P2(k, x) CALL_OP(k, AI(I(0)), AI(I(1)), AF(x), AF(0), AF(0), AF(0))
#define V1(k, ints) do { float v[4]; if (four(vm, a[1].u, values(I(0)), ints, v)) CALL_OP(k, AI(I(0)), AF(v[0]), AF(v[1]), AF(v[2]), AF(v[3])); } while (0)
#define V2(k, ints) do { float v[4]; if (four(vm, a[2].u, values(I(1)), ints, v)) CALL_OP(k, AI(I(0)), AI(I(1)), AF(v[0]), AF(v[1]), AF(v[2]), AF(v[3])); } while (0)
static bool one(tgl_vm_t *vm, int pname) { if (values(pname) == 1) return true; tgl_trap(vm, "%s takes several values: use the function that ends in fv", tgl_const_name((u32)pname)); return false; }
N(glLightf)  { if (one(vm, I(1))) P2(LIGHT, F(2)); }
N(glLighti)  { if (one(vm, I(1))) P2(LIGHT, (float)I(2)); }
N(glLightfv) { V2(LIGHT, false); }
N(glMaterialf)  { if (one(vm, I(1))) P2(MATERIAL, F(2)); }
N(glMateriali)  { if (one(vm, I(1))) P2(MATERIAL, (float)I(2)); }
N(glMaterialfv) { V2(MATERIAL, false); }
N(glLightModelf)  { if (one(vm, I(0))) P1(LIGHTMODEL, F(1)); }
N(glLightModeli)  { if (one(vm, I(0))) P1(LIGHTMODEL, (float)I(1)); }
N(glLightModelfv) { V1(LIGHTMODEL, false); }
N(glFogf)  { if (one(vm, I(0))) P1(FOG, F(1)); }
N(glFogi)  { if (one(vm, I(0))) P1(FOG, (float)I(1)); }
N(glFogfv) { V1(FOG, false); }
N(glTexParameteri)  { if (I(1) == 0x1004) { tgl_trap(vm, "GL_TEXTURE_BORDER_COLOR: there are no borders, use GL_CLAMP_TO_EDGE"); return; } CALL_OP(TEXPARAM, AI(I(0)), AI(I(1)), AF((float)I(2))); }
N(glTexParameterf)  { CALL_OP(TEXPARAM, AI(I(0)), AI(I(1)), AF(F(2))); }
N(glTexParameterfv) { if (I(1) == 0x1004) { tgl_trap(vm, "GL_TEXTURE_BORDER_COLOR: there are no borders, use GL_CLAMP_TO_EDGE"); return; }
                      float v[4]; if (four(vm, a[2].u, 1, false, v)) CALL_OP(TEXPARAM, AI(I(0)), AI(I(1)), AF(v[0])); }
N(glTexEnvf)  { P2(TEXENV, F(2)); }
N(glTexEnvi)  { P2(TEXENV, (float)I(2)); }
N(glTexEnvfv) { V2(TEXENV, false); }
N(glTexGeni)  { P2(TEXGEN, (float)I(2)); }
N(glTexGenf)  { P2(TEXGEN, F(2)); }
N(glTexGenfv) { V2(TEXGEN, false); }

static bool matrix_arg(tgl_vm_t *vm, u32 addr, float *m)
{
    const void *q = tgl_mem(vm, addr, 64);
    if (q) memcpy(m, q, 64);
    return q != NULL;
}
N(glLoadMatrixf) { float m[16]; if (matrix_arg(vm, a[0].u, m)) op(vm, DO_LOAD, (const tgl_cell_t *)(const void *)m, 16); }
N(glMultMatrixf) { float m[16]; if (matrix_arg(vm, a[0].u, m)) op(vm, DO_MULT, (const tgl_cell_t *)(const void *)m, 16); }
N(glLoadMatrixd) { tgl_n_glLoadMatrixf(vm, a, ret, nargs, floats); }
N(glMultMatrixd) { tgl_n_glMultMatrixf(vm, a, ret, nargs, floats); }

/* ---- GLU's cameras ---- */
N(gluPerspective)
{
    if (!tgl_finite(vm, a, 4)) return;
    if (F(0) <= 0 || F(0) >= 180 || F(1) <= 0 || F(2) <= 0 || F(3) <= F(2)) {
        tgl_trap(vm, "bad view (0 < fovy < 180 degrees, aspect > 0, 0 < near < far)");
        return;
    }
    const float t = F(2) * tanf(F(0) * (3.14159265f / 360.f));
    CALL_OP(FRUSTUM, AF(-t * F(1)), AF(t * F(1)), AF(-t), AF(t), AF(F(2)), AF(F(3)));
}
N(gluOrtho2D) { CALL_OP(ORTHO, AF(F(0)), AF(F(1)), AF(F(2)), AF(F(3)), AF(-1), AF(1)); }
N(gluLookAt)
{
    if (!tgl_finite(vm, a, 9)) return;
    float f[3] = { F(3) - F(0), F(4) - F(1), F(5) - F(2) }, up[3] = { F(6), F(7), F(8) }, s[3], u[3];
    cross(s, f, up);
    if (!unit(f) || !unit(s)) { tgl_trap(vm, "the camera's direction and up vector are parallel or zero"); return; }
    cross(s, f, up);
    unit(s);
    cross(u, s, f);
    const float m[16] = { s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0, 0, 0, 0, 1 };
    op(vm, DO_MULT, (const tgl_cell_t *)(const void *)m, 16);
    CALL_OP(TRANSLATE, AF(-F(0)), AF(-F(1)), AF(-F(2)));
}
static bool invert(const float *m, float *out)
{
    float w[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { w[r][c] = m[c * 4 + r]; w[r][4 + c] = r == c; }
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (fabsf(w[r][c]) > fabsf(w[p][c])) p = r;
        if (w[p][c] == 0) return false;
        for (int k = 0; k < 8; k++) { const float t = w[c][k]; w[c][k] = w[p][k]; w[p][k] = t; }
        const float d = w[c][c];
        for (int k = 0; k < 8; k++) w[c][k] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == c) continue;
            const float f = w[r][c];
            for (int k = 0; k < 8; k++) w[r][k] -= f * w[c][k];
        }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[c * 4 + r] = w[r][4 + c];
    return true;
}
static void project_native(tgl_vm_t *vm, const tgl_cell_t *a, tgl_cell_t *ret, bool back)
{
    float mv[16], pj[16], m[16], inv[16], o[4];
    i32 v[4];
    if (!matrix_arg(vm, a[3].u, mv) || !matrix_arg(vm, a[4].u, pj)) return;
    const void *q = tgl_mem(vm, a[5].u, 16);
    if (!q) return;
    memcpy(v, q, 16);
    m_mul(m, pj, mv);
    ret->i = 0;
    if (!v[2] || !v[3] || (back && !invert(m, inv))) return;
    if (back) m_apply(inv, (const float[4]){ (F(0) - (float)v[0]) / (float)v[2] * 2 - 1, (F(1) - (float)v[1]) / (float)v[3] * 2 - 1, F(2) * 2 - 1, 1 }, o);
    else m_apply(m, (const float[4]){ F(0), F(1), F(2), 1 }, o);
    if (o[3] == 0) return;
    for (int i = 0; i < 3; i++) {
        o[i] /= o[3];
        if (!back) o[i] = i == 2 ? (o[i] + 1) / 2 : (float)v[i] + (float)v[2 + i] * (o[i] + 1) / 2;
        void *to = tgl_mem(vm, a[6 + i].u, 4);
        if (!to) return;
        memcpy(to, &o[i], 4);
    }
    ret->i = 1;
}
N(gluProject) { project_native(vm, a, ret, false); }
N(gluUnProject) { project_native(vm, a, ret, true); }

/* ---- vertices ---- */
static bool floats_at(tgl_vm_t *vm, u32 addr, float *v, u32 n)
{
    const void *q = tgl_mem(vm, addr, n * 4);
    if (q) memcpy(v, q, n * 4);
    return q != NULL;
}
#define IV(n) ((float)I(n))
N(glVertex2f) { tgl_gl_vertex(vm, F(0), F(1), 0); }
N(glVertex3f) { tgl_gl_vertex(vm, F(0), F(1), F(2)); }
N(glVertex2d) { tgl_gl_vertex(vm, F(0), F(1), 0); }
N(glVertex3d) { tgl_gl_vertex(vm, F(0), F(1), F(2)); }
N(glVertex2i) { tgl_gl_vertex(vm, IV(0), IV(1), 0); }
N(glVertex3i) { tgl_gl_vertex(vm, IV(0), IV(1), IV(2)); }
static void vertex4(tgl_vm_t *vm, float x, float y, float z, float w)
{
    if (!(w > 0)) { tgl_trap(vm, "glVertex4: w must be above 0"); return; }
    tgl_gl_vertex(vm, x / w, y / w, z / w);
}
N(glVertex4f) { vertex4(vm, F(0), F(1), F(2), F(3)); }
N(glVertex2fv) { float v[2]; if (floats_at(vm, a[0].u, v, 2)) tgl_gl_vertex(vm, v[0], v[1], 0); }
N(glVertex3fv) { float v[3]; if (floats_at(vm, a[0].u, v, 3)) tgl_gl_vertex(vm, v[0], v[1], v[2]); }
N(glVertex4fv) { float v[4]; if (floats_at(vm, a[0].u, v, 4)) vertex4(vm, v[0], v[1], v[2], v[3]); }
N(glVertex2dv) { tgl_n_glVertex2fv(vm, a, ret, nargs, floats); }
N(glVertex3dv) { tgl_n_glVertex3fv(vm, a, ret, nargs, floats); }
N(glVertex2iv) { i32 v[2]; const void *q = tgl_mem(vm, a[0].u, 8); if (q) { memcpy(v, q, 8); tgl_gl_vertex(vm, (float)v[0], (float)v[1], 0); } }
N(glVertex3iv) { i32 v[3]; const void *q = tgl_mem(vm, a[0].u, 12); if (q) { memcpy(v, q, 12); tgl_gl_vertex(vm, (float)v[0], (float)v[1], (float)v[2]); } }
N(glNormal3f) { tgl_gl_normal(vm, F(0), F(1), F(2)); }
N(glNormal3d) { tgl_gl_normal(vm, F(0), F(1), F(2)); }
N(glNormal3i) { tgl_gl_normal(vm, IV(0), IV(1), IV(2)); }
N(glNormal3fv) { float v[3]; if (floats_at(vm, a[0].u, v, 3)) tgl_gl_normal(vm, v[0], v[1], v[2]); }
N(glNormal3dv) { tgl_n_glNormal3fv(vm, a, ret, nargs, floats); }
#define UB(n) ((float)(a[n].u & 255u) / 255.f)
N(glColor3f) { tgl_gl_color3(vm, F(0), F(1), F(2)); }
N(glColor4f) { tgl_gl_color4(vm, F(0), F(1), F(2), F(3)); }
N(glColor3d) { tgl_gl_color3(vm, F(0), F(1), F(2)); }
N(glColor4d) { tgl_gl_color4(vm, F(0), F(1), F(2), F(3)); }
N(glColor3ub) { tgl_gl_color3(vm, UB(0), UB(1), UB(2)); }
N(glColor4ub) { tgl_gl_color4(vm, UB(0), UB(1), UB(2), UB(3)); }
N(glColor3fv) { float v[3]; if (floats_at(vm, a[0].u, v, 3)) tgl_gl_color3(vm, v[0], v[1], v[2]); }
N(glColor4fv) { float v[4]; if (floats_at(vm, a[0].u, v, 4)) tgl_gl_color4(vm, v[0], v[1], v[2], v[3]); }
N(glColor3ubv) { const u8 *q = tgl_mem(vm, a[0].u, 3); if (q) tgl_gl_color3(vm, (float)q[0] / 255.f, (float)q[1] / 255.f, (float)q[2] / 255.f); }
N(glColor4ubv) { const u8 *q = tgl_mem(vm, a[0].u, 4); if (q) tgl_gl_color4(vm, (float)q[0] / 255.f, (float)q[1] / 255.f, (float)q[2] / 255.f, (float)q[3] / 255.f); }
N(glTexCoord2f) { tgl_gl_texcoord(vm, F(0), F(1)); }
N(glTexCoord2d) { tgl_gl_texcoord(vm, F(0), F(1)); }
N(glTexCoord2i) { tgl_gl_texcoord(vm, IV(0), IV(1)); }
N(glTexCoord1f) { tgl_gl_texcoord(vm, F(0), 0); }
N(glTexCoord2fv) { float v[2]; if (floats_at(vm, a[0].u, v, 2)) tgl_gl_texcoord(vm, v[0], v[1]); }
static void rectangle(tgl_vm_t *vm, float x0, float y0, float x1, float y1)
{
    gl1_glBegin(vm, GL_QUADS);
    tgl_gl_vertex(vm, x0, y0, 0); tgl_gl_vertex(vm, x1, y0, 0); tgl_gl_vertex(vm, x1, y1, 0); tgl_gl_vertex(vm, x0, y1, 0);
    if (!vm->trapped) gl1_glEnd(vm);
}
N(glRectf) { rectangle(vm, F(0), F(1), F(2), F(3)); }
N(glRectd) { rectangle(vm, F(0), F(1), F(2), F(3)); }
N(glRecti) { rectangle(vm, IV(0), IV(1), IV(2), IV(3)); }

/* ---- vertex arrays ---- */
static u32 type_size(int type)
{
    switch (type) {
    case 0x1400: case 0x1401: return 1;
    case 0x1402: case 0x1403: return 2;
    case 0x1404: case 0x1405: case 0x1406: case 0x140A: return 4;       /* a double is a float here */
    default: return 0;
    }
}
static void array(tgl_vm_t *vm, int k, int size, int type, int stride, u32 addr)
{
    if (!type_size(type) || size < 1 || size > 4 || stride < 0) { tgl_trap(vm, "bad size, type or stride"); return; }
    G->arr[k] = (gl1_array_t){ G->arr[k].on, addr, size, type, stride ? stride : (int)type_size(type) * size };
}
N(glVertexPointer) { array(vm, 0, I(0), I(1), I(2), a[3].u); }
N(glNormalPointer) { array(vm, 1, 3, I(0), I(1), a[2].u); }
N(glColorPointer) { array(vm, 2, I(0), I(1), I(2), a[3].u); }
N(glTexCoordPointer) { array(vm, 3, I(0), I(1), I(2), a[3].u); }
static void client_state(tgl_vm_t *vm, int what, bool on)
{
    const int k = what == 0x8074 ? 0 : what == 0x8075 ? 1 : what == 0x8076 ? 2 : what == 0x8078 ? 3 : -1;
    if (k < 0) { tgl_trap(vm, "use GL_VERTEX_ARRAY, GL_NORMAL_ARRAY, GL_COLOR_ARRAY or GL_TEXTURE_COORD_ARRAY"); return; }
    G->arr[k].on = on;
}
N(glEnableClientState) { client_state(vm, I(0), true); }
N(glDisableClientState) { client_state(vm, I(0), false); }
static bool fetch(tgl_vm_t *vm, int k, u32 i, float *v)
{
    const gl1_array_t *r = &G->arr[k];
    const u32 one = type_size(r->type);
    const u64 at = (u64)r->addr + (u64)i * (u32)r->stride;
    const u8 *q = at > 0xffffffffu ? NULL : tgl_mem(vm, (u32)at, one * (u32)r->size);
    if (!q) { if (!vm->trapped) tgl_trap(vm, "the element lies outside the array"); return false; }
    const bool norm = k == 1 || k == 2;             /* integers stand for 0..1 or -1..1 */
    v[2] = 0; v[3] = 1;
    for (int c = 0; c < r->size; c++, q += one) {
        i32 w = 0;
        switch (r->type) {
        case 0x1400: v[c] = (float)(i8)*q / (norm ? 127.f : 1); break;
        case 0x1401: v[c] = (float)*q / (norm ? 255.f : 1); break;
        case 0x1402: { i16 h; memcpy(&h, q, 2); v[c] = (float)h / (norm ? 32767.f : 1); break; }
        case 0x1403: { u16 h; memcpy(&h, q, 2); v[c] = (float)h / (norm ? 65535.f : 1); break; }
        case 0x1404: memcpy(&w, q, 4); v[c] = (float)w / (norm ? 2147483647.f : 1); break;
        case 0x1405: memcpy(&w, q, 4); v[c] = (float)(u32)w / (norm ? 4294967295.f : 1); break;
        default: memcpy(&v[c], q, 4); break;
        }
    }
    return true;
}
static void element(tgl_vm_t *vm, u32 i)
{
    float v[4] = { 0, 0, 0, 1 };
    const gl1_array_t *r = G->arr;
    if (r[1].on && fetch(vm, 1, i, v)) tgl_gl_normal(vm, v[0], v[1], v[2]);
    if (r[2].on && fetch(vm, 2, i, v)) tgl_gl_color4(vm, v[0], v[1], v[2], r[2].size == 4 ? v[3] : 1);
    if (r[3].on && fetch(vm, 3, i, v)) tgl_gl_texcoord(vm, v[0], r[3].size > 1 ? v[1] : 0);
    if (vm->trapped || !r[0].on || !fetch(vm, 0, i, v)) return;
    if (r[0].size == 4) vertex4(vm, v[0], v[1], v[2], v[3]); else tgl_gl_vertex(vm, v[0], v[1], v[2]);
}
N(glArrayElement) { element(vm, a[0].u); }
static void draw_elements(tgl_vm_t *vm, int mode, i32 first, i32 count, int type, u32 at)
{
    const u32 one = type ? type_size(type) : 0;
    if (count < 0 || first < 0) { tgl_trap(vm, "bad first or count"); return; }
    if (type && type != 0x1401 && type != 0x1403 && type != 0x1405) { wrong(vm, "indices are GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT or GL_UNSIGNED_INT", type); return; }
    if (!G->arr[0].on) { tgl_trap(vm, "glEnableClientState(GL_VERTEX_ARRAY) is missing"); return; }
    gl1_glBegin(vm, mode);
    for (i32 i = 0; i < count && !vm->trapped; i++) {
        u32 k = (u32)(first + i);
        if (type) {
            const void *q = tgl_mem(vm, at + (u32)i * one, one);
            if (!q) return;
            k = 0;
            memcpy(&k, q, one);
        }
        element(vm, k);
        if (!(i & 1023) && vm->poll) vm->poll(vm);
    }
    if (!vm->trapped) gl1_glEnd(vm);
}
N(glDrawArrays) { draw_elements(vm, I(0), I(1), I(2), 0, 0); }
N(glDrawElements) { draw_elements(vm, I(0), 0, I(1), I(2), a[3].u); }

/* ---- lists ---- */
N(glGenLists)
{
    const int n = I(0);
    ret->i = 0;
    if (n <= 0) return;
    for (int at = 1, run = 0; at < GL1_LISTS; at++) {
        run = G->taken[at] ? 0 : run + 1;
        if (run < n) continue;
        for (int k = 0; k < n; k++) G->taken[at - k] = true;
        ret->i = at - n + 1;
        return;
    }
    tgl_trap(vm, "there are at most %d display lists", GL1_LISTS - 1);
}
N(glNewList)
{
    if (!outside(vm)) return;
    if (G->recording) { tgl_trap(vm, "glNewList inside glNewList (glEndList is missing)"); return; }
    if (I(0) <= 0 || I(0) >= GL1_LISTS) { tgl_trap(vm, "display lists have numbers from 1 to %d", GL1_LISTS - 1); return; }
    if (I(1) != 0x1300 && I(1) != 0x1301) { wrong(vm, "use GL_COMPILE or GL_COMPILE_AND_EXECUTE", I(1)); return; }
    forget_list(G, I(0));
    G->taken[I(0)] = true;
    G->recording = I(0);
    G->also_run = I(1) == 0x1301;
}
N(glEndList) { if (!G->recording) tgl_trap(vm, "glEndList without glNewList"); G->recording = 0; }
N(glDeleteLists) { for (int i = CZ_MAX(I(0), 1); i < GL1_LISTS && i < I(0) + I(1); i++) { forget_list(G, i); G->taken[i] = false; } }
N(glIsList) { ret->i = I(0) > 0 && I(0) < GL1_LISTS && G->taken[I(0)]; }
N(glListBase) { G->list_base = I(0); }
N(glCallLists)
{
    const u32 one = type_size(I(1));
    if (!one || one == 4 ? I(1) != 0x1404 && I(1) != 0x1405 : false) { tgl_trap(vm, "the names are bytes, shorts or ints"); return; }
    for (i32 i = 0; i < I(0) && !vm->trapped; i++) {
        const void *q = tgl_mem(vm, a[2].u + (u32)i * one, one);
        if (!q) return;
        u32 k = 0;
        memcpy(&k, q, one);
        CALL_OP(CALL, AI((int)k + G->list_base));
    }
}

/* ---- textures ---- */
static void no_list(tgl_vm_t *vm) { if (G->recording) tgl_trap(vm, "textures cannot be loaded inside a display list: do it before glNewList"); }
N(glGenTextures)
{
    u32 *to = I(0) > 0 ? tgl_mem(vm, a[1].u, (u32)I(0) * 4) : NULL;
    if (!to) return;
    for (int i = 0, at = 1; i < I(0); i++) {
        while (at < GL1_TEXTURES && G->tex[at].named) at++;
        if (at == GL1_TEXTURES) { tgl_trap(vm, "there are at most %d textures", GL1_TEXTURES - 1); return; }
        G->tex[at].named = true;
        const u32 name = (u32)at;
        memcpy(&to[i], &name, 4);
    }
}
static void drop_texture(gl1_t *g, gl1_tex_t *t)
{
    if (!t->hw) return;
    if (t->used && g->ntrash < GL1_TEXTURES) g->trash[g->ntrash++] = t->hw;     /* this frame draws with it */
    else cz_v3d_tex_free(t->hw);
    t->hw = 0;
    t->used = false;
}
static void fresh(gl1_tex_t *t) { *t = (gl1_tex_t){ .min = 0x2702, .mag = 0x2601 }; }
N(glDeleteTextures)
{
    G->changed = true;
    for (int i = 0; i < I(0); i++) {
        const void *q = tgl_mem(vm, a[1].u + (u32)i * 4, 4);
        u32 k;
        if (!q) return;
        memcpy(&k, q, 4);
        if (!k || k >= GL1_TEXTURES) continue;
        drop_texture(G, &G->tex[k]);
        fresh(&G->tex[k]);
        if (S.tex.bound == (int)k) S.tex.bound = 0;
    }
}
N(glIsTexture) { ret->i = a[0].u > 0 && a[0].u < GL1_TEXTURES && G->tex[a[0].u].named; }
N(glPixelStorei)
{
    if (I(0) == 0x0CF5) { if (I(1) == 1 || I(1) == 2 || I(1) == 4 || I(1) == 8) G->unpack = I(1); else tgl_trap(vm, "the alignment is 1, 2, 4 or 8"); }
    else if (I(0) == 0x0CF2) G->row_length = CZ_MAX(I(1), 0);
    else if (I(0) != 0x0D05 && I(1) != 0) wrong(vm, "glPixelStorei does not know this name", I(0));
}
/* Parts of a pixel in memory; order: where r g b a come from, 4: is 1, 5: is 0. */
static u32 format_parts(int f, u8 order[4])
{
    static const struct { u16 f; u8 n, o[4]; } all[] = {
        { 0x1907, 3, { 0, 1, 2, 4 } }, { 0x1908, 4, { 0, 1, 2, 3 } }, { 0x80E0, 3, { 2, 1, 0, 4 } }, { 0x80E1, 4, { 2, 1, 0, 3 } },
        { 0x1909, 1, { 0, 0, 0, 4 } }, { 0x190A, 2, { 0, 0, 0, 1 } }, { 0x1906, 1, { 5, 5, 5, 0 } }, { 0x1903, 1, { 0, 5, 5, 4 } },
    };
    for (u32 i = 0; i < CZ_ARRAY_SIZE(all); i++) if (all[i].f == f) { memcpy(order, all[i].o, 4); return all[i].n; }
    return 0;
}
static u8 base_format(int f)            /* bit 0: has colour, bit 1: has alpha */
{
    switch (f) {
    case 1: case 3: case 0x1907: case 0x1909: case 0x8051: case 0x8040: case 0x2A10: case 0x804F: case 0x8050: case 0x80E0: case 0x1903: case 0x8C40: return 1;
    case 2: case 4: case 0x1908: case 0x190A: case 0x8058: case 0x8056: case 0x8057: case 0x8045: case 0x80E1: case 0x8049: case 0x804B: case 0x8C42: case 0x8C43: return 3;
    case 0x1906: case 0x803C: return 2;
    default: return 0;
    }
}
static u32 pixel_at(const u8 *q, int type, const u8 order[4])
{
    u32 out = 0;
    for (int c = 0; c < 4; c++) {
        u32 v = order[c] == 4 ? 255 : 0;
        if (order[c] < 4) {
            if (type == 0x1406) { float f; memcpy(&f, q + order[c] * 4, 4); v = (u32)(clamp01(f) * 255.f + .5f); }
            else v = q[order[c]];
        }
        out |= v << 8 * c;
    }
    return out;
}
/* Pixels from the sketch into a level, scaled (nearest) from w x h to tw x th. */
static void load(tgl_vm_t *vm, gl1_tex_t *t, u32 level, u32 x, u32 y, u32 w, u32 h, int format, int type, u32 at)
{
    u8 order[4];
    const u32 parts = format_parts(format, order), one = type == 0x1406 ? 4 : 1;
    if (!parts) { wrong(vm, "the pixel formats are GL_RGB, GL_RGBA, GL_BGR, GL_BGRA, GL_LUMINANCE, GL_LUMINANCE_ALPHA and GL_ALPHA", format); return; }
    if (type != 0x1401 && type != 0x1406) { wrong(vm, "pixels are GL_UNSIGNED_BYTE or GL_FLOAT", type); return; }
    const u32 row = (G->row_length ? (u32)G->row_length : w) * parts * one, step = (row + (u32)G->unpack - 1) & ~((u32)G->unpack - 1);
    const u8 *q = tgl_mem(vm, at, step * (h - 1) + w * parts * one);
    if (!q) { tgl_trap(vm, "the array is smaller than the image (rows are padded to GL_UNPACK_ALIGNMENT %d)", G->unpack); return; }
    u32 line[128];
    for (u32 j = 0; j < h; j++, q += step)
        for (u32 i = 0; i < w; i += CZ_ARRAY_SIZE(line)) {
            const u32 n = CZ_MIN(w - i, (u32)CZ_ARRAY_SIZE(line));
            for (u32 k = 0; k < n; k++) line[k] = pixel_at(q + (i + k) * parts * one, type, order);
            cz_v3d_tex_write(t->hw, level, x + i, y + j, n, 1, line, n);
        }
    if (vm->poll) vm->poll(vm);
}
static bool new_storage(tgl_vm_t *vm, gl1_tex_t *t, u32 w, u32 h)
{
    drop_texture(G, t);
    const int hw = cz_v3d_tex_create(w, h);
    if (hw < 0) { tgl_trap(vm, "no memory for a %ux%u texture", w, h); return false; }
    t->hw = hw; t->w = w; t->h = h;
    return true;
}
/* Before a part changes: what this frame has drawn keeps the old picture. */
static bool own_storage(tgl_vm_t *vm, gl1_tex_t *t)
{
    if (!t->used) return true;
    const int old = t->hw;
    const u32 w = t->w, h = t->h;
    static u32 px[256];
    if (!new_storage(vm, t, w, h)) return false;
    for (u32 l = 0; l < cz_v3d_tex_levels(old); l++) {
        u32 lw, lh;
        cz_v3d_tex_size(old, l, &lw, &lh);
        for (u32 y = 0; y < lh; y++)
            for (u32 x = 0; x < lw; x += 256) {
                const u32 n = CZ_MIN(lw - x, 256u);
                for (u32 k = 0; k < n; k++) px[k] = cz_v3d_tex_pixel(old, l, x + k, y);
                cz_v3d_tex_write(t->hw, l, x, y, n, 1, px, n);
            }
    }
    return true;
}
static bool image_size(tgl_vm_t *vm, i32 w, i32 h)
{
    if (w > 0 && h > 0 && w <= (i32)CZ_V3D_TEX_MAX_SIZE && h <= (i32)CZ_V3D_TEX_MAX_SIZE) return true;
    tgl_trap(vm, "textures are 1x1 to %ux%u pixels (got %dx%d)", CZ_V3D_TEX_MAX_SIZE, CZ_V3D_TEX_MAX_SIZE, (int)w, (int)h);
    return false;
}
static void image(tgl_vm_t *vm, int level, int internal, i32 w, i32 h, int format, int type, u32 at, bool mips)
{
    no_list(vm);
    if (vm->trapped || !change(vm) || !image_size(vm, w, h)) return;
    gl1_tex_t *t = &G->tex[S.tex.bound];
    const u8 base = base_format(internal);
    if (!base) { wrong(vm, "the internal format is GL_RGB, GL_RGBA, GL_LUMINANCE, GL_LUMINANCE_ALPHA or GL_ALPHA", internal); return; }
    if (level) {                        /* a smaller level of what there is   */
        u32 lw, lh;
        cz_v3d_tex_size(t->hw, (u32)level, &lw, &lh);
        if (!t->hw || level < 0 || lw != (u32)w || lh != (u32)h) { tgl_trap(vm, "level %d does not fit level 0, which comes first", level); return; }
        if (!own_storage(vm, t)) return;
        if (at) load(vm, t, (u32)level, 0, 0, lw, lh, format, type, at);
        t->built |= lw == 1 && lh == 1;
        return;
    }
    if (!new_storage(vm, t, (u32)w, (u32)h)) return;
    t->base = base;
    t->built = false;
    if (at) load(vm, t, 0, 0, 0, (u32)w, (u32)h, format, type, at);
    if ((mips || t->make) && !vm->trapped) { cz_v3d_tex_build_levels(t->hw); t->built = true; }
}
N(glTexImage2D) { if (tex_target(vm, I(0))) image(vm, I(1), I(2), I(3), I(4), I(6), I(7), a[8].u, false); }
N(gluBuild2DMipmaps) { ret->i = 0; if (tex_target(vm, I(0))) image(vm, 0, I(1), I(2), I(3), I(4), I(5), a[6].u, true); }
N(glGenerateMipmap)
{
    gl1_tex_t *t = &G->tex[S.tex.bound];
    if (!tex_target(vm, I(0)) || !change(vm) || !t->hw || !own_storage(vm, t)) return;
    cz_v3d_tex_build_levels(t->hw);
    t->built = true;
}
N(glTexSubImage2D)
{
    gl1_tex_t *t = &G->tex[S.tex.bound];
    no_list(vm);
    if (vm->trapped || !tex_target(vm, I(0)) || !change(vm)) return;
    u32 w, h;
    cz_v3d_tex_size(t->hw, a[1].u, &w, &h);
    if (!t->hw || I(1) < 0 || I(2) < 0 || I(3) < 0 || I(4) < 0 || I(5) < 0 || (u64)I(2) + (u32)I(4) > w || (u64)I(3) + (u32)I(5) > h) { tgl_trap(vm, "this part lies outside the texture"); return; }
    if (!I(4) || !I(5) || !own_storage(vm, t)) return;
    load(vm, t, a[1].u, a[2].u, a[3].u, a[4].u, a[5].u, I(6), I(7), a[8].u);
    if (t->make && !I(1) && !vm->trapped) { cz_v3d_tex_build_levels(t->hw); t->built = true; }
}

/* ---- asking ---- */
static u32 get(tgl_vm_t *vm, int name, float *v)
{
    catch_up(G);
    const gl1_state_t *s = &S;
    #define GET(n, ...) do { const float x[] = { __VA_ARGS__ }; memcpy(v, x, sizeof(x)); return n; } while (0)
    switch (name) {
    case 0x0BA6: case 0x0BA7: case 0x0BA8: {        /* the matrices           */
        const float *m = cz_gl_matrix(RUN->gl, name - 0x0BA6);
        memcpy(v, m, 64);
        return 16;
    }
    case 0x0BA0: GET(1, (float)(RUN->matrix == 1 ? GL_PROJECTION : RUN->matrix == 2 ? GL_TEXTURE : GL_MODELVIEW));
    case 0x0BA3: case 0x0BA4: case 0x0BA5: GET(1, (float)(RUN->pushed[name - 0x0BA3] + 1));
    case 0x0BA2: for (int i = 0; i < 4; i++) v[i] = (float)s->view.xywh[i]; return 4;
    case 0x0C10: for (int i = 0; i < 4; i++) v[i] = (float)s->scissor.xywh[i]; return 4;
    case 0x0B00: memcpy(v, s->cur.color, 16); return 4;
    case 0x0B02: memcpy(v, s->cur.normal, 12); return 3;
    case 0x0B07: GET(4, (s->cur.raster[0] - G->at[0]) / G->scale, (s->cur.raster[1] - G->at[1]) / G->scale, (s->cur.raster[2] + 1) / 2, 1);
    case 0x0B08: GET(1, (float)s->cur.raster_ok);
    case 0x0C22: memcpy(v, s->color.clear, 16); return 4;
    case 0x0B73: GET(1, s->depth.clear);
    case 0x0B70: GET(2, 0, 1);
    case 0x0B72: GET(1, (float)s->depth.mask);
    case 0x0B74: GET(1, (float)(0x200 + s->depth.func));
    case 0x0B21: GET(1, s->line.width);
    case 0x0B11: GET(1, s->point.size);
    case 0x0B12: case 0x0B22: case 0x846D: case 0x846E: GET(2, 1, 64);
    case 0x0B53: memcpy(v, s->light.ambient, 16); return 4;
    case 0x0B45: GET(1, s->poly.cull == 1 ? 0x404 : s->poly.cull == 2 ? 0x405 : 0x408);
    case 0x0B46: GET(1, (float)s->poly.front);
    case 0x0B40: GET(2, (float)s->poly.mode[0], (float)s->poly.mode[1]);
    case 0x0B54: GET(1, s->light.flat ? 0x1D00 : 0x1D01);
    case 0x0D33: GET(1, (float)CZ_V3D_TEX_MAX_SIZE);
    case 0x0D31: GET(1, 8);
    case 0x0D36: case 0x0D38: case 0x0D39: GET(1, CZ_GL_MATRIX_DEPTH);
    case 0x0D35: GET(1, GL1_ATTRIBS);
    case 0x0D3A: GET(2, 2048, 2048);
    case 0x0D52: case 0x0D54: GET(1, 5);
    case 0x0D53: GET(1, 6);
    case 0x0D56: GET(1, 24);
    case 0x0D55: case 0x0D57: case 0x0D58: case 0x80A8: case 0x80A9: GET(1, 0);
    case 0x0C32: GET(1, 1);
    case 0x8069: GET(1, (float)s->tex.bound);
    case 0x0CF5: GET(1, (float)G->unpack);
    case 0x0B32: GET(1, (float)G->list_base);
    default: break;
    }
    if (name >= 0x4000 && name < 0x4008) GET(1, (float)(s->on >> (name - 0x4000) & 1));
    for (u32 i = 0; i < CZ_ARRAY_SIZE(caps); i++) if (caps[i].gl == name) GET(1, (float)((s->on & caps[i].bit) != 0));
    wrong(vm, "glGet does not know this name", name);
    return 0;
}
N(glGetFloatv)
{
    float v[16];
    const u32 n = get(vm, I(0), v);
    void *to = n ? tgl_mem(vm, a[1].u, n * 4) : NULL;
    if (to) memcpy(to, v, n * 4);
}
N(glGetDoublev) { tgl_n_glGetFloatv(vm, a, ret, nargs, floats); }
N(glGetIntegerv)
{
    float v[16];
    i32 k[16];
    const u32 n = get(vm, I(0), v);
    const bool unit_range = I(0) == 0x0B00 || I(0) == 0x0C22 || I(0) == 0x0B53 || I(0) == 0x0B02;
    for (u32 i = 0; i < n; i++) k[i] = unit_range ? (i32)(v[i] * 2147483520.f) : (i32)floorf(v[i] + .5f);
    void *to = n ? tgl_mem(vm, a[1].u, n * 4) : NULL;
    if (to) memcpy(to, k, n * 4);
}
N(glGetBooleanv)
{
    float v[16];
    const u32 n = get(vm, I(0), v);
    u8 *to = n ? tgl_mem(vm, a[1].u, n) : NULL;
    for (u32 i = 0; to && i < n; i++) to[i] = v[i] != 0;
}
N(glIsEnabled)
{
    u32 bit = 0;
    const int k = I(0) == 0x8074 ? 0 : I(0) == 0x8075 ? 1 : I(0) == 0x8076 ? 2 : I(0) == 0x8078 ? 3 : -1;
    if (k >= 0) { ret->i = G->arr[k].on; return; }
    ret->i = cap_bit(vm, I(0), &bit) && (S.on & bit);
}
N(glGetError) { ret->i = 0; }               /* mistakes stop the sketch at once */
static void text_native(tgl_vm_t *vm, u32 k, const char *s, tgl_cell_t *ret)
{
    if (!G->strings[k]) G->strings[k] = tgl_heap_text(vm, s);
    ret->u = G->strings[k];
}
N(glGetString)
{
    static const char *const s[] = { "CardputerOS", "TinyGL on VideoCore IV", "1.4 TinyGL", "GL_EXT_bgra GL_SGIS_generate_mipmap" };
    if (a[0].u < 0x1F00 || a[0].u > 0x1F03) { wrong(vm, "use GL_VENDOR, GL_RENDERER, GL_VERSION or GL_EXTENSIONS", I(0)); return; }
    text_native(vm, a[0].u - 0x1F00, s[a[0].u - 0x1F00], ret);
}
N(gluErrorString) { text_native(vm, 4, "no error", ret); }

/* ---- the life of a sketch ------------------------------------------------------------------------------------------------------ */
bool gl1_open(tgl_run_t *r)
{
    gl1_t *g = &r->gl1;
    gl1_state_t *s = &g->s;
    g->stack = cz_malloc(GL1_ATTRIBS * sizeof(*g->stack));
    if (!g->stack) return false;
    for (int i = 0; i < GL1_TEXTURES; i++) fresh(&g->tex[i]);
    g->unpack = 4;
    g->changed = true;
    for (int i = 0; i < 4; i++) s->cur.color[i] = s->cur.raster_color[i] = 1;
    s->cur.normal[2] = 1;
    s->cur.raster_ok = true;
    s->point.size = s->line.width = 1;
    s->line.factor = 1;
    s->line.pattern = 0xffff;
    s->poly.cull = 2;
    s->poly.front = 0x0901;
    s->poly.mode[0] = s->poly.mode[1] = 0x1B02;
    for (int k = 0; k < 8; k++) {
        gl1_light_t *l = &s->light.l[k];
        l->amb[3] = 1;
        for (int i = 0; i < 4; i++) l->diff[i] = l->spec[i] = k == 0 || i == 3;
        l->pos[2] = 1;
        l->dir[2] = -1;
        l->cut = 180;
        l->att[0] = 1;
    }
    for (int k = 0; k < 2; k++) {
        gl1_mat_t *m = &s->light.m[k];
        for (int i = 0; i < 4; i++) { m->amb[i] = i < 3 ? .2f : 1; m->diff[i] = i < 3 ? .8f : 1; m->spec[i] = m->emis[i] = i == 3; }
    }
    for (int i = 0; i < 4; i++) s->light.ambient[i] = i < 3 ? .2f : 1;
    s->light.track = s->light.track_face = 3;
    s->fog.mode = 0x0800;
    s->fog.density = s->fog.end = 1;
    s->depth.func = 1;
    s->depth.mask = true;
    s->depth.clear = 1;
    s->color.src = CZ_V3D_BLEND_ONE;
    s->color.alpha = 7;
    s->tex.env = CZ_V3D_FX_ENV_MODULATE;
    for (int k = 0; k < 2; k++) { s->tex.gen[k] = 0x2400; s->tex.plane[k][0][k] = s->tex.plane[k][1][k] = 1; }
    gl1_window(r, r->w, r->h);
    glViewport(0, 0, r->w, r->h);
    return true;
}
void gl1_close(tgl_run_t *r)
{
    gl1_t *g = &r->gl1;
    if (!g->stack) return;
    gl1_drawn(r);
    for (int i = 0; i < GL1_TEXTURES; i++) if (g->tex[i].hw) cz_v3d_tex_free(g->tex[i].hw);
    for (int i = 0; i < GL1_LISTS; i++) cz_free(g->list[i].at);
    cz_free(g->stack);
    g->stack = NULL;
}
void gl1_begin_frame(tgl_run_t *r) { r->gl1.cleared = false; r->gl1.nbatch = r->gl1.nstrip = 0; r->gl1.changed = true; r->gl1.quick = false; }
void gl1_end_frame(tgl_run_t *r)
{
    if (!r->gl1.cleared) memcpy(r->clear, r->gl1.s.color.clear, sizeof(r->clear));      /* no glClear: as if */
    glClearColor(r->clear[0], r->clear[1], r->clear[2], 1);
}
void gl1_drawn(tgl_run_t *r)
{
    gl1_t *g = &r->gl1;
    while (g->ntrash) cz_v3d_tex_free(g->trash[--g->ntrash]);
    for (int i = 0; i < GL1_TEXTURES; i++) g->tex[i].used = false;
}
