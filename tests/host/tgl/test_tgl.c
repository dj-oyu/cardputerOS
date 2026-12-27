/* The sketch language, its checks, OpenGL's directions, and random damage.
 * The host compares the register VM with the stack VM (ref.c).  lib/tgl/
 * selftest_tgl.c compiles this file into the kernel, where the same programs
 * compare the machine code (jit.c) with the register VM. */
#include "../../../lib/tgl/run_priv.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static char out[4096];
static size_t out_n;
static void print(void *u, const char *s, size_t n) { for (size_t i = 0; i < n && out_n + 1 < sizeof(out); i++) out[out_n++] = s[i]; out[out_n] = 0; }
static const tgl_host_t host = { .print = print, .frame_limit_ms = 300 };
static tgl_error_t err;

#ifndef __CARDPUTER_OS__
extern long shim_blocks, shim_fail;
/* tests/host/tgl/ref.c: the same with the stack interpreter */
tgl_run_t *ref_run_open(const char *src, size_t len, int w, int h, const tgl_host_t *host, tgl_error_t *err);
int ref_run_frame(tgl_run_t *r, float t, u32 keys, tgl_error_t *err);
void ref_run_close(tgl_run_t *r);
const u16 *ref_run_pixels(tgl_run_t *r);

/* One sketch in both interpreters: same output, same error, same variables,
 * same data for the GPU. */
static int compared;
static bool both(const char *src, size_t n, const tgl_host_t *h)
{
    static char first[sizeof(out)];
    tgl_error_t e2 = { 0 };
    err = e2;
    out_n = 0;
    out[0] = 0;
    tgl_run_t *r = tgl_run_open(src, n, 320, 170, h, &err);
    bool ok = r != NULL;
    for (int i = 0; ok && i < 2; i++) ok = !tgl_run_frame(r, 0.5f + (float)i, 0, &err);
    memcpy(first, out, sizeof(first));
    out_n = 0;
    out[0] = 0;
    tgl_run_t *q = ref_run_open(src, n, 320, 170, h, &e2);
    bool ok2 = q != NULL;
    for (int i = 0; ok2 && i < 2; i++) ok2 = !ref_run_frame(q, 0.5f + (float)i, 0, &e2);
    /* a time limit stops the two at different places */
    if (!strstr(err.msg, "too long") && !strstr(e2.msg, "too long")) {
        compared++;
        const char *why = ok != ok2 || err.line != e2.line || strcmp(err.msg, e2.msg) ? "error" : strcmp(first, out) ? "output" : NULL;
        /* a wild pointer may have read the frame, where temporaries differ */
        const bool wild = strstr(err.msg, "pointer outside");
        if (!why && r && !wild && memcmp(r->vm.mem, q->vm.mem, TGL_NULL + r->prog->ndata)) why = "variables";
        if (!why && ok && memcmp(tgl_run_pixels(r), ref_run_pixels(q), 320 * 170 * 2)) why = "picture";
        if (!why && ok) {
            cz_gl_frame_info_t a, b;
            cz_gl_frame_info(r->gl, &a);
            cz_gl_frame_info(q->gl, &b);
            if (a.num_verts != b.num_verts || a.num_draws != b.num_draws || memcmp(a.verts, b.verts, a.num_verts * sizeof(*a.verts)) ||
                memcmp(a.draws, b.draws, a.num_draws * sizeof(*a.draws))) why = "vertices";
        }
        CHECK(!why, "%s differs: %d:%d \"%s\" \"%.80s\", stack code %d:%d \"%s\" \"%.80s\"\n%.*s", why, err.line, err.col, err.msg, first,
              e2.line, e2.col, e2.msg, out, (int)n, src);
    }
    tgl_run_close(r);
    ref_run_close(q);
    memcpy(out, first, sizeof(out));
    return ok;
}

#else
static int compared, undefined;
static u32 crc(u32 h, const void *p, size_t n) { for (const u8 *b = p; n--; b++) h = (h ^ *b) * 16777619u; return h; }
typedef struct { bool ok, wild, native; tgl_error_t err; u32 vars, picture, verts, draws; } seen_t;
static seen_t look(const char *src, size_t n, tgl_host_t h, bool interpret)
{
    seen_t s = { 0 };
    h.interpret = interpret;
    out_n = 0;
    out[0] = 0;
    tgl_run_t *r = tgl_run_open(src, n, 320, 170, &h, &s.err);
    s.ok = r != NULL;
    for (int i = 0; s.ok && i < 2; i++) s.ok = !tgl_run_frame(r, 0.5f + (float)i, 0, &s.err);
    s.wild = strstr(s.err.msg, "pointer outside") != NULL;
    if (r) s.vars = crc(1, r->vm.mem + TGL_NULL, r->prog->ndata), s.native = r->vm.native;
    if (s.ok) {
        cz_gl_frame_info_t f;
        cz_gl_frame_info(r->gl, &f);
        s.picture = crc(1, tgl_run_pixels(r), 320 * 170 * 2);
        s.verts = crc(f.num_verts, f.verts, f.num_verts * sizeof(*f.verts));
        s.draws = crc(f.num_draws, f.draws, f.num_draws * sizeof(*f.draws));
    }
    tgl_run_close(r);
    return s;
}
/* The same in machine code and in the register VM. */
static bool both(const char *src, size_t n, const tgl_host_t *h)
{
    static char first[sizeof(out)];
    const seen_t a = look(src, n, *h, false);
    memcpy(first, out, sizeof(first));
    const seen_t b = look(src, n, *h, true);
    if (!strstr(a.err.msg, "too long") && !strstr(b.err.msg, "too long")) {
        compared++;
        const char *why = a.ok != b.ok || a.err.line != b.err.line || strcmp(a.err.msg, b.err.msg) ? "error" : strcmp(first, out) ? "output" :
            a.vars != b.vars && !a.wild ? "variables" : a.picture != b.picture ? "picture" : a.verts != b.verts || a.draws != b.draws ? "vertices" : NULL;
        if (why && undefined >= 0) undefined++;     /* damaged sketches: counted, looked at by hand */
        else CHECK(!why, "%s differs: %d:%d \"%s\" \"%.80s\", interpreter %d:%d \"%s\" \"%.80s\"\n%.*s", why, a.err.line, a.err.col, a.err.msg, first,
                   b.err.line, b.err.col, b.err.msg, out, (int)n, src);
        if (a.ok) CHECK(a.native && !b.native, "no machine code for\n%.*s", (int)n, src);
    }
    err = a.err;
    memcpy(out, first, sizeof(out));
    return a.ok;
}
#endif

