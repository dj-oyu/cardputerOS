/* What a sketch can call: OpenGL 1.x through TinyGL, GLU's two cameras, C math
 * and a few tgl* functions.
 *
 * The functions keep OpenGL's meaning where the TinyGL frontend differs from
 * it: glRotatef() turns counter-clockwise, GL_POSITION points to the light and
 * glViewport() counts y from the bottom. */
#include "run_priv.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RUN ((tgl_run_t *)vm->user)
#define N(name) static void n_##name(tgl_vm_t *vm, const tgl_cell_t *a, tgl_cell_t *ret, u32 nargs, u32 floats)
#define F(n) a[n].f
#define I(n) a[n].i

/* A NaN or an infinity here would reach the GPU's vertex buffer. */
static bool finite_args(tgl_vm_t *vm, const tgl_cell_t *a, int n)
{
    float s = 0;
    for (int i = 0; i < n; i++) s += a[i].f * 0.f;
    if (s == 0) return true;
    tgl_trap(vm, "an argument is not a finite number");
    return false;
}
/* State that must not change between glBegin and glEnd. */
static bool outside(tgl_vm_t *vm)
{
    if (!RUN->in_begin) return true;
    tgl_trap(vm, "not allowed between glBegin and glEnd");
    return false;
}

/* ---- matrices ------------------------------------------------------------------- */
N(glMatrixMode)
{
    if (!outside(vm)) return;
    if (I(0) != GL_MODELVIEW && I(0) != GL_PROJECTION) { tgl_trap(vm, "use GL_MODELVIEW or GL_PROJECTION"); return; }
    RUN->matrix = I(0) == GL_PROJECTION;
    glMatrixMode(I(0));
}
N(glLoadIdentity) { if (outside(vm)) glLoadIdentity(); }
N(glPushMatrix)
{
    if (!outside(vm)) return;
    if (RUN->pushed[RUN->matrix] >= CZ_GL_MATRIX_DEPTH - 1) {
        tgl_trap(vm, "the matrix stack is full (glPushMatrix without glPopMatrix?)");
        return;
    }
    RUN->pushed[RUN->matrix]++;
    glPushMatrix();
}
N(glPopMatrix)
{
    if (!outside(vm)) return;
    if (!RUN->pushed[RUN->matrix]) { tgl_trap(vm, "glPopMatrix without glPushMatrix"); return; }
    RUN->pushed[RUN->matrix]--;
    glPopMatrix();
}
N(glTranslatef) { if (outside(vm) && finite_args(vm, a, 3)) glTranslatef(F(0), F(1), F(2)); }
N(glScalef)     { if (outside(vm) && finite_args(vm, a, 3)) glScalef(F(0), F(1), F(2)); }
N(glRotatef)    { if (outside(vm) && finite_args(vm, a, 4)) glRotatef(-F(0), F(1), F(2), F(3)); }
N(glFrustum)
{
    if (!outside(vm) || !finite_args(vm, a, 6)) return;
    if (F(0) == F(1) || F(2) == F(3) || F(4) <= 0 || F(5) <= F(4)) { tgl_trap(vm, "bad view volume (0 < near < far)"); return; }
    glFrustum(F(0), F(1), F(2), F(3), F(4), F(5));
}
N(glOrtho)
{
    if (!outside(vm) || !finite_args(vm, a, 6)) return;
    if (F(0) == F(1) || F(2) == F(3) || F(4) == F(5)) { tgl_trap(vm, "bad view volume (two sides are equal)"); return; }
    glOrtho(F(0), F(1), F(2), F(3), F(4), F(5));
}
N(gluPerspective)
{
    if (!outside(vm) || !finite_args(vm, a, 4)) return;
    if (F(0) <= 0 || F(0) >= 180 || F(1) <= 0 || F(2) <= 0 || F(3) <= F(2)) {
        tgl_trap(vm, "bad view (0 < fovy < 180 degrees, aspect > 0, 0 < near < far)");
        return;
    }
    const float t = F(2) * tanf(F(0) * (3.14159265f / 360.f));
    glFrustum(-t * F(1), t * F(1), -t, t, F(2), F(3));
}
static bool unit(float *v)
{
    const float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 1e-9f) || !isfinite(l)) return false;
    for (int i = 0; i < 3; i++) v[i] /= l;
    return true;
}
static void cross(float *r, const float *a, const float *b)
{
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
}
N(gluLookAt)
{
    if (!outside(vm) || !finite_args(vm, a, 9)) return;
    float f[3] = { F(3) - F(0), F(4) - F(1), F(5) - F(2) }, up[3] = { F(6), F(7), F(8) }, s[3], u[3];
    cross(s, f, up);
    if (!unit(f) || !unit(s)) { tgl_trap(vm, "the camera's direction and up vector are parallel or zero"); return; }
    cross(s, f, up);
    unit(s);
    cross(u, s, f);
    const float m[16] = { s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0, 0, 0, 0, 1 };
    glMultMatrixf(m);
    glTranslatef(-F(0), -F(1), -F(2));
}
static bool matrix_arg(tgl_vm_t *vm, u32 addr, float *m)
{
    const void *q = tgl_mem(vm, addr, 64);
    if (!q || !outside(vm)) return false;
    memcpy(m, q, 64);
    return finite_args(vm, (const tgl_cell_t *)(const void *)m, 16);
}
N(glLoadMatrixf) { float m[16]; if (matrix_arg(vm, a[0].u, m)) glLoadMatrixf(m); }
N(glMultMatrixf) { float m[16]; if (matrix_arg(vm, a[0].u, m)) glMultMatrixf(m); }
N(glViewport)
{
    if (!outside(vm)) return;
    if (I(2) <= 0 || I(3) <= 0 || I(2) > 2048 || I(3) > 2048 || abs(I(0)) > 2048 || abs(I(1)) > 2048) {
        tgl_trap(vm, "bad viewport");
        return;
    }
    glViewport(I(0), RUN->h - I(1) - I(3), I(2), I(3));
}

