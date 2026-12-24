/* Draws a program of the directory above with the system's OpenGL (Mesa, EGL
 * without a window): the picture lib/tgl is measured against.  GLUT, GLU's
 * shapes and rand() are lib/tgl's own, so only OpenGL differs.
 * PROGRAM OUT.ppm FRAMES; built by make.sh. */
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#undef GL_TEXTURE
#include "../../../../../lib/tgl/natives.h"
#include <cz/gfx.h>
typedef int GLUquadric;
#define glGetFloatv ours_GetFloatv
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
/* the real functions, by hand: cz/gl.h and GL/gl.h do not mix */
#define REAL(r, n, ...) static r (*r_##n) __VA_ARGS__;
#define LIST REAL(void, glBegin, (int)) REAL(void, glEnd, (void)) REAL(void, glVertex3f, (float, float, float)) REAL(void, glNormal3f, (float, float, float)) \
  REAL(void, glTexCoord2f, (float, float)) REAL(void, glTranslatef, (float, float, float)) REAL(void, glBitmap, (int, int, float, float, float, float, const u8 *)) \
  REAL(void, glPixelStorei, (int, int)) REAL(void, glViewport, (int, int, int, int)) REAL(void, glScissor, (int, int, int, int)) REAL(void, glFinish, (void)) \
  REAL(void, glReadPixels, (int, int, int, int, int, int, void *)) REAL(int, glGetError, (void)) REAL(void, glGetIntegerv, (int, int *)) REAL(const char *, glGetString, (int)) \
  REAL(void, glFrustum, (double, double, double, double, double, double)) REAL(void, glOrtho, (double, double, double, double, double, double)) \
  REAL(void, glMultMatrixf, (const float *)) REAL(void, glClear, (unsigned)) REAL(void, glEnable, (unsigned))
LIST
static tgl_run_t run;
#define W 320
#define H 170
void gl1_glBegin(tgl_vm_t *vm, int m) { r_glBegin(m); }
void gl1_glEnd(tgl_vm_t *vm) { r_glEnd(); }
void gl1_glVertex(tgl_vm_t *vm, float x, float y, float z) { r_glVertex3f(x, y, z); }
void gl1_glNormal(tgl_vm_t *vm, float x, float y, float z) { r_glNormal3f(x, y, z); }
void gl1_glTexCoord(tgl_vm_t *vm, float s, float t) { r_glTexCoord2f(s, t); }
void gl1_glTranslate(tgl_vm_t *vm, float x, float y, float z) { r_glTranslatef(x, y, z); }
void gl1_raster_move(tgl_vm_t *vm, float x, float y) { r_glBitmap(0, 0, 0, 0, x, y, NULL); }
void gl1_glyph(tgl_vm_t *vm, int big, int ch)
{
    const cz_font_t *f = big ? &cz_font_8x16 : &cz_font_6x8;
    u8 up[16];
    for (int i = 0; i < f->height; i++) up[i] = ch < f->first || ch > f->last ? 0 : f->bitmap[(ch - f->first) * f->height + f->height - 1 - i];
    int a; r_glGetIntegerv(0x0CF5, &a);
    r_glPixelStorei(0x0CF5, 1);
    r_glBitmap(8, f->height, 0, big ? 4 : 1, big ? 7 : 6, 0, up);
    r_glPixelStorei(0x0CF5, a);
}
void gl1_window(tgl_run_t *r, int w, int h)
{
    gl1_t *g = &r->gl1;
    g->win[0] = w; g->win[1] = h;
    g->scale = fminf((float)W / w, (float)H / h);
    g->at[0] = (W - w * g->scale) / 2; g->at[1] = (H - h * g->scale) / 2;
}
static void place(int x, int y, int w, int h, int *o)
{
    const gl1_t *g = &run.gl1;
    o[0] = lrintf(x * g->scale + g->at[0]); o[2] = lrintf((x + w) * g->scale + g->at[0]) - o[0];
    o[1] = lrintf(y * g->scale + g->at[1]); o[3] = lrintf((y + h) * g->scale + g->at[1]) - o[1];
}
void ref_viewport(int x, int y, int w, int h) { int o[4]; place(x, y, w, h, o); r_glViewport(o[0], o[1], o[2], o[3]); }
void ref_scissor(int x, int y, int w, int h) { int o[4]; place(x, y, w, h, o); r_glScissor(o[0], o[1], o[2], o[3]); }
void gluPerspective(double fovy, double aspect, double n, double f) { const double t = n * tan(fovy * M_PI / 360); r_glFrustum(-t * aspect, t * aspect, -t, t, n, f); }
static void (*r_mip)(int, int, int); 
int gluBuild2DMipmaps(int t, int in, int w, int h, int f, int ty, const void *p)
{
    void (*img)(int, int, int, int, int, int, int, int, const void *) = (void *)eglGetProcAddress("glTexImage2D");
    void (*gen)(int) = (void *)eglGetProcAddress("glGenerateMipmap");
    img(t, 0, in, w, h, 0, f, ty, p); gen(t); return 0;
}
void gluOrtho2D(double l, double r, double b, double t) { r_glOrtho(l, r, b, t, -1, 1); }
void gluLookAt(double ex, double ey, double ez, double cx, double cy, double cz, double ux, double uy, double uz)
{
    double f[3] = { cx - ex, cy - ey, cz - ez }, l = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (int i = 0; i < 3; i++) f[i] /= l;
    double s[3] = { f[1] * uz - f[2] * uy, f[2] * ux - f[0] * uz, f[0] * uy - f[1] * ux };
    l = sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    for (int i = 0; i < 3; i++) s[i] /= l;
    double u[3] = { s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0] };
    float m[16] = { s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0, 0, 0, 0, 1 };
    r_glMultMatrixf(m);
    r_glTranslatef(-ex, -ey, -ez);
}
/* lib/tgl draws no soft edges; it always scales normals to length 1 */
void ref_enable(unsigned cap) { if (cap != 0x0B20 && cap != 0x0B41) r_glEnable(cap); }
N(rand); N(srand); N(__event);
int ref_rand(void) { tgl_cell_t r; tgl_n_rand(&run.vm, NULL, &r, 0, 0); return r.i; }
void ref_srand(unsigned s) { tgl_cell_t a = { .u = s }, r; tgl_n_srand(&run.vm, &a, &r, 0, 0); }
#define X(name, sig, decl, direct, inl, does) N(does);
TGL_GLUT_API(X)
#undef X
N(tgl_gl_nothing) { }
#include "wrap.inc"
/* the few functions of the VM that glut.c and clib.c call */
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>
void tgl_trap(tgl_vm_t *vm, const char *f, ...) { if (vm->trapped) return; vm->trapped = true; va_list a; va_start(a, f); vsnprintf(vm->err.msg, 120, f, a); va_end(a); }
void *tgl_mem(tgl_vm_t *vm, u32 a, u32 n) { return (void *)(uintptr_t)a; }
void tgl_exit(tgl_vm_t *vm) { exit(0); }
void *cz_malloc(size_t n) { return malloc(n); }
void cz_free(void *p) { free(p); }
u64 cz_time_us(void) { return 0; }
size_t shim_strlcpy(char *d, const char *s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
bool tgl_finite(tgl_vm_t *vm, const tgl_cell_t *a, int n) { return true; }
extern int sketch_main(int, char **) __attribute__((weak));
extern void setup(void) __attribute__((weak)), init(void) __attribute__((weak)), draw(float) __attribute__((weak)), display(float) __attribute__((weak));
int main(int argc, char **argv)
{
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(d, NULL, NULL)) { fprintf(stderr, "no EGL\n"); return 1; }
    eglBindAPI(EGL_OPENGL_API);
    const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_NONE };
    const EGLint sa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    EGLConfig cfg; EGLint n;
    if (!eglChooseConfig(d, ca, &cfg, 1, &n) || !n) { fprintf(stderr, "no config\n"); return 1; }
    EGLSurface s = eglCreatePbufferSurface(d, cfg, sa);
    EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, NULL);
    if (!eglMakeCurrent(d, s, s, c)) { fprintf(stderr, "no context %x\n", eglGetError()); return 1; }