static bool run(const char *src)
{
    both(src, strlen(src), &host);
    out_n = 0;
    out[0] = 0;
    tgl_run_t *r = tgl_run_open(src, strlen(src), 320, 170, &host, &err);
    const bool ok = r && !tgl_run_frame(r, 0.5f, 0, &err);
    tgl_run_close(r);
    return ok;
}
/* body of draw() after some shared declarations; expect: printed text */
static const char *const prelude =
    "typedef struct { float x, y, z; } vec3;\n"
    "struct node { int v; struct node *next; unsigned char tag[3]; vec3 p; };\n"
    "enum { RED, GREEN = 5, BLUE };\n#define N 4\n#define TWO (1 + 1)\n"
    "int g = 7, *gp = &g, table[] = {1, 2, 3}; float ft[N][2] = {{1, 2}, {3}}; const char *names[] = {\"ab\", \"cde\"};\n"
    "int fact(int n) { return n < 2 ? 1 : n * fact(n - 1); }\n"
    "void swap(int *a, int *b) { int t = *a; *a = *b; *b = t; }\n"
    "float dot(const vec3 *a, const vec3 *b) { return a->x * b->x + a->y * b->y + a->z * b->z; }\n"
    "int side(int r) { printf(\"!\"); return r; }\n";
static void prints(const char *body, const char *expect)
{
    static char src[8192];
    snprintf(src, sizeof(src), "%svoid draw(float t)\n{ %s }\n", prelude, body);
    const bool ok = run(src);
    CHECK(ok && !strcmp(out, expect), "%s\n   printed \"%s\", expected \"%s\"%s%s", body, out, expect, ok ? "" : " error: ", ok ? "" : err.msg);
}
static void fails(const char *src, int line, const char *part)
{
    const bool ok = run(src);
    CHECK(!ok && err.line == line && strstr(err.msg, part), "%s\n   %s line %d \"%s\", expected line %d \"%s\"", src, ok ? "ran," : "", err.line, err.msg, line, part);
}

static void language(void)
{
    prints("printf(\"%d %d %d\", 1 + 2 * 3, (1 + 2) * 3, 7 / 2 - 7 % 4);", "7 9 0");
    prints("int a = 7, b = -2; printf(\"%d %d %d %d\", a / b, a % b, a << 2, b >> 1);", "-3 1 28 -1");
    prints("unsigned a = 0; a--; printf(\"%u %d %d\", a, a > 5, -1 < 5); ", "4294967295 1 1");
    prints("float f = 3; int i = 2; printf(\"%.2f %.2f %d %d\", f / i, i / f, (int)(f * 1.9f), i < f);", "1.50 0.67 5 1");
    prints("printf(\"%.1f %.1f\", 1 / 2 + 0.5, 1.0 / 4 * 2);", "0.5 0.5");
    prints("int i = 3; printf(\"%d %d %d\", i++, ++i, i--); printf(\" %d\", i);", "3 5 5 4");
    prints("int s = 0; for (int i = 0; i < 10; i++) { if (i == 3) continue; if (i == 6) break; s += i; } printf(\"%d\", s);", "12");
    prints("int i = 0; while (1) { if (++i > 5) break; } do i--; while (i > 2); printf(\"%d\", i);", "2");
    prints("int n = 0; for (int i = 0; i < 6; i++) switch (i) { case 0: n += 1; break; case RED + 2: n += 10; case 3: n += 100; break; default: n += 1000; } printf(\"%d\", n);", "3211");
    prints("printf(\"%d %d %d\", RED, GREEN, BLUE);", "0 5 6");
    prints("printf(\"%d %d\", fact(10), fact(TWO));", "3628800 2");
    prints("int a = 1, b = 2; swap(&a, &b); printf(\"%d%d\", a, b);", "21");
    prints("printf(\"%d %d %d %s%s\", *gp, table[2], (int)(sizeof(table) / sizeof(table[0])), names[0], names[1]);", "7 3 3 abcde");
    prints("printf(\"%g %g %g\", ft[0][1], ft[1][0], ft[3][1]);", "2 3 0");
    prints("vec3 a = {1, 2, 3}, b = a; b.y = 5; vec3 c[2]; c[1] = b; vec3 d = c[1]; printf(\"%g %g\", dot(&a, &d), c[0].x);", "20 0");
    prints("struct node n[3]; for (int i = 0; i < 3; i++) { n[i].v = i * i; n[i].next = i ? &n[i - 1] : NULL; n[i].tag[1] = 250 + i * 5; }"
           "int s = 0; for (struct node *p = &n[2]; p; p = p->next) s += p->v + p->tag[1]; printf(\"%d %d\", s, (int)sizeof(struct node));", "514 24");
    prints("unsigned char c = 250; c += 10; signed char d = 127; d++; short s = 32767; s++; printf(\"%d %d %d\", c, d, s);", "4 -128 -32768");
    prints("char b[] = \"hey\"; b[0] = 'H'; b[1]++; printf(\"%s %d %c\", b, (int)strlen(b), 65);", "Hfy 3 A");
    prints("int a[N]; int *p = a, *e = &a[N - 1] + 1; while (p < e) *p++ = p - a; printf(\"%d %d %d\", e - a, a[0] >= 0, a[3] >= 3);", "4 1 1");
    prints("int a[3] = {5, 6, 7}; int i = 0; a[i++] += 10; a[i] *= 2; printf(\"%d %d %d %d %d\", a[0], a[1], a[2], i, *(a + 2) - a[1]);", "15 12 7 1 -5");
    prints("printf(\"%d%d%d\", side(0) && side(1), side(1) || side(1), !side(0));", "!!!011");
    prints("int x = 3; float f = x > 2 ? 1 : 2.5; f += x == 3 ? 0.25 : 7; printf(\"%.2f\", f);", "1.25");
    prints("float f = 1.5; f++; f *= 2; f -= 1; printf(\"%g %g\", f, -f);", "4 -4");
    prints("float v[3] = {1, 2, 3}; v[1]++; ++v[2]; float *p = v; p += 1; printf(\"%g %g %g\", *p, p[1], p[-1]);", "3 4 1");
    prints("int x = 5; { int x = 6; printf(\"%d\", x); } printf(\"%d\", x);", "65");
    prints("static int n; n++; printf(\"%d\", n);", "1");
    prints("int a = 1; a <<= 4; a |= 3; a ^= 1; a &= ~2; a >>= 1; a %= 5; printf(\"%d\", a);", "3");
    prints("printf(\"%d %x %5.1f|%-4d|%04d %%\", 'a', 255, 2.25f, 7, 42);", "97 ff   2.2|7   |0042 %");
    prints("bool b = 5; b = b && 0.5f; printf(\"%d %d\", b, !0.0f);", "1 1");
    prints("int a[2][3] = {1, 2, 3, 4, 5, 6}; int s = 0; for (int i = 0; i < 2; i++) for (int k = 0; k < 3; k++) s = s * 10 + a[i][k]; printf(\"%d %d\", s, (int)sizeof a[0]);", "123456 12");
    prints("float b[][2] = {{1, 2}, {3, 4}, {5}}; int c[] = {1, 2, 3, }; printf(\"%d %d\", (int)(sizeof b / sizeof b[0]), (int)(sizeof c / 4));", "3 3");
    prints("int a, b, c; a = b = c = 9; printf(\"%d\", (a, b + c)); if (a) ; else printf(\"no\");", "18");
    prints("printf(\"%d %d\", (int)1e20f, (int)-1e20f); float z = 0; printf(\" %d %d\", 1 / z > 1e30, z / z == z / z);", "2147483647 -2147483648 1 0");
    prints("int m = -2147483647 - 1, k = -1; printf(\"%d %d %d\", m / k, m % k, (-2147483647 - 1) / -1);", "-2147483648 0 -2147483648");
    prints("glLightfv(GL_LIGHT0, GL_DIFFUSE, (float[]){1, 1, 1, 1}); float *p = (float[]){4, 5}; printf(\"%g\", p[1]);", "5");
    prints("for (int i = 0; i < 2; i++) { int a[2] = {i}; printf(\"%d%d\", a[0], a[1]); a[1] = 9; }", "0010");
    prints("vec3 a = {1}, b = {2}; vec3 *p = t > 0 ? &b : &a; a = *p; printf(\"%g %g\", a.x, (*p).x);", "2 2");
    prints("rand(); fabsf(-1); ;", "");
    prints("float c[4]; glColor3f(1, 1, 1); glBegin(GL_TRIANGLES); glColor4f(.5, .25, 2, .75); glVertex2f(0, 0); glGetFloatv(GL_CURRENT_COLOR, c); glEnd(); printf(\"%g %g %g %g\", c[0], c[1], c[2], c[3]);", "0.5 0.25 1 0.75");
}