/* ---- state ------------------------------------------------------------------------ */
static float clamp01(float v) { return v > 0 ? v < 1 ? v : 1 : 0; }
N(glClearColor)
{
    if (!finite_args(vm, a, 4)) return;
    for (int i = 0; i < 3; i++) RUN->clear[i] = clamp01(F(i));
    glClearColor(RUN->clear[0], RUN->clear[1], RUN->clear[2], F(3));
}
N(glClear) { glClear(a[0].u); }
static bool cap(tgl_vm_t *vm, int c)
{
    if (!outside(vm)) return false;
    if (c == GL_DEPTH_TEST || c == GL_CULL_FACE || c == GL_LIGHTING || c == GL_LIGHT0) return true;
    /* normals are always normalized, and the colour is the material */
    if (c != TGL_GL_NORMALIZE && c != TGL_GL_COLOR_MATERIAL) tgl_trap(vm, "TinyGL has no such capability");
    return false;
}
N(glEnable)  { if (cap(vm, I(0))) glEnable(I(0)); }
N(glDisable) { if (cap(vm, I(0))) glDisable(I(0)); }
N(glLightfv)
{
    float v[4] = { 0, 0, 0, 1 };
    const void *q = tgl_mem(vm, a[2].u, 16);
    if (!q || !outside(vm)) return;
    memcpy(v, q, 16);
    if (I(0) != GL_LIGHT0) { tgl_trap(vm, "TinyGL has one light, GL_LIGHT0"); return; }
    if (I(1) != GL_AMBIENT && I(1) != GL_DIFFUSE && I(1) != GL_POSITION) {
        tgl_trap(vm, "use GL_AMBIENT, GL_DIFFUSE or GL_POSITION");
        return;
    }
    if (!finite_args(vm, (const tgl_cell_t *)(const void *)v, 4)) return;
    if (I(1) == GL_POSITION) {
        /* The frontend wants the direction the light shines along, unit
         * length.  A positional light shines from its place to the eye. */
        const float w = v[3];
        if (w == 0 && !unit(v)) { tgl_trap(vm, "the light has no direction"); return; }
        for (int i = 0; i < 3; i++) v[i] = -v[i];
        v[3] = -w;
        if (w != 0) {
            glLightfv(GL_LIGHT0, GL_POSITION, v);
            cz_gl_normalize_light(RUN->gl);
            return;
        }
    }
    glLightfv(I(0), I(1), v);
}
N(nothing) { }

