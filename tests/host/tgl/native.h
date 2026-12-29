/* The example sketches as ordinary C: gcc compiles the same source, and the
 * GL calls go to the same functions as the sketch's (tgl_natives). */
#include "../../../lib/tgl/run_priv.h"
#include <math.h>
#include <stdio.h>
static tgl_run_t *nat;
static tgl_cell_t nat_call(const char *name, tgl_cell_t *a, u32 n)
{
    static tgl_cell_t none;
    tgl_cell_t r = none;
    for (u32 i = 0; i < tgl_native_count; i++)
        if (!__builtin_strcmp(name, tgl_natives[i].name)) { tgl_natives[i].fn(&nat->vm, a, &r, n, 0); return r; }
    __builtin_abort();
}
static inline tgl_cell_t nat_f(float f) { return (tgl_cell_t){ .f = f }; }
static inline tgl_cell_t nat_i(int i) { return (tgl_cell_t){ .i = i }; }
/* pointers: the values travel through the sketch memory's first bytes */
static tgl_cell_t nat_p(const float *p, int n) { __builtin_memcpy(nat->vm.mem + TGL_NULL, p, (size_t)n * 4); return (tgl_cell_t){ .u = TGL_NULL }; }
#define NAT(name, ...) nat_call(#name, (tgl_cell_t[]){ __VA_ARGS__ }, sizeof((tgl_cell_t[]){ __VA_ARGS__ }) / 4)
#define glEnable(a) NAT(glEnable, nat_i(a))
#define glDisable(a) NAT(glDisable, nat_i(a))
#define glBegin(a) NAT(glBegin, nat_i(a))
#define glEnd() NAT(glEnd, nat_i(0))
#define glClear(a) NAT(glClear, nat_i(a))
#define glMatrixMode(a) NAT(glMatrixMode, nat_i(a))
#define glLoadIdentity() NAT(glLoadIdentity, nat_i(0))
#define glClearColor(a, b, c, d) NAT(glClearColor, nat_f(a), nat_f(b), nat_f(c), nat_f(d))
#define glVertex3f(a, b, c) NAT(glVertex3f, nat_f(a), nat_f(b), nat_f(c))
#define glColor3f(a, b, c) NAT(glColor3f, nat_f(a), nat_f(b), nat_f(c))
#define glTranslatef(a, b, c) NAT(glTranslatef, nat_f(a), nat_f(b), nat_f(c))
#define glRotatef(a, b, c, d) NAT(glRotatef, nat_f(a), nat_f(b), nat_f(c), nat_f(d))
#define glVertex3fv(p) NAT(glVertex3fv, nat_p(p, 3))
#define glNormal3fv(p) NAT(glNormal3fv, nat_p(p, 3))
#define glColor3fv(p) NAT(glColor3fv, nat_p(p, 3))
#define glLightfv(a, b, p) NAT(glLightfv, nat_i(a), nat_i(b), nat_p(p, 4))
#define glLightModelfv(a, p) NAT(glLightModelfv, nat_i(a), nat_p(p, 4))
#define gluPerspective(a, b, c, d) NAT(gluPerspective, nat_f(a), nat_f(b), nat_f(c), nat_f(d))
#define glFrustum(a, b, c, d, e, f) NAT(glFrustum, nat_f(a), nat_f(b), nat_f(c), nat_f(d), nat_f(e), nat_f(f))
#define gluLookAt(a, b, c, d, e, f, g, h, i) NAT(gluLookAt, nat_f(a), nat_f(b), nat_f(c), nat_f(d), nat_f(e), nat_f(f), nat_f(g), nat_f(h), nat_f(i))
#undef GL_LIGHTING                      /* cz/gl.h has a value of its own    */
#define GL_LIGHTING 0x0B50
#ifndef GL_COLOR_MATERIAL
#define GL_COLOR_MATERIAL 0x0B57
#endif
#ifndef GL_LIGHT_MODEL_AMBIENT
#define GL_LIGHT_MODEL_AMBIENT 0x0B53
#endif
#define tglWidth() 320
#define tglHeight() 170
#define tglFps(n) ((void)0)
#define tglKey(k) 0
#define KEY_UP 0
#define KEY_DOWN 0
#define setup NAT_NAME(setup)
#define draw NAT_NAME(draw)
#define NAT_JOIN(a, b) a##_##b
#define NAT_JOIN2(a, b) NAT_JOIN(a, b)
#define NAT_NAME(x) NAT_JOIN2(SKETCH, x)
void NAT_JOIN2(SKETCH, bind)(tgl_run_t *r) { nat = r; }