static void errors(void)
{
    fails("void setup(void) { }\n", 1, "define 'void draw");
    fails("void draw(float t)\n{\n  int a = 1\n  a = 2;\n}\n", 4, "expected ';'");
    fails("void draw(float t)\n{\n  foo(1);\n}\n", 3, "unknown function 'foo'");
    fails("void draw(float t)\n{\n  bar = 1;\n}\n", 3, "unknown name 'bar'");
    fails("void draw(float t) {\n glVertex3f(1, 2);\n}\n", 2, "too few arguments: void glVertex3f");
    fails("void draw(float t) {\n glEnd(3);\n}\n", 2, "too many arguments");
    fails("void draw(float t) {\n int *p = 3.5;\n}\n", 2, "cannot convert");
    fails("void draw(float t) {\n int x; float *p = &x;\n}\n", 2, "pointer types");
    fails("int a[4];\nvoid draw(float t) {\n a[4] = 1;\n}\n", 3, "outside the array (0..3)");
    fails("int a[4];\nvoid draw(float t) {\n int i = 9;\n a[i] = 1;\n}\n", 4, "index 9 is outside");
    fails("int a[4], g;\nvoid draw(float t) {\n for (int i = 0; i < 100000000; i++)\n  g += *(a + i);\n}\n", 4, "pointer outside");
    fails("void draw(float t) {\n int *p = NULL;\n *p = 1;\n}\n", 3, "null pointer");
    fails("struct s { int a[900000]; };\nvoid draw(float t) {\n int x; struct s *p = (struct s *)&x; static struct s q;\n q = *p;\n}\n", 4, "outside");
    fails("void draw(float t) {\n int z = 0;\n printf(\"%d\", 1 / z);\n}\n", 3, "division by zero");
    fails("void draw(float t) {\n for (;;)\n ;\n}\n", 2, "endless loop");
    fails("int f(int n) {\n int a[100]; a[0] = n;\n return f(n + 1) + a[0];\n}\nvoid draw(float t) { f(0); }\n", 3, "endless recursion");
    fails("void draw(float t) {\n glVertex3f(0, 0, 0);\n}\n", 2, "outside glBegin");
    fails("void draw(float t) {\n glBegin(GL_TRIANGLES);\n}\n", 2, "glEnd is missing");
    fails("void draw(float t) {\n glBegin(77);\n}\n", 2, "glBegin");
    fails("void draw(float t) {\n glBegin(GL_TRIANGLES);\n glRotatef(1, 0, 0, 1);\n}\n", 3, "between glBegin and glEnd");
    fails("void draw(float t) {\n while (1)\n  glPushMatrix();\n}\n", 3, "matrix stack is full");
    fails("void draw(float t) {\n glPopMatrix();\n}\n", 2, "without glPushMatrix");
    fails("void draw(float t) {\n float z = 0;\n glTranslatef(1 / z, 0, 0);\n}\n", 3, "finite");
    fails("void draw(float t) {\n gluPerspective(45, 1, 0, 9);\n}\n", 2, "near");
    fails("void draw(float t) {\n printf(\"%n\", 1);\n}\n", 2, "unsupported format");
    fails("void draw(float t) {\n printf(\"%d\");\n}\n", 2, "more formats");
    fails("void draw(float t) {\n printf(\"%s\", 12345678);\n}\n", 2, "");
    fails("#if 1\nvoid draw(float t) { }\n", 3, "#endif");
    fails("void draw(float t) {\n glCreateShader(1);\n}\n", 2, "tglFragmentShader(glsl)");
    /* a shader's mistakes show at its call, with the shader's own line */
    fails("void draw(float t) {\n tglFragmentShader(R\"(\nvoid main() {\n  gl_FragColor = vec4(x);\n})\");\n}\n", 4, "shader: x is not declared");
    fails("void draw(float t) {\n tglFragmentShader(\"void main() {\\n gl_FragColor = vec4(x);\\n}\");\n}\n", 2, "shader line 2:22: x is not declared");
    fails("void draw(float t) {\n tglShader(tglFragmentShader(\"uniform vec2 a; void main() {}\"), 0, 0);\n}\n", 2, "shader 4 declares 2 floats of uniforms, count is 0");
    /* the lines of a shader count */
    fails("void draw(float t) {\n tglShader(tglFragmentShader(R\"(\nuniform vec2 a;\nvoid main() {}\n)\"),\n 0, 0);\n foo();\n}\n", 7, "unknown function 'foo'");
    fails("void draw(float t) {\n tglShader(4, 0, 0);\n}\n", 2, "there is no shader 4");
    fails("void draw(float t) {\n char b[40]; for (int i = 0; i < 9; i++) { sprintf(b, \"void main() {}//%d\", i);\n tglFragmentShader(b); }\n}\n", 3, "at most 8 shaders");
    fails("char *s = R\"(a\n\n;", 1, "string is not closed");
    prints("printf(R\"(a\\n\"b)\" \"|\\n\");", "a\\n\"b|\n");
    fails("void draw(float t) {\n tglShaderReady(123);\n}", 2, "no such shader");
#ifndef __CARDPUTER_OS__
    extern bool shim_defer_shader;
    fails("void draw(float t) {\n int id=tglCompileAsync(\"bad\"); tglShaderReady(id);\n}", 2, "shader");
    shim_defer_shader = true;
    prints("char buf[32]=\"void main() {}\"; int id=tglCompileAsync(buf); buf[0]='x'; printf(\"%d \",tglShaderReady(id)); int b=tglFragmentShader(\"void main() {}\"); printf(\"%d %d %d\",id,b,tglShaderReady(id));", "0 4 4 1");
    prints("int a=tglCompileAsync(\"void main() {}\"); int b=tglCompileAsync(\"void main() { }\"); printf(\"%d %d\",a,b);", "4 5");
    shim_defer_shader = false;
#endif
    fails("void draw(float t) {\n int n = t; float a[n];\n}\n", 2, "malloc()");
    fails("void draw(float t) {\n glutFoo();\n}\n", 2, "glutFoo");
    fails("void f(int a);\nvoid draw(float t) { f(1); }\n", 1, "not defined");
    fails("void f(int a) { }\nvoid f(int a) { }\nvoid draw(float t) { }\n", 2, "defined twice");
    fails("int a; float a;\nvoid draw(float t) { }\n", 1, "declared twice");
    fails("int g = side;\nvoid draw(float t) { }\n", 1, "unknown name");
    fails("int h = 1; int g = h;\nvoid draw(float t) { }\n", 1, "constant");
    fails("void draw(float t) { break; }\n", 1, "outside a loop");
    fails("void draw(float t) {\n if (1) {\n", 3, "missing at the end");
    fails("void draw(float t) { /* \n", 1, "comment");
    fails("void draw(int t) { }\n", 1, "void draw(float t)");
    fails("#define A B\n#define B A\nvoid draw(float t) { int x = A; }\n", 3, "unknown name");
    fails("#define PI 3.0f\nfloat r = (PI) * 2;\nvoid draw(float t) {\n printf(\"%g %g\", (PI), r); int a[2]; a[(int)(PI)] = 0;\n}\n", 4, "outside");
    CHECK(!strcmp(out, ""), "compile errors run nothing");
}