/* ---- geometry ----------------------------------------------------------------------- */
N(glBegin)
{
    int mode = I(0);
    if (RUN->in_begin) { tgl_trap(vm, "glBegin inside glBegin (glEnd is missing)"); return; }
    if (mode == TGL_GL_POLYGON) mode = GL_TRIANGLE_FAN;
    if (mode == TGL_GL_QUAD_STRIP) mode = GL_TRIANGLE_STRIP;
    if (mode != GL_TRIANGLES && mode != GL_TRIANGLE_STRIP && mode != GL_TRIANGLE_FAN && mode != GL_QUADS) {
        tgl_trap(vm, "TinyGL draws triangles and quads only (no lines or points)");
        return;
    }
    RUN->in_begin = true;
    glBegin(mode);
}
N(glEnd)
{
    if (!RUN->in_begin) { tgl_trap(vm, "glEnd without glBegin"); return; }
    RUN->in_begin = false;
    glEnd();
}
static void vertex(tgl_vm_t *vm, float x, float y, float z)
{
    if (!RUN->in_begin) { tgl_trap(vm, "glVertex outside glBegin and glEnd"); return; }
    if ((x + y + z) * 0.f != 0) { tgl_trap(vm, "an argument is not a finite number"); return; }
    glVertex3f(x, y, z);
}
N(glVertex3f) { vertex(vm, F(0), F(1), F(2)); }
N(glVertex2f) { vertex(vm, F(0), F(1), 0); }
N(glVertex3fv) { float v[3]; const void *q = tgl_mem(vm, a[0].u, 12); if (q) { memcpy(v, q, 12); vertex(vm, v[0], v[1], v[2]); } }
static void normal(tgl_vm_t *vm, float x, float y, float z)
{
    if ((x + y + z) * 0.f != 0) { tgl_trap(vm, "an argument is not a finite number"); return; }
    glNormal3f(x, y, z);
}
N(glNormal3f) { normal(vm, F(0), F(1), F(2)); }
N(glNormal3fv) { float v[3]; const void *q = tgl_mem(vm, a[0].u, 12); if (q) { memcpy(v, q, 12); normal(vm, v[0], v[1], v[2]); } }
N(glColor3f) { glColor3f(clamp01(F(0)), clamp01(F(1)), clamp01(F(2))); }
N(glColor3fv) { float v[3]; const void *q = tgl_mem(vm, a[0].u, 12); if (q) { memcpy(v, q, 12); glColor3f(clamp01(v[0]), clamp01(v[1]), clamp01(v[2])); } }
N(glColor3ub) { glColor3f((float)(a[0].u & 255u) / 255.f, (float)(a[1].u & 255u) / 255.f, (float)(a[2].u & 255u) / 255.f); }

/* The driver's ray tracers: the uniforms are checked and kept until the frame ends. */
N(tglShader)
{
    const u32 id = a[0].u, want = id == CZ_V3D_FS_RAYTRACE ? CZ_V3D_RT_UNIF_COUNT : CZ_V3D_RTH_UNIF_COUNT;
    if (!outside(vm)) return;
    if (id != CZ_V3D_FS_RAYTRACE && id != CZ_V3D_FS_RAYTRACE_HEAVY) { tgl_trap(vm, "tglShader: the shaders are 2 and 3"); return; }
    if (a[2].u != want) { tgl_trap(vm, "tglShader: shader %d takes %d uniforms", (int)id, (int)want); return; }
    const void *q = tgl_mem(vm, a[1].u, want * 4u);
    if (!q) return;
    memcpy(RUN->uniforms, q, want * 4u);
    if (!finite_args(vm, RUN->uniforms, (int)want)) return;
    if (id == CZ_V3D_FS_RAYTRACE_HEAVY) {   /* loop counts: they decide whether the GPU comes back */
        static const u8 at[4] = { CZ_V3D_RTH_U_NSPH, CZ_V3D_RTH_U_NSAMP, CZ_V3D_RTH_U_NBOUNCE, CZ_V3D_RTH_U_FOG_STEPS };
        static const u8 most[4] = { CZ_V3D_RTH_MAX_SPHERES, CZ_V3D_RTH_MAX_SAMPLES, CZ_V3D_RTH_MAX_BOUNCES, 64 };
        for (int i = 0; i < 4; i++) {
            const float v = RUN->uniforms[at[i]].f;
            if (v < 1 || v > (float)most[i] || v != floorf(v)) {
                tgl_trap(vm, "tglShader: uniform %d must be 1..%d", at[i], most[i]);
                return;
            }
        }
    }
    RUN->shader = id;
    ret->i = RUN->gpu ? 0 : -CZ_ENODEV;
}