#undef REAL
#define REAL(r, n, ...) r_##n = (void *)eglGetProcAddress(#n);
    LIST
    r_glEnable(0x0BA1);         /* GL_NORMALIZE */
    tgl_prog_t prog = { .glut = true };
    run.prog = &prog; run.w = W; run.h = H; run.seed = 1; run.vm.user = &run; run.vm.p = &prog;
    gl1_window(&run, W, H);
    run.gl1.s.poly.front = 0x0901;
    static char name[] = "sketch"; char *av[] = { name, NULL };
    if (!sketch_main) {
        if (setup) setup(); else if (init) init();
        for (int i = 0; i < atoi(argv[2]); i++) { run.t = i / 30.f; (draw ? draw : display)(run.t); }
        goto done;
    }
    sketch_main(1, av);
    if (!run.glut.reshape) ref_viewport(0, 0, run.gl1.win[0], run.gl1.win[1]);
    for (int i = 0; i < atoi(argv[2]) && !run.vm.trapped; i++) {
        run.t = i / 30.f;
        tgl_glut_frame(&run);
        for (;;) {
            tgl_cell_t a = { 0 }, r;
            int v[7];
            for (int k = 0; k < 6; k++) { a.i = k; tgl_n___event(&run.vm, &a, &r, 0, 0); v[k] = r.i; if (!k && !v[0]) break; }
            if (!v[0]) break;
            void *f = (void *)(uintptr_t)(u32)v[1];
            if (v[0] == 1) ((void (*)(void))f)(); else if (v[0] == 2) ((void (*)(int))f)(v[2]);
            else if (v[0] == 3) ((void (*)(int, int))f)(v[2], v[3]); else ((void (*)(int, int, int))f)(v[2], v[3], v[4]);
        }
    }
done:;
    const int e = r_glGetError();
    if (e) fprintf(stderr, "GL error %x\n", e);
    if (run.vm.trapped) fprintf(stderr, "trap %s\n", run.vm.err.msg);
    static u8 px[W * H * 3];
    r_glPixelStorei(0x0D05, 1);
    r_glReadPixels(0, 0, W, H, 0x1907, 0x1401, px);
    FILE *o = fopen(argv[1], "wb");
    fprintf(o, "P6 %d %d 255\n", W, H);
    for (int y = H - 1; y >= 0; y--) fwrite(px + y * W * 3, 3, W, o);
    fclose(o);
}