/* ---- OpenGL: where does a vertex land? ------------------------------------------- */
static cz_gl_frame_info_t info;
static tgl_run_t *scene(const char *body)
{
    char src[2048];
    snprintf(src, sizeof(src), "void draw(float t) { %s }", body);
    tgl_run_t *r = tgl_run_open(src, strlen(src), 320, 170, &host, &err);
    if (!r || tgl_run_frame(r, 0, 0, &err)) { CHECK(false, "%s: %s", body, err.msg); tgl_run_close(r); return NULL; }
    cz_gl_frame_info(r->gl, &info);
    return r;
}
static void at(const char *transform, float x, float y, float z)
{
    char body[1024];
    snprintf(body, sizeof(body), "glLoadIdentity(); %s; glBegin(GL_TRIANGLES); glVertex3f(1, 0, 0); glVertex3f(0, 1, 0); glVertex3f(0, 0, 1); glEnd();", transform);
    tgl_run_t *r = scene(body);
    if (!r) return;
    const float *m = info.draws[0].mvp;
    const float w = m[3] + m[15], px = (m[0] + m[12]) / w, py = (m[1] + m[13]) / w, pz = (m[2] + m[14]) / w;
    CHECK(fabsf(px - x) < 1e-4f && fabsf(py - y) < 1e-4f && fabsf(pz - z) < 1e-4f, "%s: (1 0 0) -> %g %g %g, expected %g %g %g", transform, px, py, pz, x, y, z);
    tgl_run_close(r);
}
static u16 pixel(tgl_run_t *r, int x, int y) { return tgl_run_pixels(r)[y * 320 + x]; }

static void opengl(void)
{
    at("glRotatef(90, 0, 0, 1)", 0, 1, 0);              /* counter-clockwise  */
    at("glRotatef(90, 0, 1, 0)", 0, 0, -1);
    at("glTranslatef(2, 0, 0); glScalef(3, 1, 1)", 5, 0, 0);
    at("gluLookAt(0, 0, 5, 0, 0, 0, 0, 1, 0)", 1, 0, -5);
    at("gluLookAt(5, 0, 0, 0, 0, 0, 0, 1, 0)", 0, 0, -4);   /* from +x: straight ahead */
    at("float m[16] = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; glLoadMatrixf(m)", 0, 1, 0);
    at("glOrtho(0, 2, 0, 2, -1, 1)", 0, -1, 0);
    at("gluPerspective(90, 1, 1, 3); glTranslatef(0, 0, -2)", 0.5f, 0, 0.5f);
    /* light from above: a face looking up is lit, one looking down is not */
    tgl_run_t *r = scene("float p[4] = {0, 3, 0, 0}, d[4] = {1, 1, 1, 1}, k[4] = {0, 0, 0, 1}; glEnable(GL_LIGHTING); glEnable(GL_LIGHT0);"
                         "glLightfv(GL_LIGHT0, GL_POSITION, p); glLightfv(GL_LIGHT0, GL_AMBIENT, k); glLightModelfv(GL_LIGHT_MODEL_AMBIENT, k); glEnable(GL_COLOR_MATERIAL); glColor3f(1, 1, 1);"
                         "glNormal3f(0, 1, 0); glBegin(GL_TRIANGLES); glVertex2f(-.9, 0); glVertex2f(-.1, 0); glVertex2f(-.5, .5); glEnd();"
                         "glNormal3f(0, -1, 0); glBegin(GL_TRIANGLES); glVertex2f(.1, 0); glVertex2f(.9, 0); glVertex2f(.5, .5); glEnd();"
                         "glClearColor(0, 0, 1, 1);");
    if (r) {
        CHECK(info.num_draws == 1 && info.num_verts == 6, "one draw (%u, %u)", info.num_draws, info.num_verts);
        CHECK(pixel(r, 80, 85) == 0xffff, "lit edge %04x", pixel(r, 80, 85));
        CHECK(pixel(r, 240, 85) == 0x0000, "dark edge %04x", pixel(r, 240, 85));
        CHECK(pixel(r, 2, 2) == 0x001f, "clear colour %04x", pixel(r, 2, 2));
        tgl_run_close(r);
    }
    /* culling: counter-clockwise faces stay; the viewport starts at the bottom */
    r = scene("glEnable(GL_CULL_FACE); glViewport(0, 0, 160, 85); glBegin(GL_TRIANGLES);"
              "glVertex2f(-.9, -.9); glVertex2f(.9, -.9); glVertex2f(0, .9);"
              "glColor3f(1, 0, 0); glVertex2f(-1, 0); glVertex2f(-.5, .5); glVertex2f(0, 0); glEnd();");
    if (r) {
        bool top = false, low = false, red = false;
        for (int y = 0; y < 170; y++) for (int x = 0; x < 320; x++) {
            const u16 p = pixel(r, x, y);
            if (p == 0xffff) *(y < 85 || x >= 160 ? &top : &low) = true;
            if (p == 0xf800) red = true;
        }
        CHECK(low && !top && !red, "viewport and culling (%d %d %d)", low, top, red);
        tgl_run_close(r);
    }
    /* quads and strips count as triangles; a triangle through the near plane is cut */
    r = scene("glBegin(GL_QUADS); for (int i = 0; i < 8; i++) glVertex2f(i, i); glEnd();"
              "glBegin(GL_TRIANGLE_STRIP); for (int i = 0; i < 5; i++) glVertex2f(i, i); glEnd();"
              "glMatrixMode(GL_PROJECTION); glFrustum(-1, 1, -1, 1, 1, 9); glMatrixMode(GL_MODELVIEW);"
              "glBegin(GL_TRIANGLES); glVertex3f(-1, 0, -5); glVertex3f(1, 0, -5); glVertex3f(0, 0, 5); glEnd();");
    if (r) {
        tgl_metrics_t m;
        tgl_run_metrics(r, &m);
        CHECK(m.triangles == 4 + 3 + 1 && m.draws == 3 && !m.dropped && !m.gpu, "%u triangles, %u draws", m.triangles, m.draws);
        tgl_run_close(r);
    }
    r = scene("for (int i = 0; i < 2100; i++) { glBegin(GL_TRIANGLE_FAN); glVertex2f(0, 0); glVertex2f(1, 0); glVertex2f(0, 1); glEnd(); }");
    if (r) {
        tgl_metrics_t m;
        tgl_run_metrics(r, &m);
        CHECK(m.draws == 2048 && m.dropped == 52 * 3, "%u draws, %u dropped", m.draws, m.dropped);
        tgl_run_close(r);
    }
    /* state and globals live from frame to frame; time and keys */
    const char *s = "int n; void setup(void) { glTranslatef(0, 0, 0); n = 10; } void draw(float t) { n += tglKey(KEY_UP) ? 5 : 1; printf(\"%d %.2f %.2f;\", n, t, tglDelta()); }";
    out_n = 0;
    r = tgl_run_open(s, strlen(s), 320, 170, &host, &err);
    tgl_error_t e2;
    CHECK(r && !tgl_run_open(s, strlen(s), 320, 170, &host, &e2) && strstr(e2.msg, "another"), "one at a time");
    if (r) {
        tgl_run_frame(r, 0, 0, &err);
        tgl_run_frame(r, .25f, TGL_KEY_UP, &err);
        CHECK(!strcmp(out, "11 0.00 0.00;16 0.25 0.25;"), "%s", out);
        tgl_run_close(r);
    }
}