/* ---- C ---------------------------------------------------------------------------------- */
#define MATH1(name) N(name) { ret->f = name(F(0)); }
#define MATH2(name) N(name) { ret->f = name(F(0), F(1)); }
MATH1(sinf) MATH1(cosf) MATH1(tanf) MATH1(asinf) MATH1(acosf) MATH1(atanf) MATH1(sqrtf) MATH1(expf) MATH1(logf)
MATH1(fabsf) MATH1(floorf) MATH1(ceilf) MATH1(roundf)
MATH2(atan2f) MATH2(powf) MATH2(fmodf) MATH2(fminf) MATH2(fmaxf)
N(abs) { ret->u = I(0) < 0 ? 0u - a[0].u : a[0].u; }
N(rand)
{
    u32 x = RUN->seed;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    RUN->seed = x;
    ret->u = x >> 1;
}
N(srand) { RUN->seed = a[0].u * 2654435761u ^ 0x9e3779b9u; if (!RUN->seed) RUN->seed = 1; }
N(memset) { void *d = tgl_mem(vm, a[0].u, a[2].u); if (d) memset(d, I(1), a[2].u); }
N(memcpy)
{
    void *d = tgl_mem(vm, a[0].u, a[2].u);
    const void *s = d ? tgl_mem(vm, a[1].u, a[2].u) : NULL;
    if (s) memmove(d, s, a[2].u);
}
static const char *text(tgl_vm_t *vm, u32 addr)
{
    const char *s = tgl_mem(vm, addr, 1);
    if (s && !memchr(s, 0, vm->size - addr)) { tgl_trap(vm, "the string has no end"); return NULL; }
    return s;
}
N(strlen) { const char *s = text(vm, a[0].u); if (s) ret->u = (u32)strlen(s); }

static void out(tgl_run_t *r, const char *s, size_t n) { if (r->host.print && n) r->host.print(r->host.user, s, n); }
N(printf)
{
    const char *f = text(vm, a[0].u);
    u32 k = 1;
    while (f && *f) {
        const char *p = strchr(f, '%');
        if (!p) { out(RUN, f, strlen(f)); return; }
        out(RUN, f, (size_t)(p - f));
        const char *q = p + 1;
        if (*q == '%') { out(RUN, "%", 1); f = q + 1; continue; }
        /* flags, width and precision: at most 2 digits each */
        q += strspn(q, "-+ 0#");
        int digits = 0;
        while (*q >= '0' && *q <= '9') { q++; digits++; }
        bool ok = digits <= 2;
        if (*q == '.') { digits = 0; q++; while (*q >= '0' && *q <= '9') { q++; digits++; } ok = ok && digits <= 2; }
        const size_t head = (size_t)(q - p);
        while (*q == 'l' || *q == 'h') q++;
        char spec[16], buf[176];
        if (!ok || head > 12 || !*q || !strchr("dixXucsfgeFGE", *q)) { tgl_trap(vm, "printf: unsupported format"); return; }
        if (k >= nargs) { tgl_trap(vm, "printf: more formats than arguments"); return; }
        memcpy(spec, p, head);
        spec[head] = *q;
        spec[head + 1] = 0;
        const bool real = floats >> k & 1;
        const tgl_cell_t v = a[k++];
        int n = 0;
        if (*q == 's') {
            const char *s = real ? NULL : text(vm, v.u);
            if (!s) { tgl_trap(vm, "printf: %%s needs a string"); return; }
            if (head == 1) { out(RUN, s, strlen(s)); f = q + 1; continue; }
            n = snprintf(buf, sizeof(buf), spec, s);
        } else if (strchr("fgeFGE", *q)) n = snprintf(buf, sizeof(buf), spec, (double)(real ? v.f : (float)v.i));
        else {
            const i32 i = !real ? v.i : v.f != v.f ? 0 : v.f <= -2147483648.f ? INT32_MIN : v.f >= 2147483648.f ? INT32_MAX : (i32)v.f;
            n = snprintf(buf, sizeof(buf), spec, i);
        }
        out(RUN, buf, n < 0 ? 0 : CZ_MIN((size_t)n, sizeof(buf) - 1));
        f = q + 1;
    }
}