/* ---- damage: nothing may crash or leak ----------------------------------------------- */
#ifndef __CARDPUTER_OS__
static char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    char *s = malloc(1 << 16);
    *n = fread(s, 1, 1 << 16, f);
    fclose(f);
    return s;
}
#endif
static u32 seed = 2463534242u;
static u32 rnd(u32 n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed % n; }

static void fuzz(char *src, size_t n, int rounds)
{
    static const char *const bits[] = { "{", "}", "(", ")", "[", "]", ";", ",", "*", "&", "->", ".", "=", "++", "--", "?", ":", "sizeof", "int",
        "struct", "float", "0", "1e9", "-1", "99999", "\"", "'", "\n#define t ", "&&", "||", "return", "case 1:", "static", "[]", "{}", "%", "/", "<<", "char", "(float*)", "(char)", "t", "i", "setup" };
    const tgl_host_t h = { .print = print, .frame_limit_ms = 3 };
    int ran = 0;
    char *b = malloc(n + 256);
    for (int k = 0; k < rounds; k++) {
        memcpy(b, src, n);
        size_t m = n;
        for (u32 e = 1 + rnd(3); e; e--) {
            const size_t p = rnd((u32)m);
            const u32 how = rnd(4);
            if (how == 0) b[p] = (char)rnd(128);
            else if (how == 1) { size_t d = 1 + rnd(12); d = CZ_MIN(d, m - p); memmove(b + p, b + p + d, m - p - d); m -= d; }
            else if (how == 2) { const char *s = bits[rnd(CZ_ARRAY_SIZE(bits))]; const size_t d = strlen(s); memmove(b + p + d, b + p, m - p); memcpy(b + p, s, d); m += d; }
            else { const size_t q = rnd((u32)m), d = CZ_MIN((size_t)8, m - CZ_MAX(p, q)); memmove(b + p, b + q, d); }
        }
        char *tight = malloc(m ? m : 1);        /* ASan sees reads past the end */
        memcpy(tight, b, m);
        if (both(tight, m, &h)) ran++;
        else CHECK(*err.msg && !strstr(err.msg, "internal"), "%s in\n%.*s", err.msg, (int)m, tight);
        free(tight);
    }
    free(b);
    printf("  %d of %d damaged sketches still ran\n", ran, rounds);
}

/* ---- random programs ---------------------------------------------------------------------- */
static char gen[16384];
static u32 gen_n;
static void g(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    gen_n += (u32)vsnprintf(gen + gen_n, sizeof(gen) - gen_n, fmt, ap);
    va_end(ap);
    if (gen_n >= sizeof(gen)) gen_n = sizeof(gen) - 1;
}
static u32 pick(u32 n) { return rnd(n); }

static void place(int d);
static void value(int d)
{
    static const char *const ops[] = { "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "<", "<=", ">", ">=", "==", "!=", "&&", "||", "+", "-", "*" };
    static const char *const casts[] = { "(int)", "(float)", "(unsigned)", "(char)", "(short)", "(unsigned char)", "-", "!", "~(int)" };
    if (d <= 0) {
        switch (pick(4)) {
        case 0: g("%d", (int)pick(9) - 3); return;
        case 1: g("%d.%df", (int)pick(4), (int)pick(10)); return;
        case 2: g("%d", (int)pick(100000) - 50000); return;
        default: place(0); return;
        }
    }
    switch (pick(11)) {
    case 0: case 1: case 2: case 3: {
        const u32 o = pick(CZ_ARRAY_SIZE(ops));
        const bool whole = o >= 4 && o <= 9;
        g(whole ? "((int)(" : "((");
        value(d - 1);
        g(whole ? ") %s (int)(" : ") %s (", ops[o]);
        value(d - 1);
        g("))");
        return;
    }
    case 4: g("%s(", casts[pick(CZ_ARRAY_SIZE(casts))]); value(d - 1); g(")"); return;
    case 5: g("("); value(d - 1); g(" ? "); value(d - 1); g(" : "); value(d - 1); g(")"); return;
    case 6: g("fn("); value(d - 1); g(", "); value(d - 1); g(")"); return;
    case 7: g("(%s", pick(2) ? "++" : "--"); place(d - 1); g(")"); return;
    case 8: g("("); place(d - 1); g("%s)", pick(2) ? "++" : "--"); return;
    case 9: g("("); place(d - 1); g(pick(2) ? " = " : " += "); value(d - 1); g(")"); return;
    default: place(d - 1); return;
    }
}
#ifdef __CARDPUTER_OS__                 /* "*q--" would leave the array */
#define STAR(host, kernel) kernel
#else
#define STAR(host, kernel) host
#endif
static void place(int d)
{
    static const char *const plain[] = { "i", "j", "u", "f", "h", "gi", "gf", "gu", "gc", "gs", "s.a", "s.b", "gp.c", "gp.b", "c", STAR("*q", "q[0]"), STAR("*w", "w[0]") };
    static const char *const arrays[] = { "a[", "ga[", "gb[", "s.v[", "gp.v[", "m[1][", "gm[2][", "q[", "w[" };
    if (d <= 0 || pick(3)) { g("%s", plain[pick(CZ_ARRAY_SIZE(plain))]); return; }
    const char *const base = arrays[pick(CZ_ARRAY_SIZE(arrays))];
    g("%s", base);
    bool inside = pick(8) != 0;
#ifdef __CARDPUTER_OS__                 /* past an array through a pointer: neighbours again */
    inside |= base[1] == '[' && base[0] != 'a';
#endif
    if (inside) { g("(int)("); value(d - 1); g(") & 3]"); } else { g("(int)("); value(d - 1); g(") %% 5]"); }
}
static void statements(int d, int loops)
{
    for (u32 n = 1 + pick(4); n; n--) switch (pick(d > 0 ? 9 : 4)) {
    case 0: case 1: place(2); g(" = "); value(3); g(";\n"); break;
    case 2: { static const char *const o[] = { "+=", "-=", "*=" }; place(2); g(" %s ", o[pick(3)]); value(2); g(";\n"); break; }
    case 3: value(2); g(";\n"); break;
    case 4: g("if ("); value(2); g(") {\n"); statements(d - 1, loops); g("} else {\n"); statements(d - 1, loops); g("}\n"); break;
    case 5: g("for (int k%d = 0; k%d < %d; k%d++) {\n", loops, loops, (int)pick(5), loops); statements(d - 1, loops + 1);
        if (!pick(3)) { g("if ("); value(1); g(") %s;\n", pick(2) ? "break" : "continue"); }
        statements(d - 1, loops + 1); g("}\n"); break;
    case 6: g("{ int n%d = %d; while (n%d-- && ", loops, (int)pick(5), loops); value(1); g(") {\n"); statements(d - 1, loops + 1); g("} }\n"); break;
    case 7: g("{ int n%d = %d; do {\n", loops, 1 + (int)pick(4), loops); statements(d - 1, loops + 1); g("} while (--n%d > 0); }\n", loops); break;
    default: g("switch ((int)("); value(1); g(") & 3) { case 0: "); statements(d - 1, loops + 1); g("case 1: "); statements(d - 1, loops + 1);
        g("break; default: "); statements(d - 1, loops + 1); g("}\n"); break;
    }
}
static void random_programs(int count)
{
    int built = 0, finished = 0;
    for (int k = 0; k < count; k++) {
        gen_n = 0;
        g("struct S { int a; float b; char c; int v[4]; };\nstruct S gp; int gi = 3, ga[4] = {1, 2, 3, 4}; float gf = 1.5f, gb[4]; unsigned gu = 7;\n"
          "char gc; short gs; float gm[3][4]; int calls;\n"
          "int fn(int x, float y) { struct S l; if (++calls > 200) return x; l = gp; l.v[x & 3] = y; gp = l; gi += x; return l.v[1] + y; }\n"
          "void draw(float t) {\nint i = 1, j = 2, a[4] = {4, 3}; unsigned u = 5; float f = t, h = 0, m[2][4]; struct S s; char c = 9; int *q = a; float *w = %s;\n",
          pick(2) ? "&f" : "m[0]");
        if (pick(2)) g("w = gb; q = ga;\n");
        statements(3, 0);
        g("printf(\"%%d %%d %%u %%g %%g %%d %%d %%g %%d\", i, j, u, f, h, c, s.a, s.b, s.v[1]);\n"
          "for (int k = 0; k < 4; k++) printf(\" %%d %%d %%g %%g\", a[k], ga[k], m[0][k], m[1][k]);\n}\n");
#ifdef __CARDPUTER_OS__                 /* f's neighbours may be in registers */
        for (char *p = gen; (p = strstr(p, "*w = &f;")); ) memcpy(p, "*w = gb;", 8);
#endif
        /* w[...] past f and running past the time limit are fine: both must agree */
        const bool ok = both(gen, gen_n, &host);
        built += ok || err.line > 5;
        finished += ok;
    }
    printf("  %d random programs, %d ran to the end\n", count, finished);
    CHECK(finished > count / 4, "too few: %d, last: %d:%d %s\n%s", finished, err.line, err.col, err.msg, gen);
}

#ifndef __CARDPUTER_OS__
/* ---- the examples, compiled by gcc ------------------------------------------------------ */
#define NATIVE(n) void n##_bind(tgl_run_t *r); void n##_setup(void); void n##_draw(float t);
NATIVE(cube) NATIVE(torus) NATIVE(waves)
static const struct { const char *name; void (*bind)(tgl_run_t *), (*setup)(void), (*draw)(float); } natives[] = {
    { "cube.c", cube_bind, cube_setup, cube_draw }, { "torus.c", torus_bind, torus_setup, torus_draw },
    { "waves.c", waves_bind, waves_setup, waves_draw },
};
static u64 now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000u + (u64)t.tv_nsec; }

static void native(const char *path, const char *src, size_t n)
{
    for (u32 i = 0; i < CZ_ARRAY_SIZE(natives); i++) {
        if (!strstr(path, natives[i].name)) continue;
        tgl_run_t *r = tgl_run_open(src, n, 320, 170, &host, &err);
        /* an empty sketch gives the C version its context */
        static const char blank[] = "float room[8]; void draw(float t) { }";
        tgl_run_t *q = ref_run_open(blank, sizeof(blank) - 1, 320, 170, &host, &err);
        CHECK(r && q, "%s: %s", path, err.msg);
        if (r && q) {
            natives[i].bind(q);
            cz_gl_bind(q->gl);
            natives[i].setup();
            for (int k = 0; k < 40; k++) {
                const float t = (float)k * 0.173f;
                cz_gl_bind(r->gl);
                CHECK(!tgl_run_frame(r, t, 0, &err), "%s: %s", path, err.msg);
                cz_gl_bind(q->gl);
                cz_gl_begin_frame(q->gl);
                gl1_begin_frame(q);
                natives[i].draw(t);
                gl1_end_frame(q);
                cz_gl_end_frame(q->gl, NULL);
                cz_gl_frame_info_t a, b;
                cz_gl_frame_info(r->gl, &a);
                cz_gl_frame_info(q->gl, &b);
                CHECK(a.num_verts && a.num_verts == b.num_verts && a.num_draws == b.num_draws &&
                      !memcmp(a.verts, b.verts, a.num_verts * sizeof(*a.verts)) &&
                      !memcmp(a.draws, b.draws, a.num_draws * sizeof(*a.draws)), "%s: frame %d differs from native C", path, k);
            }
        }
        tgl_run_close(r);
        ref_run_close(q);
    }
}

/* tgl_bench FILE...: script time per frame, and per interpreter */
static void bench(const char *path, const char *src, size_t n)
{
    u64 best[2] = { ~0ull, ~0ull };
    for (int v = 0; v < 2; v++) {
        tgl_run_t *r = v ? ref_run_open(src, n, 320, 170, &host, &err) : tgl_run_open(src, n, 320, 170, &host, &err);
        for (int k = 0; r && k < 400; k++) {
            const u64 t = now_ns();
            if (v) ref_run_frame(r, (float)k * .03f, 0, &err); else tgl_run_frame(r, (float)k * .03f, 0, &err);
            /* without the wireframe */
            const u64 d = r->m.script_us;
            best[v] = CZ_MIN(best[v], d ? d : (now_ns() - t) / 1000);
        }
        if (v) ref_run_close(r); else tgl_run_close(r);
    }
    printf("%-28s register %5llu us, stack %5llu us, %.2fx\n", path, (unsigned long long)best[0], (unsigned long long)best[1], (double)best[1] / (double)best[0]);
}