/* ---- the device ------------------------------------------------------------------------------ */
N(tglTime) { ret->f = RUN->t; }
N(tglDelta) { ret->f = RUN->dt; }
N(tglFrame) { ret->u = RUN->m.frames; }
N(tglWidth) { ret->i = RUN->w; }
N(tglHeight) { ret->i = RUN->h; }
N(tglKey) { ret->i = (RUN->keys & a[0].u) != 0; }
N(tglFps) { RUN->fps = CZ_CLAMP(I(0), 1, 60); }

#define E(name, sig, decl) { #name, sig, decl, n_##name }
#define Z(name, sig, decl) { #name, sig, decl, n_nothing }
#define M1(name) { #name, "ff", "float " #name "(float x)", n_##name }
#define M2(name, args) { #name, "fff", "float " #name "(" args ")", n_##name }
const tgl_native_t tgl_natives[] = {
    E(glBegin, "vi", "void glBegin(int mode)"),
    E(glEnd, "v", "void glEnd(void)"),
    E(glVertex3f, "vfff", "void glVertex3f(float x, float y, float z)"),
    E(glVertex2f, "vff", "void glVertex2f(float x, float y)"),
    E(glVertex3fv, "vp", "void glVertex3fv(const float *v)"),
    E(glNormal3f, "vfff", "void glNormal3f(float x, float y, float z)"),
    E(glNormal3fv, "vp", "void glNormal3fv(const float *v)"),
    E(glColor3f, "vfff", "void glColor3f(float r, float g, float b)"),
    E(glColor3fv, "vp", "void glColor3fv(const float *v)"),
    E(glColor3ub, "vuuu", "void glColor3ub(int r, int g, int b)"),
    { "glColor4f", "vffff", "void glColor4f(float r, float g, float b, float a)", n_glColor3f },
    E(glMatrixMode, "vi", "void glMatrixMode(int mode)"),
    E(glLoadIdentity, "v", "void glLoadIdentity(void)"),
    E(glPushMatrix, "v", "void glPushMatrix(void)"),
    E(glPopMatrix, "v", "void glPopMatrix(void)"),
    E(glTranslatef, "vfff", "void glTranslatef(float x, float y, float z)"),
    E(glRotatef, "vffff", "void glRotatef(float degrees, float x, float y, float z)"),
    E(glScalef, "vfff", "void glScalef(float x, float y, float z)"),
    E(glLoadMatrixf, "vp", "void glLoadMatrixf(const float *m16)"),
    E(glMultMatrixf, "vp", "void glMultMatrixf(const float *m16)"),
    E(glFrustum, "vffffff", "void glFrustum(float l, float r, float b, float t, float near, float far)"),
    E(glOrtho, "vffffff", "void glOrtho(float l, float r, float b, float t, float near, float far)"),
    E(gluPerspective, "vffff", "void gluPerspective(float fovy, float aspect, float near, float far)"),
    E(gluLookAt, "vfffffffff", "void gluLookAt(float ex, float ey, float ez, float cx, float cy, float cz, float ux, float uy, float uz)"),
    E(glViewport, "viiii", "void glViewport(int x, int y, int w, int h)"),
    E(glClearColor, "vffff", "void glClearColor(float r, float g, float b, float a)"),
    E(glClear, "vu", "void glClear(int mask)"),
    E(glEnable, "vi", "void glEnable(int cap)"),
    E(glDisable, "vi", "void glDisable(int cap)"),
    E(glLightfv, "viip", "void glLightfv(int light, int name, const float *v4)"),
    Z(glShadeModel, "vi", "void glShadeModel(int mode)"),
    Z(glFlush, "v", "void glFlush(void)"),
    M1(sinf), M1(cosf), M1(tanf), M1(asinf), M1(acosf), M1(atanf), M1(sqrtf), M1(expf), M1(logf),
    M1(fabsf), M1(floorf), M1(ceilf), M1(roundf),
    M2(atan2f, "float y, float x"), M2(powf, "float x, float y"), M2(fmodf, "float x, float y"),
    M2(fminf, "float a, float b"), M2(fmaxf, "float a, float b"),
    { "sin", "ff", "float sin(float x)", n_sinf }, { "cos", "ff", "float cos(float x)", n_cosf },
    { "tan", "ff", "float tan(float x)", n_tanf }, { "sqrt", "ff", "float sqrt(float x)", n_sqrtf },
    { "pow", "fff", "float pow(float x, float y)", n_powf }, { "fabs", "ff", "float fabs(float x)", n_fabsf },
    { "floor", "ff", "float floor(float x)", n_floorf }, { "fmod", "fff", "float fmod(float x, float y)", n_fmodf },
    { "atan2", "fff", "float atan2(float y, float x)", n_atan2f },
    E(abs, "ii", "int abs(int x)"),
    E(rand, "i", "int rand(void)"),
    E(srand, "vu", "void srand(unsigned seed)"),
    E(memset, "vwiu", "void memset(void *p, int value, unsigned bytes)"),
    E(memcpy, "vwwu", "void memcpy(void *to, const void *from, unsigned bytes)"),
    E(strlen, "us", "unsigned strlen(const char *s)"),
    E(printf, "vs.", "void printf(const char *format, ...)"),
    E(tglTime, "f", "float tglTime(void)"),
    E(tglDelta, "f", "float tglDelta(void)"),
    E(tglFrame, "i", "int tglFrame(void)"),
    E(tglWidth, "i", "int tglWidth(void)"),
    E(tglHeight, "i", "int tglHeight(void)"),
    E(tglKey, "ii", "int tglKey(int key)"),
    E(tglShader, "iiwi", "int tglShader(int shader, const void *uniforms, int count)"),
    E(tglFps, "vi", "void tglFps(int frames_per_second)"),
};
const u32 tgl_native_count = CZ_ARRAY_SIZE(tgl_natives);