/* tglTarget, tglTexture, tglPass, tglTargetPixel */
static void targets(void)
{
    #define HEAD "int s, a, b; float u[1]; void setup(void) { s = tglFragmentShader(\"uniform float k; uniform sampler2D p; void main() { gl_FragColor = texelFetch(p, ivec2(gl_FragCoord.xy), 0) + vec4(k, gl_FragCoord.xy / 255., 0.); }\"); a = tglTarget(96, 32); b = tglTarget(96, 32); u[0] = .2f; }\n"
    static const char good[] = HEAD
        "void draw(float t) { if (a != 1 || b != 2 || tglTargetPixel(a, 95, 31)) printf(\"at first \");\n"
        "for (int i = 0; i < 4; i++) { tglTexture(0, i & 1 ? b : a, GL_NEAREST); tglPass(i & 1 ? a : b, s, u, 1); }\n"
        "printf(\"%x %x\", tglTargetPixel(a, 5, 2), tglTargetPixel(b, 0, 0)); tglShader(s, u, 1); }";
    for (int i = 0; i < 20; i++) {                      /* opened and closed: nothing leaks, nothing stays */
        CHECK(run(good) || strstr(out, "at first"), "targets: %d: %s", err.line, err.msg);
        CHECK(!strncmp(out, "a16cc 399", 5) || !strncmp(out, "a18cc", 0), "targets: %s", out);
    }
    fails(HEAD "void draw(float t) {\n tglPass(a, s, u, 1); }", 3, "tglTexture(0, target, GL_NEAREST) is missing");
    fails(HEAD "void draw(float t) {\n tglShader(s, u, 1); }", 3, "tglTexture(0, target, GL_NEAREST) is missing");
    fails(HEAD "void draw(float t) {\n tglTexture(0, a, GL_NEAREST); tglPass(a, s, u, 1); }", 3, "use two and swap them");
    fails(HEAD "void draw(float t) {\n tglTexture(0, a, GL_NEAREST); tglPass(b, s, u, 0); }", 3, "declares 1 floats of uniforms, count is 0");
    fails(HEAD "void draw(float t) {\n tglTexture(0, a, GL_NEAREST); tglPass(b, s + 1, u, 1); }", 3, "there is no shader 5");
    fails(HEAD "void draw(float t) {\n tglPass(3, s, u, 1); }", 3, "there is no target 3");
    fails(HEAD "void draw(float t) {\n tglPass(-1, s, u, 1); }", 3, "there is no target -1");
    fails(HEAD "void draw(float t) {\n tglTexture(0, a, GL_NEAREST); tglPass(b, s, (void *)0x7ffffff0, 1); }", 3, "pointer outside");
    fails(HEAD "void draw(float t) {\n tglTexture(4, a, GL_NEAREST); }", 3, "the units are 0 to 3");
    fails(HEAD "void draw(float t) {\n tglTexture(0, 9, GL_NEAREST); }", 3, "there is no target 9");
    fails(HEAD "void draw(float t) {\n tglTexture(0, a, 0); }", 3, "GL_NEAREST or GL_LINEAR");
    fails(HEAD "void draw(float t) {\n tglTargetPixel(a, 96, 0); }", 3, "96, 0 is outside of 96 x 32");
    fails(HEAD "void draw(float t) {\n tglTargetPixel(a, 0, -1); }", 3, "is outside of 96 x 32");
    fails(HEAD "void draw(float t) {\n glBegin(GL_TRIANGLES); tglPass(a, s, u, 1); }", 3, "not allowed between glBegin and glEnd");
    fails("void draw(float t) {\n tglTarget(100, 100); }", 2, "tglTarget: 100 x 100 is not possible");
    fails("void draw(float t) {\n tglTarget(-32, 32); }", 2, "is not possible");
    fails("void draw(float t) {\n for (int i = 0; i < 9; i++) tglTarget(32, 32); }", 2, "at most 8 targets");
    fails("void draw(float t) {\n glGenFramebuffers(1, 0); }", 2, "tglTarget");
    #undef HEAD
}

/* A GLUT program without a redisplay draws once: its other frames took no
 * time, and the report must not count them. */
static void still(void)
{
    static const char src[] = "void show(void) { glClear(GL_COLOR_BUFFER_BIT); glutSolidCube(1); glutSwapBuffers(); }\n"
        "int main(int c, char **v) { glutInit(&c, v); glutCreateWindow(\"s\"); glutDisplayFunc(show); glutMainLoop(); }\n";
    tgl_run_t *r = tgl_run_open(src, strlen(src), 320, 170, &host, &err);
    CHECK(r, "still: %s", err.msg);
    tgl_metrics_t m;
    for (int i = 0; r && i < 5; i++) CHECK(!tgl_run_frame(r, (float)i / 30, 0, &err), "still: %s", err.msg);
    if (r) { tgl_run_metrics(r, &m); CHECK(m.frames == 5 && m.drawn == 1 && m.triangles == 12, "still: %u frames, %u drawn, %u triangles", m.frames, m.drawn, m.triangles); }
    tgl_run_close(r);
}

/* ---- the short ways of gl1.c ------------------------------------------------------ */
/* The triangles of the frame, one after another, however they were cut into draws. */
typedef struct { float at[3][4], n[3][3], rgb[3][3]; cz_v3d_gl_draw_t d; } tri_t;
static u32 triangles(tgl_run_t *r, tri_t *out, u32 most)
{
    cz_gl_frame_info_t f;
    u32 n = 0;
    cz_gl_frame_info(r->gl, &f);
    for (u32 i = 0; i < f.num_draws; i++) {
        const cz_v3d_gl_draw_t *d = &f.draws[i];
        const u32 step = d->mode == CZ_V3D_PRIM_TRIANGLES ? 3 : 1;
        for (u32 k = 0; k + 3 <= d->count && n < most; k += step) {
            const u32 odd = d->mode == CZ_V3D_PRIM_TRIANGLE_STRIP ? k & 1 : 0;
            const u32 at[3] = { d->mode == CZ_V3D_PRIM_TRIANGLE_FAN ? 0 : k + odd, k + 1 - odd, k + 2 };
            tri_t *t = &out[n];
            memset(t, 0, sizeof(*t));
            for (int j = 0; j < 3; j++) {
                const cz_v3d_gl_vertex_t *v = &f.verts[d->first + at[j]];
                for (int c = 0; c < 4; c++) t->at[j][c] = d->mvp[c] * v->x + d->mvp[4 + c] * v->y + d->mvp[8 + c] * v->z + d->mvp[12 + c];
                if (d->lit) for (int c = 0; c < 3; c++) t->n[j][c] = d->nmat[c] * v->nx + d->nmat[3 + c] * v->ny + d->nmat[6 + c] * v->nz;
                memcpy(t->rgb[j], &v->r, 12);
            }
            if (!memcmp(t->at[0], t->at[1], 16) || !memcmp(t->at[1], t->at[2], 16) || !memcmp(t->at[0], t->at[2], 16)) continue;  /* joins two strips */
            t->d = *d;
            t->d.first = t->d.count = t->d.mode = 0;
            if (!d->lit) { memset(t->d.light, 0, 12); memset(t->d.amb, 0, 12); memset(t->d.diff, 0, 12); memset(t->d.nmat, 0, 36); }
            n++;
        }
    }
    return n;
}
/* Any calls draw the same with every state made anew at glBegin, and through a display list. */
static void paths(int count)
{
    static const char *const outside[] = {
        "glPushMatrix(); depth++;", "if (depth) { depth--; glPopMatrix(); }", "glTranslatef(.3, -.1, .2);", "glRotatef(40, 1, 2, 3);", "glScalef(1.5, 1, .7);",
        "glColor3f(.9, .2, .4);", "glColor4f(.1, .8, .5, .5);", "glNormal3f(0, 0, 1);", "glNormal3f(1, 2, 2);", "glEnable(GL_LIGHTING); glEnable(GL_LIGHT0);", "glDisable(GL_LIGHTING);",
        "glEnable(GL_COLOR_MATERIAL);", "glDisable(GL_COLOR_MATERIAL);", "glColorMaterial(GL_FRONT, GL_DIFFUSE);", "glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);",
        "glMaterialfv(GL_FRONT, GL_SPECULAR, one);", "glMaterialfv(GL_FRONT, GL_SPECULAR, none);", "glMaterialfv(GL_FRONT, GL_DIFFUSE, some);",
        "glLightfv(GL_LIGHT0, GL_POSITION, some);", "glLightfv(GL_LIGHT0, GL_POSITION, flat);", "glEnable(GL_LIGHT1);", "glDisable(GL_LIGHT1);", "glEnable(GL_FOG);", "glDisable(GL_FOG);",
        "glEnable(GL_CULL_FACE);", "glCullFace(GL_FRONT_AND_BACK);", "glCullFace(GL_BACK);", "glDisable(GL_CULL_FACE);", "glEnable(GL_BLEND);", "glDisable(GL_BLEND);", "glEnable(GL_DEPTH_TEST);", "glDisable(GL_DEPTH_TEST);",
        "glPushAttrib(GL_ALL_ATTRIB_BITS); glColor3f(1, 0, 0); glEnable(GL_LIGHTING); glPopAttrib();", "glShadeModel(GL_FLAT);", "glShadeModel(GL_SMOOTH);",
        "glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(60, 2, 1, 20); glTranslatef(0, 0, -4); glMatrixMode(GL_MODELVIEW);",
        "glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(-2, 2, -2, 2, -9, 9); glMatrixMode(GL_MODELVIEW);", "glViewport(10, 20, 200, 100);" };
    static const char *const inside[] = { "glColor3f(1, .5, 0);", "glColor3f(.2, .3, 2);", "glColor4f(0, .5, 1, .3);", "glNormal3f(0, 1, 0);", "glNormal3f(3, 0, 4);", "glNormal3f(0, 0, 0);",
        "glMaterialfv(GL_FRONT, GL_DIFFUSE, one);", "glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, some);" };
    static const char *const mode[] = { "GL_POINTS", "GL_LINES", "GL_LINE_STRIP", "GL_TRIANGLES", "GL_TRIANGLES", "GL_TRIANGLE_STRIP", "GL_TRIANGLE_FAN", "GL_QUADS", "GL_QUAD_STRIP", "GL_POLYGON" };
    static const char *const how[] = { "#define BEGIN glBegin\n", "#define BEGIN glDepthMask(1); glBegin\n", "#define LIST GL_COMPILE_AND_EXECUTE\n#define BEGIN glBegin\n", "#define LIST GL_COMPILE\n#define BEGIN glBegin\n" };
    enum { MOST = 600 };
    static char body[12000], src[16000];
    static tri_t want[MOST], got[MOST];
    u32 all = 0;
    for (int k = 0; k < count; k++) {
        size_t n = 0;
        #define ADD(...) n += (size_t)snprintf(body + n, sizeof(body) - n, __VA_ARGS__)
        for (u32 p = 0; p < 12; p++) {
            for (u32 i = rnd(4); i; i--) ADD(" %s\n", outside[rnd(CZ_ARRAY_SIZE(outside))]);
            ADD(" BEGIN(%s);", mode[rnd(CZ_ARRAY_SIZE(mode))]);
            for (u32 v = rnd(14); v; v--) {
                if (!rnd(3)) ADD(" %s", inside[rnd(CZ_ARRAY_SIZE(inside) - (rnd(4) ? 2 : 0))]);
                ADD(" glVertex3f(%d * .1f, %d * .1f, %d * .1f);", (int)rnd(20) - 10, (int)rnd(20) - 10, (int)rnd(20) - 10);
            }
            ADD(" glEnd();\n");
        }
        #undef ADD
        u32 nwant = 0;
        for (int v = 0; v < 4; v++) {
            const int len = snprintf(src, sizeof(src), "%sint depth; float one[4] = {1, 1, 1, 1}, none[4] = {0, 0, 0, 1}, some[4] = {.3, .6, .2, 1}, flat[4] = {1, 2, 3, 0};\nvoid go(void) {\n%s while (depth) { depth--; glPopMatrix(); } }\n"
                "void draw(float t) {\n#ifdef LIST\n glNewList(1, LIST);\n#endif\n go();\n#ifdef LIST\n glEndList(); if (LIST == GL_COMPILE) glCallList(1);\n#endif\n}\n", how[v], body);
            tgl_run_t *r = tgl_run_open(src, (size_t)len, 320, 170, &host, &err);
            const bool ok = r && !tgl_run_frame(r, 0, 0, &err);
            CHECK(ok, "paths %d: %d %s\n%s", v, err.line, err.msg, src);
            if (ok) {
                const u32 m = triangles(r, v ? got : want, MOST);
                if (!v) all += nwant = m;
                u32 bad = 0;
                while (v && bad < CZ_MIN(m, nwant) && !memcmp(&got[bad], &want[bad], sizeof(tri_t))) bad++;
                CHECK(!v || (m == nwant && bad == m), "way %d: %u triangles, not %u, or number %u is another\n%s", v, m, nwant, bad, src);
            }
            tgl_run_close(r);
            if (!ok || failures > 3) return;
        }
    }
    printf("  %u triangles were the same in 4 ways\n", all);
}
int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--bench")) {
        for (int i = 2; i < argc; i++) { size_t n; char *s = slurp(argv[i], &n); bench(argv[i], s, n); free(s); }
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "--random")) {
        random_programs(3000);
        paths(400);
        printf("tgl random: %d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 1) {
        language();
        errors();
        opengl();
        targets();
        still();
    }
    for (int i = 1; i < argc; i++) {
        size_t n;
        char *s = slurp(argv[i], &n);
        static char json[16384];
        CHECK(!tgl_report(s, n, 3, strstr(argv[i], "cube") ? "build/tgl-host/shot.png" : NULL, NULL, NULL, json, sizeof(json)), "%s: %s", argv[i], json);
        puts(json);
        native(argv[i], s, n);
        fuzz(s, n, 3000);
        for (long k = 0; k < 40; k++) {         /* every allocation fails once */
            shim_fail = k;
            tgl_run_t *r = tgl_run_open(s, n, 320, 170, &host, &err);
            shim_fail = -1;
            if (r) tgl_run_frame(r, 0, 0, &err);
            tgl_run_close(r);
        }
        free(s);
    }
    /* deep nesting is an error, not a stack overflow */
    char *deep = malloc(20001);
    memset(deep, '(', 20000);
    memcpy(deep, "void draw(float t) { t = ", 25);
    CHECK(!tgl_compile(deep, 20000, &err) && strstr(err.msg, "too deep"), "%s", err.msg);
    free(deep);
    CHECK(shim_blocks == 0, "%ld blocks leaked", shim_blocks);
    printf("  %d sketches gave the same in both interpreters\n", compared);
    printf("tgl: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
#endif