#define C(name) { #name, name }
const tgl_const_t tgl_consts[] = {
    C(GL_TRIANGLES), C(GL_TRIANGLE_STRIP), C(GL_TRIANGLE_FAN), C(GL_QUADS),
    { "GL_QUAD_STRIP", TGL_GL_QUAD_STRIP }, { "GL_POLYGON", TGL_GL_POLYGON },
    { "GL_POINTS", 0 }, { "GL_LINES", 1 }, { "GL_LINE_LOOP", 2 }, { "GL_LINE_STRIP", 3 },
    C(GL_MODELVIEW), C(GL_PROJECTION), C(GL_COLOR_BUFFER_BIT), C(GL_DEPTH_BUFFER_BIT),
    C(GL_DEPTH_TEST), C(GL_CULL_FACE), C(GL_LIGHTING), C(GL_LIGHT0),
    { "GL_NORMALIZE", TGL_GL_NORMALIZE }, { "GL_COLOR_MATERIAL", TGL_GL_COLOR_MATERIAL },
    C(GL_AMBIENT), C(GL_DIFFUSE), C(GL_POSITION), { "GL_SMOOTH", 0x1D01 }, { "GL_FLAT", 0x1D00 },
    { "KEY_LEFT", TGL_KEY_LEFT }, { "KEY_RIGHT", TGL_KEY_RIGHT }, { "KEY_UP", TGL_KEY_UP },
    { "KEY_DOWN", TGL_KEY_DOWN }, { "KEY_ENTER", TGL_KEY_ENTER }, { "RAND_MAX", 0x7fffffff },
};
const u32 tgl_const_count = CZ_ARRAY_SIZE(tgl_consts);

const tgl_api_t *tgl_api(int i)
{
    static tgl_api_t e;
    if (i < 0) return NULL;
    if ((u32)i < tgl_native_count) { e = (tgl_api_t){ tgl_natives[i].name, tgl_natives[i].decl }; return &e; }
    i -= (int)tgl_native_count;
    if ((u32)i < tgl_const_count) { e = (tgl_api_t){ tgl_consts[i].name, tgl_consts[i].name }; return &e; }
    return NULL;
}
