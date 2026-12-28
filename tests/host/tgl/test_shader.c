/* Shaders of sketches (lib/tgl/shader*.c): GLSL against the same thing in C,
 * the QPU code on the simulator against the operations on the CPU bit for
 * bit, errors, the driver's check, random programs and damaged ones. */
#include "../../../lib/tgl/shader.h"
#define QSIM_SUM(exact, f) (sl_like_v3d ? sl_chop(exact) : (f))
#define QSIM_MUL(a, b) (sl_like_v3d ? sl_product(a, b) : (a) * (b))
#define QSIM_FN(f, of) (sl_like_v3d ? sl_rough(f, of) : (f))
#include "../v3d/qpu_sim.h"
#include <cz/v3d.h>
#include <cz/mem.h>
#include "v3d_shaders.h"
#include "v3d_user_shader.h"
#include "v3d_qpu_sched.h"
#include <cz/v3d.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

u32 cz_v3d_pack(u64 *code, u32 n) { return v3d_qpu_pack_program(code, n); }

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
enum { W = 48, H = 32 };
static u32 most_words, most_steps;

static sl_prog_t *build(const char *src, tgl_error_t *err)
{
    sl_prog_t *p = sl_compile(src, strlen(src), err);
    if (p && !sl_qpu(p, err)) { sl_free(p); p = NULL; }
    return p;
}

/* The program on the QPU model: the colours of w x h pixels, r5 g6 b5. */
static bool on_qpu(const char *name, const sl_prog_t *p, const u32 *u, float t, u16 *px, int w, int h, int step)
{
    u32 unif[SL_MAX_INPUTS];
    sl_inputs(p, u, t, 7, NULL, w, h, unif);
    const u32 bad = v3d_user_check(p->code, p->words, p->inputs, p->lookups);
    CHECK(!bad, "%s: the driver refuses word %u of %u", name, bad - 1, p->words);
    most_words = CZ_MAX(most_words, p->words);
    for (int y = 0; y < h; y += step) for (int x = 0; x < w; x += 16) {
        static qsim_t s;
        memset(&s, 0, sizeof(s));
        s.code = p->code; s.words = p->words; s.unif = unif; s.unif_words = p->inputs;
        for (int l = 0; l < 16; l++) {              /* interpolated about as badly as the V3D does it */
            s.vary[0][l] = (float)(x + l) + .5f + (float)((x * 7 + l * 5 + y) % 9 - 4) * .01f;
            s.vary[1][l] = (float)(h - y) - .5f + (float)((x + l * 3 + y * 5) % 9 - 4) * .01f;
        }
        if (qsim_run(&s, 4000000)) { CHECK(false, "%s: %s", name, s.err); return false; }
        CHECK(s.color_writes == 1 && s.color_mask == 0xffff && s.depth_writes == 1, "%s: one colour, one depth", name);
        CHECK(s.instructions <= (u64)p->cost * 3 + 60, "%s: %u instructions, %u expected at most", name, (u32)s.instructions, p->cost);
        most_steps = CZ_MAX(most_steps, (u32)s.instructions);
        for (int l = 0; l < 16 && x + l < w; l++) { const u32 c = s.color[l]; px[y * w + x + l] = cz_v3d_565_of8(c & 255, c >> 8 & 255, c >> 16 & 255); }
    }
    return true;
}

static void both(const char *name, const char *src, const u32 *u, float t, u16 *cpu, int w, int h, int step)
{
    tgl_error_t err;
    sl_prog_t *p = build(src, &err);
    CHECK(p, "%s: %d: %s", name, err.line, err.msg);
    if (!p) return;
    u16 *q = calloc((size_t)(w * h), 2);
    CHECK(sl_draw(p, u, t, 7, NULL, cpu, w, h, 1), "%s", name);
    if (on_qpu(name, p, u, t, q, w, h, step)) {
        int diff = 0, at = 0;
        for (int y = 0; y < h; y += step) for (int x = 0; x < w; x++) {
            /* the packs round half to even and up: one step of 255 may be one of 31 */
            const u16 a = cpu[y * w + x], b = q[y * w + x];
            if (abs((a >> 11) - (b >> 11)) > 1 || abs((a >> 5 & 63) - (b >> 5 & 63)) > 1 || abs((a & 31) - (b & 31)) > 1) { diff++; at = y * w + x; }
        }
        CHECK(!diff, "%s: %d pixels differ, (%d, %d): CPU %04x, QPU %04x", name, diff, at % w, at / w, cpu[at], q[at]);
        if (diff) printf("%s\n", src);
    }
    free(q);
    sl_free(p);
}

/* `body` gives r; compared with f(x, y), x and y in -4..4 and -3..3. */
static void value(const char *body, float (*f)(float, float), float tol)
{
    char src[4096];
    static u16 px[W * H];
    snprintf(src, sizeof(src), "float g(float x, float y) {\n%s\n}\nvoid main() { vec2 p = (gl_FragCoord.xy - vec2(24., 16.)) / vec2(6., 5.333333);\n"
             "float r = g(p.x, p.y); gl_FragColor = vec4(r * .1 + .5, fract(r), r > 0. ? 1. : 0., 1.); }", body);
    both(body, src, NULL, 0, px, W, H, 1);
    int bad = 0, at = 0;
    for (int i = 0; i < W * H; i++) {
        const float x = ((float)(i % W) + .5f - 24) / 6, y = ((float)(H - i / W) - .5f - 16) / 5.333333f, r = f(x, y);
        const float v = CZ_CLAMP(r * .1f + .5f, 0.f, 1.f) * 31, got = (float)(px[i] >> 11);
        if (fabsf(got - floorf(v)) > 1.01f + tol) { bad++; at = i; }
        if (fabsf(r) > tol + 1e-4f && (r > 0) != ((px[i] & 31) > 15)) { bad++; at = i; }
        const float fr = (r - floorf(r)) * 63, e = fabsf((float)(px[i] >> 5 & 63) - fr);
        if (e > 1.6f + tol * 63 && e < 61.4f - tol * 63) { bad++; at = i; }
    }
    CHECK(!bad, "%s: %d wrong, at (%d, %d)", body, bad, at % W, at / W);
}

#define CASES(X) \
    X("return x + y * 2.;", x + y * 2, 0) \
    X("return x - y / 3.;", x - y / 3, 0) \
    X("return x / (y * y + 1.);", x / (y * y + 1), .001f) \
    X("return sin(x * 2.) + cos(y);", sinf(x * 2) + cosf(y), .003f) \
    X("return sin(x * 40.);", sinf(x * 40), .01f) \
    X("return tan(x * .3);", tanf(x * .3f), .02f) \
    X("return atan(y, x);", atan2f(y, x), .002f) \
    X("return atan(x) + asin(y * .3) - acos(-y * .3);", atanf(x) + asinf(y * .3f) - acosf(-y * .3f), .003f) \
    X("return exp(x * .5) - exp2(y * .3);", expf(x * .5f) - exp2f(y * .3f), .003f) \
    X("return log(x * x + 1.) + log2(y * y + 1.);", logf(x * x + 1) + log2f(y * y + 1), .003f) \
    X("return pow(x * x, 1.5) * .3 + sqrt(y * y) - inversesqrt(x * x + 1.);", powf(x * x, 1.5f) * .3f + fabsf(y) - 1 / sqrtf(x * x + 1), .01f) \
    X("return floor(x) + ceil(y) * .5;", floorf(x) + ceilf(y) * .5f, 0) \
    X("return fract(x) + trunc(y) + round(x);", x - floorf(x) + truncf(y) + floorf(x + .5f), 0) \
    X("return mod(x, 1.5) - mod(y, -2.);", x - 1.5f * floorf(x / 1.5f) - (y + 2 * floorf(y / -2)), .001f) \
    X("return min(x, y) + max(x, .5) + clamp(y, -1., 1.) + abs(x);", fminf(x, y) + fmaxf(x, .5f) + CZ_CLAMP(y, -1.f, 1.f) + fabsf(x), 0) \
    X("return mix(x, y, .25) + step(0., x) + sign(y);", x + (y - x) * .25f + (x >= 0) + (y > 0) - (y < 0), 0) \
    X("return smoothstep(-1., 2., x);", ({ const float t = CZ_CLAMP((x + 1) / 3, 0.f, 1.f); t * t * (3 - 2 * t); }), .001f) \
    X("return tanh(x) + radians(y * 50.) + degrees(x * .01);", tanhf(x) + y * 50 * .0174532925f + x * .01f * 57.29578f, .002f) \
    X("vec3 a = vec3(x, y, 1.), b = normalize(a); return dot(a, b) - length(a.xy) + distance(a, vec3(1., 0., 1.));", \
      sqrtf(x * x + y * y + 1) - sqrtf(x * x + y * y) + sqrtf((x - 1) * (x - 1) + y * y), .002f) \
    X("vec3 c = cross(vec3(x, y, 1.), vec3(1., 2., 3.)); return c.x - c.y * .5 + c.z * .2;", (y * 3 - 2) - (1 - x * 3) * .5f + (x * 2 - y) * .2f, .001f) \
    X("vec2 r = reflect(vec2(x, y), vec2(0., 1.)); return r.x + r.y * 2.;", x - y * 2, 0) \
    X("vec2 a = vec2(x, y); a = a.yx; a.x += 1.; a.yx = a; return a.x * 2. + a.y;", x * 2 + y + 1, 0) \
    X("float c = cos(.5), s = sin(.5); mat2 m = mat2(c, s, -s, c); vec2 q = m * vec2(x, y); vec2 p = vec2(x, y) * m; return q.x + q.y * 2. - p.x;", \
      (x * cosf(.5f) - y * sinf(.5f)) + (x * sinf(.5f) + y * cosf(.5f)) * 2 - (x * cosf(.5f) + y * sinf(.5f)), .003f) \
    X("mat3 m = mat3(1., 2., 3., 4., 5., 6., 7., 8., 9.); m = m * mat3(.1); vec3 v = m * vec3(x, y, 1.); return v.x - v[1] + v.z + m[2][0];", \
      .1f * (x + 4 * y + 7 - (2 * x + 5 * y + 8) + 3 * x + 6 * y + 9) + .7f, .001f) \
    X("if (x > 0.) { if (y > 0.) return 1.; return 2.; } else if (y > 1.) x = 3.; else { x = 4.; y = x; } return x + (y > 2. ? .5 : 0.);", \
      x > 0 ? (y > 0 ? 1.f : 2.f) : y > 1 ? 3 + (y > 2 ? .5f : 0) : 4.5f, 0) \
    X("float s = 0.; for (int i = 0; i < 5; i++) s += x * float(i); return s * .1;", x, 0) \
    X("float s = 0.; for (int i = 0; i < 100; i++) { s += .05; if (s > abs(x)) break; } return s;", \
      ({ float s = 0; for (int i = 0; i < 100; i++) { s += .05f; if (s > fabsf(x)) break; } s; }), .06f) \
    X("float s = 0.; for (float f = 0.; f < 30.; f += 1.) { if (mod(f, 2.) < 1.) continue; for (int j = 3; j > 0; --j) { if (f > abs(x) * 6.) break; s += .02 * float(j); } } return s;", \
      ({ float s = 0; for (int f = 1; f < 30; f += 2) if ((float)f <= fabsf(x) * 6) s += .12f; s; }), .001f) \
    X("float a = 1., b = x; for (int i = 0; i < 41; i++) { float t = a; a = b; b = t; } return a - b * .5;", x - .5f, 0) \
    X("for (int i = 0; i < 50; i++) { y -= .1; if (y < 0.) return float(i) * .1 + x; } return 9.;", y < 0 ? x : x + .1f * (float)(int)ceilf(y * 10 - 1.001f), .11f) \
    X("bool a = x > 0., b = y > 0.; if (a && !b || x < -2.) return 1.; if (a ^^ b) return 2.; return a == b ? 3. : 4.;", \
      (x > 0 && !(y > 0)) || x < -2 ? 1.f : (x > 0) != (y > 0) ? 2.f : 3.f, 0) \
    X("int i = int(x * 7000.) + 4000000, j = int(y * 2.) + 7; return float(i - i / j * j) * .3 + float(i % 3 - (i / 1000) % 5) * .5;", \
      ({ const int i = (int)(x * 7000.f) + 4000000, j = (int)(y * 2.f) + 7; (float)(i % j) * .3f + (float)(i % 3 - i / 1000 % 5) * .5f; }), .001f) \
    X("int i = int(x), j = 7 / 2; i += 3; return float(i % 3) + float(i / 2) * .25 + float(j) * .1;", (float)(((int)x + 3) % 3) + (float)(((int)x + 3) / 2) * .25f + .3f, .001f) \
    X("vec2 v = vec2(floor(x), 1.); return v == vec2(1.) ? 1. : v != vec2(2., 1.) ? 2. : 3.;", floorf(x) == 1 ? 1.f : floorf(x) != 2 ? 2.f : 3.f, 0) \
    X("float s = x; int n = 0; while (s < 9.) { s += .7; n++; } return s + float(n) * .1;", ({ float v = x; int n = 0; while (v < 9.f) { v += .7f; n++; } v + (float)n * .1f; }), .002f) \
    X("float s = 0.; do { s += 1.; if (s > y) continue; s += .5; } while (s < x); return s;", ({ float v = 0; do { v += 1; if (v > y) continue; v += .5f; } while (v < x); v; }), .002f) \
    X("float s = 0.; for (float a = .1; a < 3.; a += .1 + a * .2) s += a * x; return s;", ({ float v = 0; for (float a = .1f; a < 3.f; a += .1f + a * .2f) v += a * x; v; }), .01f) \
    X("float s = 0.; int n = int(x) + 3; for (int i = 0; i < n; i++) { if (i == 2) continue; s += float(i) * y; } return s;", ({ float v = 0; const int n = (int)x + 3; for (int i = 0; i < n; i++) { if (i == 2) continue; v += (float)i * y; } v; }), .01f) \
    X("float s = 0.; for (int i = 0; i < 40 && s < x; i++) s += .3; return s;", ({ float v = 0; for (int i = 0; i < 40 && v < x; i++) v += .3f; v; }), .002f) \
    X("float s = 0.; for (int i = 0; i < 20; i++) { s += float(i); if (s > x * 5.) i += 3; } return s;", ({ float v = 0; for (int i = 0; i < 20; i++) { v += (float)i; if (v > x * 5.f) i += 3; } v; }), .002f) \
    X("float s = 0., t = 0.; for (int i = 0; i < 64; i++) { float q = t * .1; if (q > 1.) { s += q * x; break; } t += .5 + s * y; } return s + t;", \
      ({ float v = 0, t = 0; for (int i = 0; i < 64; i++) { const float q = t * .1f; if (q > 1.f) { v += q * x; break; } t += .5f + v * y; } v + t; }), .01f) \
    X("float a[4] = float[4](1., 3., 5., x); int i = int(mod(floor(y * 10.), 4.)); return a[i] + a[3] + float(a.length());", \
      ({ const float a[4] = { 1, 3, 5, x }; const float w = floorf(y * 10); a[(int)(w - 4 * floorf(w / 4))] + a[3] + 4; }), .001f) \
    X("vec2 a[3]; for (int i = 0; i < 3; i++) a[i] = vec2(float(i), x); int k = x > 2. ? 1 : 2; a[k].x = 9.; a[k] += vec2(1., y); return a[0].x + a[1].x * 2. + a[2].x * 3. + a[1].y - a[2].y;", \
      ({ float a[3][2]; for (int i = 0; i < 3; i++) { a[i][0] = (float)i; a[i][1] = x; } const int k = x > 2.f ? 1 : 2; a[k][0] = 9; a[k][0] += 1; a[k][1] += y; a[0][0] + a[1][0] * 2 + a[2][0] * 3 + a[1][1] - a[2][1]; }), .002f) \
    X("vec3 v = vec3(x, y, 2.); int k = x > 2. ? 0 : x > 1. ? 1 : 2; return v[k] + v[1];", ({ const float v[3] = { x, y, 2 }; v[x > 2.f ? 0 : x > 1.f ? 1 : 2] + v[1]; }), .001f) \
    X("int i = int(x * 90.), j = int(y * 50.) + 60; return float((i & 63) | 128) + float(i ^ j) * .5 + float((i >> 2) + (j << 3)) + float(~i);", \
      ({ const int i = (int)(x * 90.f), j = (int)(y * 50.f) + 60; (float)((i & 63) | 128) + (float)(i ^ j) * .5f + (float)((i >> 2) + j * 8) + (float)~i; }), 0) \
    X("int i = 5; i <<= 2; i |= 1; i ^= 3; i &= 30; i >>= 1; return float(i) + x;", 11 + x, .001f) \
    X("return sinh(x * .5) + cosh(y);", sinhf(x * .5f) + coshf(y), .02f)
typedef struct { const char *body; float (*f)(float, float); float tol; } case_t;

static const char *const pre = "void mainImage(out vec4 c, in vec2 p) {\n";
/* Whole programs that must come out as this colour (0..255). */
static void wholes(void)
{
    static const struct { const char *src; int r, g, b; } w[] = {
        { "void main() { gl_FragColor = vec4(1.); if (gl_FragCoord.x > 0.) discard; gl_FragColor.r = 1.; }", 0, 0, 0 },
        { "float f(float x) { if (x > 0.) { for (int i = 0; i < 9; i++) if (x > 0.) discard; } return x; }\nvoid main() { gl_FragColor = vec4(1.); gl_FragColor.g = f(gl_FragCoord.x - 1000.); }", 255, 0, 255 },
        { "struct Ray { vec3 o, d; }; struct Hit { float t; bool on; Ray r; };\n"
          "Hit go(Ray r, float t) { Hit h = Hit(t, t > 1., r); h.r.o += r.d * t; return h; }\n"
          "void turn(inout Hit h) { h.t *= .5; h.r.o.z = 1.; }\n"
          "void main() { Hit h = go(Ray(vec3(0.), vec3(.1, .2, 0.)), gl_FragCoord.x > 0. ? 2. : 3.); turn(h); gl_FragColor = h.on ? vec4(h.r.o, h.t) : vec4(0.); }", 51, 102, 255 },
        { "const int N = 3; const vec3 pal[N] = vec3[N](vec3(1., 0., 0.), vec3(0., .2, 0.), vec3(0., 0., .4));\n"
          "void main() { vec3 s = vec3(0.); for (int i = 0; i < N; i++) s += pal[i]; gl_FragColor = vec4(s, 1.); }", 255, 51, 102 },
        { "struct S { vec2 p; float r; }; S all[2]; const float w[] = float[](.2, .4);\n"
          "void main() { all[0] = S(vec2(w[0]), 0.); all[1].r = w[1]; int k = gl_FragCoord.x > 0. ? 1 : 0; all[k].p.y = 1.; gl_FragColor = vec4(all[k].r, all[0].p.y, all[1].p.y, 1.); }", 102, 51, 255 },
        { "#define AA 2\n#define ON\n#if AA > 1 && defined(ON)\n#define V .2\n#elif 1\n#define V .4\n#else\n#define V 1.\n#endif\n"
          "#if AA == 1\n#define W 0.\n#elif defined(OFF) || (AA * 2 >= 4 && !defined OFF)\n#define W 1.\n#else\n#define W 0.\n#endif\n"
          "void main() { gl_FragColor = vec4(V, W, iMouse.x, 1.); }", 51, 255, 0 },
        /* two variables that end a round with the same value */
        { "void main() { float a = 0., b = 0., c = 0.; for (int i = 0; i < 100; i++) { a += float(i) * .01 * gl_FragCoord.y; c += b * .001; b = a; } gl_FragColor = vec4(a == b, c > 0., a > 0., 1.); }", 255, 255, 255 },
        /* what a function gives back stays as it was at its return */
        { "void half_(inout float x, out float y) { y = .2; if (x > 0.) { x *= .5; return; } x = 9.; y = 1.; }\n"
          "void mainImage(out vec4 color, in vec2 at) { color = vec4(0.); float a = at.x > 0. ? .8 : 0., b; half_(a, b); if (at.x > 0.) { color.rgb += vec3(a, b, 1.); return; } color.rgb = vec3(.1); color.rgb += vec3(1.); }", 102, 51, 255 },
        /* an index that is a constant only in the first round */
        { "void main() { float w[3]; int k = 2; for (int i = 0; i < 50; i++) { w[k] += .02; k = int(gl_FragCoord.x) < 0 ? 1 : 0; } gl_FragColor = vec4(w[0] > .97, w[1], w[2] * 10., 1.); }", 255, 0, 51 },
        /* the first values are constants: 64 rounds must not be written out */
        { "void main() { float t = 0., s = 0.; for (int i = 0; i < 64; i++) { float p = t * .1; for (int j = 0; j < 4; j++) s += sin(p * float(j)) * sin(p) * p + cos(p); t += .1 + s * .001; } gl_FragColor = vec4(t > 6., 0., 1., 1.); }", 255, 0, 255 },
    };
    for (u32 i = 0; i < CZ_ARRAY_SIZE(w); i++) {
        tgl_error_t err;
        sl_prog_t *p = build(w[i].src, &err);
        CHECK(p, "%s: %s", w[i].src, err.msg);
        if (!p) continue;
        static u16 px[32 * 4];
        CHECK(sl_draw(p, NULL, 0, 0, NULL, px, 32, 4, 1), "drawn");
        const u16 want = cz_v3d_565_of8(w[i].r, w[i].g, w[i].b);
        CHECK(px[0] == want && px[127] == want, "%s: %04x, not %04x", w[i].src, px[0], want);
        CHECK(p->words < 1000, "%s: %u words", w[i].src, p->words);
        sl_free(p);
    }
}

static void errors(void)
{
    static const struct { const char *src, *want; int line; } bad[] = {
        { "void main() { gl_FragColor = vec4(1.) }", "';' expected before '}'", 1 },
        { "void main() {\n  float a = b;\n}", "b is not declared", 2 },
        { "void main() {\n\n  vec3 a = vec2(1.);\n}", "vec3 expected, not vec2", 3 },
        { "void main() { float a = 1; int b = 1.5; }", "int expected, not float", 1 },
        { "void main() { while (1.) {} }", "a condition must be bool", 1 },
        { "void main() { do {} for (;;); }", "'while' expected", 1 },
        { "void main() { float s; for (int i = 0; i < 1000; i++) for (int j = 0; j < 1000; j++) s += sin(s + gl_FragCoord.x); gl_FragColor = vec4(s); }", "too slow", 0 },
        { "float f(float x) { return f(x); } void main() { gl_FragColor = vec4(f(1.)); }", "no recursion", 1 },
        { "void main() { gl_FragColor = texture2D(iChannel4, vec2(0.)); }", "iChannel4 is not available", 1 },
        { "uniform samplerCube s; void main() {}", "only sampler2D", 1 },
        { "uniform sampler2D a, b, c, d, e; void main() {}", "at most 4 textures", 1 },
        { "uniform sampler2D a[2]; void main() {}", "no arrays of samplers", 1 },
        { "uniform sampler2D a; void main() { gl_FragColor = texture(a, vec2(0.)) + texture(iChannel0, vec2(0.)); }", "either iChannel0", 1 },
        { "uniform float iChannel0; void main() { gl_FragColor = vec4(iChannel0); }", "iChannel0 is another type", 1 },
        { "void main() { sampler2D s; }", "a sampler2D is a uniform or a parameter", 1 },
        { "sampler2D s; void main() { }", "a sampler2D is a uniform or a parameter", 1 },
        { "uniform sampler2D s; void main() { gl_FragColor = vec4(s); }", "a sampler2D is a uniform or a parameter", 1 },
        { "uniform sampler2D s; void main() { gl_FragColor = s * 2.; }", "does not work on sampler2D", 1 },
        { "void f(out sampler2D s) {} void main() { }", "a sampler2D is a uniform or a parameter", 1 },
        { "uniform sampler2D a, b; void main() { gl_FragColor = texture(gl_FragCoord.x > 9. ? a : b, vec2(0.)); }", "must not depend on the pixel", 1 },
        { "uniform sampler2D s; void main() { gl_FragColor = texture(s, vec2(0.), 1.); }", "no bias", 1 },
        { "uniform sampler2D s; void main() { gl_FragColor = texture(s, .5); }", "texture(sampler2D, vec2)", 1 },
        { "uniform sampler2D s; void main() { gl_FragColor = texelFetch(s, ivec2(0), 1); }", "only level 0", 1 },
        { "uniform sampler2D s; void main() { gl_FragColor = textureLod(s, vec2(0.), 0.); }", "there is no textureLod()", 1 },
        { "uniform sampler2D s; void main() { vec4 c; for (int i = 0; i < 65; i++) c += texture(s, gl_FragCoord.xy * float(i)); gl_FragColor = c; }", "more than 64 texture lookups", 1 },
        { "uniform sampler2D s; void main() { vec4 c; while (c.x < 1.) c += texture(s, c.xy) + .1; gl_FragColor = c; }", "a loop that reads a texture", 1 },
        { "void main() { gl_FragCoord.x = 1.; }", "gl_FragCoord cannot be changed", 1 },
        { "void main() { vec2 a; a.xx = vec2(1.); }", "assigned to twice", 1 },
        { "void main() { vec2 a; a.z = 1.; }", "vec2 has no .z", 1 },
        { "void main() { vec3 a = vec3(1., 2.); }", "vec3 needs 3 numbers, not 2", 1 },
        { "void main() { float a[3]; a[3] = 1.; }", "the index 3 is outside a", 1 },
        { "void main() { float a[3]; a = 1.; }", "a is an array", 1 },
        { "void main() { float a[3]; a[1.] = 1.; }", "an index is an int, this is float", 1 },
        { "void main() { float a[2] = float[](1., 2., 3.); }", "a has 2 elements, not 3", 1 },
        { "void main() { float a[1000]; }", "1 to 64 elements", 1 },
        { "void main() { float a[int(gl_FragCoord.x)]; }", "a constant int", 1 },
        { "void main() { float a[]; }", "needs its values or a size", 1 },
        { "struct R { vec3 o; float t; };\nvoid main() { R r; r.d = 1.; }", "R has no .d", 2 },
        { "struct R { vec3 o; float t; }; void main() { R r = R(vec3(1.)); }", "R() takes 2 values", 1 },
        { "struct R { vec3 o; float t; }; void main() { R r; vec4 v = vec4(r); }", "a struct is not a number", 1 },
        { "struct R { vec3 o; float t; }; void main() { R r; r = r + r; }", "does not work on a struct", 1 },
        { "struct R { mat4 a; mat4 b; float c; }; void main() {}", "at most 16 fields and 32 numbers", 1 },
        { "void main() { int x = 1 << int(gl_FragCoord.x); }", "only by a constant", 1 },
        { "void main() { int x = 1103515245; }", "int is exact up to 16777216", 1 },
        { "void main() { vec3 a = 0.; }", "vec3 expected, not float: write vec3(x)", 1 },
        { "float f(vec2 p) { return p.x; } void main() { gl_FragColor = vec4(f(1.)); }", "f() does not take (float)", 1 },
        { "#if 1 +\nvoid main() {}\n#endif", "#if needs a value", 1 },
        { "#if (1\nvoid main() {}\n#endif", "')' expected", 1 },
        { "void main() { foo(); }", "there is no function foo", 1 },
        { "float x;", "is missing", 1 },
        { "#define A(x) x\nvoid main() { A(1; }", "')' of the macro A is missing", 2 },
        { "#if 1\nvoid main() {}", "#endif is missing", 0 },
        { "void main() { if (1.) {} }", "a condition must be bool, this is float", 1 },
        { "void main() {", "'}' is missing", 1 },
        { "varying vec2 uv; void main() {}", "nothing comes from a vertex shader", 1 },
        { "void main() { gl_FragColor = vec4(1. & 2.); }", "'&' does not work on float and float", 1 },
    };
    tgl_error_t err;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(bad); i++) {
        sl_prog_t *p = build(bad[i].src, &err);
        CHECK(!p && strstr(err.msg, bad[i].want) && (!bad[i].line || err.line == bad[i].line), "%s: %s (line %d)", bad[i].src, p ? "compiled" : err.msg, err.line);
        sl_free(p);
    }
    static char s[65536];
    for (int k = 0; k < 4; k++) {               /* an error, not a stack overflow */
        int n = sprintf(s, "%sfloat x = p.x;\n", pre);
        for (int i = 0; i < 5000; i++) n += sprintf(s + n, "%s", k == 0 ? (i ? "(" : "x = (") : k == 1 ? "{" : k == 2 ? (i ? "-sin(" : "x = -sin(") : "if (x > 0.)");
        if (k != 1) n += sprintf(s + n, k == 3 ? "x = 1." : "1.");
        for (int i = 0; i < 5000 && k < 3; i++) n += sprintf(s + n, "%s", k == 1 ? "}" : ")");
        n += sprintf(s + n, "; }");
        sl_prog_t *p = build(s, &err);
        CHECK(!p && (strstr(err.msg, "too deep") || strstr(err.msg, "too long")), "nested %d: %s", k, p ? "compiled" : err.msg);
        sl_free(p);
    }
    /* too many values at once, and too long */
    int n = sprintf(s, "%svec2 q = p * .01; float s = 0.;\n", pre);
    for (int i = 0; i < 80; i++) n += sprintf(s + n, "float a%d = sin(q.x * %d.5) + q.y;\n", i, i);
    for (int i = 0; i < 80; i++) n += sprintf(s + n, "s = s * a%d + fract(a%d);\n", i, 79 - i);
    n += sprintf(s + n, "c = vec4(s); }");
    sl_prog_t *p = build(s, &err);
    CHECK(!p && strstr(err.msg, "too many values"), "%s", p ? "compiled" : err.msg);
    sl_free(p);
    n = sprintf(s, "%sfloat s = p.x;\n", pre);
    for (int i = 0; i < 400; i++) n += sprintf(s + n, "s = sin(s + %d.);\n", i);
    n += sprintf(s + n, "c = vec4(s); }");
    p = build(s, &err);
    CHECK(!p && strstr(err.msg, "too long"), "%s", p ? "compiled" : err.msg);
    sl_free(p);
}

/* What the driver must refuse, made from a good program. */
static void refuse(void)
{
    tgl_error_t err;
    sl_prog_t *p = build("uniform float k; void main() { float s = k; for (int i = 0; i < 60; i++) { s = sin(s + gl_FragCoord.x); if (s < 0.) break; } gl_FragColor = vec4(s, iTime, 0., 1.); }", &err);
    CHECK(p && !v3d_user_check(p->code, p->words, p->inputs, p->lookups), "a good program");
    if (!p) return;
    CHECK(v3d_user_check(p->code, p->words, p->inputs - 1, p->lookups), "more uniforms than there are");
    CHECK(v3d_user_check(p->code, p->words - 1, p->inputs, p->lookups), "cut off");
    static const u8 evil[] = { 15, 36, 37, 38, 40, 41, 42, 43, 45, 47, 48, 49, 50, 51, 56, 57, 58, 59, 60, 61, 62, 63 };
    const u64 keep = p->code[4];
    for (u32 i = 0; i < sizeof(evil); i++) for (int pipe = 0; pipe < 2; pipe++) {
        p->code[4] = (v3d_qpu_nop(QPU_SIG_NONE) & ~(63ull << (pipe ? 32 : 38))) | (u64)evil[i] << (pipe ? 32 : 38);
        CHECK(v3d_user_check(p->code, p->words, p->inputs, p->lookups) == 5, "write address %u", evil[i]);
    }
    static const u8 read[] = { 33, 34, 36, 37, 38, 40, 41, 42, 43, 48, 49, 50, 51 };
    for (u32 i = 0; i < sizeof(read); i++) for (int port = 0; port < 2; port++) {
        p->code[4] = (v3d_qpu_nop(QPU_SIG_NONE) & ~(63ull << (port ? 12 : 18))) | (u64)read[i] << (port ? 12 : 18);
        CHECK(v3d_user_check(p->code, p->words, p->inputs, p->lookups) == 5, "read address %u", read[i]);
    }
    for (u32 sig = 0; sig < 15; sig++) if (sig != 1 && sig != 4 && sig != 5 && sig != 13 && sig != 14) {
        p->code[4] = v3d_qpu_nop(sig);
        CHECK(v3d_user_check(p->code, p->words, p->inputs, p->lookups) == 5, "signal %u", sig);
    }
    p->code[4] = v3d_qpu_nop(QPU_SIG_LOAD_IMM) | 4ull << 57;
    CHECK(v3d_user_check(p->code, p->words, p->inputs, p->lookups), "a semaphore");
    p->code[4] = keep;
    for (u32 i = 0; i < p->words; i++) if (p->code[i] >> 60 == 15u) {
        const u64 b = p->code[i];
        p->code[i] = (b & ~0xffffffffull) | (u32)(-8 * (int)(i + 5));
        CHECK(v3d_user_check(p->code, p->words, p->inputs, p->lookups), "a branch to before the program");
        p->code[i] = (b & ~0xffffffffull) | (u32)(8 * (int)p->words);
        CHECK(v3d_user_check(p->code, p->words, p->inputs, p->lookups), "a branch past the program");
        p->code[i] = b | 1ull << 50;
        CHECK(v3d_user_check(p->code, p->words, p->inputs, p->lookups), "a branch to a register");
        p->code[i] = b;
    }
    sl_free(p);
}

/* ---- textures and targets ------------------------------------------------------------------ */
static void tmu(void *ctx, const float s[16], const float t[16], const u32 p[2], u32 out[16])
{
    const sl_bind_t *b = ctx;                   /* p: here only which texture  */
    u32 w, h;
    cz_v3d_tex_size(b->tex[p[0]], 0, &w, &h);
    CHECK(w && p[1] == 77 + p[0], "the parameters of a lookup");
    for (int l = 0; l < 16; l++) {
        if(b->linear[p[0]]){
            float u=fminf(w-1,fmaxf(0,s[l]*w-.5f)),v=fminf(h-1,fmaxf(0,t[l]*h-.5f));
            u32 ix=(u32)u,iy=(u32)v,fx=(u32)((u-ix)*256),fy=(u32)((v-iy)*256);
            u32 sum[4]={0};
            for(u32 j=0;j<2;j++)for(u32 i=0;i<2;i++){
                u32 pixel=cz_v3d_tex_pixel(b->tex[p[0]],0,CZ_MIN(ix+i,w-1),CZ_MIN(iy+j,h-1));
                u32 weight=(i?fx:256-fx)*(j?fy:256-fy);
                for(int k=0;k<4;k++)sum[k]+=weight*((pixel>>(k*8))&255);
            }
            out[l]=0;
            for(int k=0;k<4;k++)out[l]|=((sum[k]+32768)>>16)<<(8*k);
            continue;
        }
        const float x = floorf(s[l] * (float)w), y = floorf(t[l] * (float)h);
        out[l] = cz_v3d_tex_pixel(b->tex[p[0]], 0, x > 0 ? CZ_MIN((u32)x, w - 1) : 0, y > 0 ? CZ_MIN((u32)y, h - 1) : 0);
    }
}
/* As the driver does it: into the target, row 0 at gl_FragCoord.y = 0.5. */
static u64 target_steps;
static bool qpu_target(const char *name, const sl_prog_t *p, const u32 *u, const sl_bind_t *b, int target)
{
    u32 w, h, unif[SL_MAX_INPUTS + 2 * SL_MAX_LOOKUPS];
    cz_v3d_tex_size(target, 0, &w, &h);
    sl_inputs(p, u, 1, 7, b, (int)w, (int)h, unif);
    for (u32 i = 0; i < p->lookups; i++) { unif[p->inputs + 2 * i] = p->lookup[i]; unif[p->inputs + 2 * i + 1] = 77u + p->lookup[i]; }
    const u32 bad = v3d_user_check(p->code, p->words, p->inputs, p->lookups);
    CHECK(!bad, "%s: the driver refuses word %u of %u", name, bad - 1, p->words);
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x += 16) {
        static qsim_t s;
        memset(&s, 0, sizeof(s));
        s.code = p->code; s.words = p->words; s.unif = unif; s.unif_words = p->inputs + 2 * p->lookups;
        s.tmu = tmu; s.tmu_ctx = (void *)(uintptr_t)b;
        for (u32 l = 0; l < 16; l++) { s.vary[0][l] = (float)(x + l) + .47f; s.vary[1][l] = (float)y + .53f; }
        if (qsim_run(&s, 4000000)) { CHECK(false, "%s: %s", name, s.err); return false; }
        target_steps+=s.instructions;
        cz_v3d_tex_write(target, 0, x, y, 16, 1, s.color, 16);
    }
    return true;
}
/* The most instructions that 16 pixels of a w x h picture take, with the
 * program as the driver would check it. */
static u32 qpu_steps(const char *name, const u64 *code, u32 words, const sl_prog_t *p, const sl_bind_t *b, int w, int h)
{
    u32 unif[SL_MAX_INPUTS + 2 * SL_MAX_LOOKUPS], most = 0;
    sl_inputs(p, NULL, 1, 7, b, w, h, unif);
    for (u32 i = 0; i < p->lookups; i++) { unif[p->inputs + 2 * i] = p->lookup[i]; unif[p->inputs + 2 * i + 1] = 77u + p->lookup[i]; }
    const u32 bad = v3d_user_check(code, words, p->inputs, p->lookups);
    CHECK(!bad, "%s: the driver refuses word %u of %u", name, bad - 1, words);
    for (int y = 0; y < h; y += 7) for (int x = 0; x < w; x += 16) {
        static qsim_t s;
        memset(&s, 0, sizeof(s));
        s.code = code; s.words = words; s.unif = unif; s.unif_words = p->inputs + 2 * p->lookups;
        s.tmu = tmu; s.tmu_ctx = (void *)(uintptr_t)b;
        for (int l = 0; l < 16; l++) { s.vary[0][l] = (float)(x + l) + .47f; s.vary[1][l] = (float)y + .53f; }
        if (qsim_run(&s, 4000000)) { CHECK(false, "%s: %s", name, s.err); return 0; }
        most = CZ_MAX(most, (u32)s.instructions);
    }
    return most;
}
/* The largest difference of a channel, how many pixels have one. */
static int apart(int a, int b, u32 *many)
{
    u32 w, h;
    int worst = 0;
    *many = 0;
    cz_v3d_tex_size(a, 0, &w, &h);
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
        const u32 p = cz_v3d_tex_pixel(a, 0, x, y), q = cz_v3d_tex_pixel(b, 0, x, y);
        *many += p != q;
        for (int i = 0; i < 32; i += 8) worst = CZ_MAX(worst, abs((int)(p >> i & 255) - (int)(q >> i & 255)));
    }
    return worst;
}
static void raw_text(const char *file, int which, char *to)     /* the which-th R"(...)" of a sketch */
{
    static char all[32768];
    FILE *f = fopen(file, "rb");
    CHECK(f, "%s", file);
    all[f ? fread(all, 1, sizeof(all) - 1, f) : 0] = 0;
    if (f) fclose(f);
    char *p = all;
    for (int i = 0; i <= which && p; i++) p = strstr(p + (i > 0), "R\"(");
    char *e = p ? strstr(p, ")\"") : NULL;
    CHECK(e, "%s has no text %d", file, which);
    to[0] = 0;
    if (e) { memcpy(to, p + 3, (size_t)(e - p - 3)); to[e - p - 3] = 0; }
}

static void uniform_variants(const sl_bind_t *bind, int a, int b)
{
    static const char src[] =
        "uniform sampler2D paper, brush; uniform vec4 control;"
        "void main(){ vec2 p=gl_FragCoord.xy/iResolution.xy;"
        "if(control.z < -1.5){ vec4 c=texture(paper,p);"
        "if(control.x > 0.) c=mix(c,texture(brush,1.-p),control.x);"
        "gl_FragColor=c*control.y; return; }"
        "gl_FragColor=(texture(paper,p.yx)+texture(brush,1.-p.yx)"
        "+texture(paper,vec2(.25,.75)))*(control.y*.25); }";
    static const float values[][4] = {
        { 0, 1, -2, 0 }, { .25f, 1, -2, 0 }, { .75f, .5f, -3, 1 },
        { .5f, 1, -1.5f, 0 }, { -1, .5f, 0, 0 }, { -1, .5f, -2, 0 }
    };
    tgl_error_t err;
    sl_prog_t *p = sl_compile_qpu(src, sizeof(src) - 1, &err, false);
    CHECK(p, "uniform branches: %s", err.msg);
    if (!p) return;
    CHECK(p->nguards == 2 && p->uniforms == 4, "two guards on a vec4");
    CHECK(sl_specialize(p, NULL) == p, "missing uniforms use generic code");
    static const u32 exceptional[] = {0x80000000u, 1u, 0x7f800000u, 0xff800000u, 0x7fc00000u};
    for (u32 i = 0; i < CZ_ARRAY_SIZE(exceptional); ++i) {
        const u32 u[] = { exceptional[i], 0, 0xc0000000u, 0 };
        CHECK(sl_specialize(p, u) == p, "exceptional input %u keeps generic code", i);
    }
    const sl_prog_t *mixed = NULL;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(values); i++) {
        u32 u[4], many;
        memcpy(u, values[i], sizeof(u));
        const sl_prog_t *q = sl_specialize(p, u);
        const u32 reads = values[i][2] < -1.5f ? (values[i][0] > 0 ? 2 : 1) : 3;
        CHECK(q && q->lookups == reads && reads < p->lookups, "case %u expects %u reads", i, reads);
        if (!q) continue;
        if (i == 1) mixed = q;
        if (i == 2) CHECK(q == mixed, "varying values reuse the same branch");
        CHECK(sl_draw_target(p, u, 1, 7, bind, a) && qpu_target("uniform variant", q, u, bind, b),
              "uniform case %u drawn", i);
        const int d = apart(a, b, &many);
        CHECK(d <= 1, "uniform case %u: %u pixels differ, by %d", i, many, d);
    }
    sl_free(p);
}

static void textures(void)
{
    tgl_error_t err;
    char src[8192];
    u32 many;
    /* what a target may be */
    static const u32 no[][2] = { { 0, 32 }, { 32, 0 }, { 31, 32 }, { 33, 32 }, { 16, 16 }, { 352, 32 }, { 32, 224 }, { 0xffffffe0u, 32 }, { 1u << 31, 1u << 31 } };
    for (u32 i = 0; i < CZ_ARRAY_SIZE(no); i++) CHECK(cz_v3d_target_create(no[i][0], no[i][1]) == -CZ_EINVAL, "target %u x %u", no[i][0], no[i][1]);
    int ids[CZ_V3D_TEX_MAX];
    for (int again = 0; again < 3; again++) {
        for (u32 i = 0; i < CZ_V3D_TEX_MAX; i++) CHECK((ids[i] = cz_v3d_target_create(32, 32)) > 0, "target %u", i);
        CHECK(cz_v3d_target_create(32, 32) == -CZ_ENOMEM, "one too many");
        for (u32 i = 0; i < CZ_V3D_TEX_MAX; i++) cz_v3d_tex_free(ids[i]);
    }
    const int a = cz_v3d_target_create(96, 32), b = cz_v3d_target_create(96, 32), corners = cz_v3d_tex_create(2, 2);
    CHECK(cz_v3d_tex_pixel(a, 0, 95, 31) == 0 && cz_v3d_tex_levels(a) == 1, "empty at first, one level");
    static const u32 four[4] = { 0x40302010, 0x80706050, 0xc0b0a090, 0xffeeddcc };
    cz_v3d_tex_write(corners, 0, 0, 0, 2, 2, four, 2);

    static const char *const at_most_1[] = {
        "void main() { gl_FragColor = vec4(.1, .5, .9, .25); }",
        "void main() { gl_FragColor = vec4(gl_FragCoord.x / 255., gl_FragCoord.y / 255., iResolution.x / 255., iResolution.y / 255.); }",
        "void main() { if (gl_FragCoord.x > 40.) discard; gl_FragColor = vec4(1., .5, .2, .7); }",
        "void main() { gl_FragColor = texture(iChannel2, gl_FragCoord.xy / iResolution.xy); }",
        "uniform sampler2D a, b, corners; void main() { gl_FragColor = texelFetch(corners, ivec2(gl_FragCoord.xy) / ivec2(48, 16), 0); }",
        "uniform sampler2D a, b, corners; void main() { gl_FragColor = vec4(vec2(textureSize(corners, 0)), vec2(textureSize(a, 0))) / 255.; }",
        "uniform sampler2D a, b, corners; void main() { gl_FragColor = texture(corners, gl_FragCoord.xy * 10. - 200.); }",       /* clamped */
        "uniform sampler2D a, b, c; vec4 get(in sampler2D s, vec2 p) { return texture(s, p).wzyx; }"
        "void main() { vec4 sum = vec4(0.); for (int i = 0; i < 9; i++) sum += get(c, vec2(float(i) * .1, gl_FragCoord.y / 32.)); gl_FragColor = sum / 9.; }",
        /* Independent lookups must return in request order, including
         * the third one after reusing the first result slot. */
        "void main(){vec2 p=gl_FragCoord.xy/iResolution.xy;"
        "gl_FragColor=vec4(texture(iChannel2,p).r,texture(iChannel2,1.-p).g,"
        "texture(iChannel2,p.yx).b,1.);}",
        /* A coordinate computed from the first result cannot be prefetched. */
        "void main(){vec2 p=gl_FragCoord.xy/iResolution.xy;"
        "gl_FragColor=texture(iChannel2,texture(iChannel2,p).rg);}",
        /* behind a loop and a branch that stay in the program, and inside of an if */
        "uniform sampler2D a, b, c; void main() { float s = 0.; for (int i = 0; i < 90; i++) { s += sin(s + float(i) + gl_FragCoord.x); if (s > 4.) break; }"
        "if (s < 0.) { s = sin(s) * cos(s) + sin(s * 3.) + tan(s) + sin(s * 7.) + cos(s * 3.); s = sin(s) * .5; }"
        "vec4 k = texture(c, vec2(.2)); if (gl_FragCoord.x > 30.) k = texture(c, gl_FragCoord.xy / 96.); gl_FragColor = k * .9 + (s > 0. ? .05 : 0.); }",
        /* the result of 1/x and a lookup both want r4 */
        "uniform sampler2D a, b, c; void main() { float r = 1. / gl_FragCoord.x; vec4 k = texture(c, vec2(r * 9., inversesqrt(gl_FragCoord.y))); gl_FragColor = k * exp2(-r) + r * .1; }",
    };
    const sl_bind_t bind = { .tex = { 0, 0, corners } }, bound = { .tex = { corners, corners, corners } };
    uniform_variants(&bound, a, b);
    for (u32 i = 0; i < CZ_ARRAY_SIZE(at_most_1); i++) {
        sl_prog_t *p = build(at_most_1[i], &err);
        CHECK(p, "%s: %s", at_most_1[i], err.msg);
        if (!p) continue;
        const sl_bind_t *use = strstr(at_most_1[i], "textureSize") ? &bound : &bind;
        CHECK(sl_draw_target(p, NULL, 1, 7, use, a) && qpu_target(at_most_1[i], p, NULL, use, b), "drawn");
        const int d = apart(a, b, &many);
        CHECK(d <= 1, "%s: %u pixels differ, by %d", at_most_1[i], many, d);
        if (i == 0) CHECK(cz_v3d_tex_pixel(a, 0, 95, 31) == 0x40e6801a, "a constant: %08x", cz_v3d_tex_pixel(a, 0, 95, 31));
        if (i == 1) CHECK(cz_v3d_tex_pixel(a, 0, 3, 0) >> 16 == 0x2060 && (cz_v3d_tex_pixel(b, 0, 90, 30) & 0xfefe) == (0x1e5a & 0xfefe), "row 0 is at y = 0.5: %08x", cz_v3d_tex_pixel(b, 0, 90, 30));
        if (i == 2) CHECK(cz_v3d_tex_pixel(b, 0, 41, 9) == 0 && cz_v3d_tex_pixel(b, 0, 39, 9) >> 25 == 178 >> 1, "discard: %08x %08x", cz_v3d_tex_pixel(b, 0, 41, 9), cz_v3d_tex_pixel(b, 0, 39, 9));
        if (i == 3 || i == 4)
            for (int k = 0; k < 4; k++) CHECK(cz_v3d_tex_pixel(b, 0, k & 1 ? 95 : 0, k & 2 ? 31 : 0) == four[k], "corner %d: %08x", k, cz_v3d_tex_pixel(b, 0, k & 1 ? 95 : 0, k & 2 ? 31 : 0));
        sl_free(p);
    }
    /* avatar_cat uses a sampled reflection and a moving set of finite emitters.
     * Exercise both shader variants with the driver's instruction checker. */
    FILE *room = fopen("examples/zclaw/avatar/sketch/avatar_cat.glsl", "rb");
    CHECK(room, "avatar_cat lighting source");
    if (room) {
        src[fread(src, 1, sizeof(src)-1, room)] = 0;
        fclose(room);
        sl_prog_t *p = build(src, &err);
        CHECK(p && p->uniforms == 41 && p->lookups == 6, "avatar_cat shader layout or compilation failed");
        if (p && p->uniforms == 41) {
            u32 words;
            const u64 *code = sl_code(p, false, &words);
            CHECK(!v3d_user_check(code, words, p->inputs, p->lookups), "avatar_cat LCD program rejected");
            for (int target = 0; target < 2; target++) {
                u32 count;
                const u64 *tail = sl_code(p, target, &count);
                CHECK(count >= 8 && tail[count-4] == v3d_qpu_write_tlb_z(QPU_SIG_SB_WAIT) &&
                      tail[count-3] == v3d_qpu_write_tlb_color(QPU_SIG_PROG_END) &&
                      tail[count-2] == v3d_qpu_nop(QPU_SIG_NONE) &&
                      tail[count-1] == v3d_qpu_sb_unlock(), "compact fullscreen scoreboard tail");
            }
            float values[41] = {
                -30,-12,5, -15,4,-2, 30,-12,5, 15,4,-2,
                -27,30,0, -4,-7,1, 27,30,0, 4,-7,1,
                15.65f,15.65f,8.12f,8.12f,
                1,.5f,.2f, .8f,.3f,.6f, .8f,.6f,.2f, 1,.2f,.1f, 1.f
            };
            u32 u[41];
            memcpy(u, values, sizeof(u));
            int ra=cz_v3d_target_create(128,64),rb=cz_v3d_target_create(128,64);
            const sl_bind_t lights={.tex={corners,corners},.linear={true,true}};
            target_steps=0;
            CHECK(sl_draw_target(p,u,1,7,&lights,ra) && qpu_target("avatar_cat",p,u,&lights,rb), "avatar_cat picture");
            int delta = apart(ra,rb,&many);
            printf("  avatar_cat: %u LCD words, %u mean target steps, %u pixels differ, worst %d/255\n",
                   words,(u32)(target_steps/512),many,delta);
            CHECK(delta<=1, "avatar_cat shader: worst error %d",delta);
            cz_v3d_tex_free(ra);
            cz_v3d_tex_free(rb);
        }
        sl_free(p);
    }
    FILE *steam=fopen("examples/zclaw/avatar/sketch/steam.glsl","rb");
    CHECK(steam,"avatar_cat steam source");
    if(steam){
        src[fread(src,1,sizeof(src)-1,steam)]=0;
        fclose(steam);
        sl_prog_t *p=build(src,&err);
        CHECK(p && p->uniforms==10,"avatar_cat steam shader %s",err.msg);
        if(p && p->uniforms==10){
            u32 words;
            const u64 *code=sl_code(p,true,&words);
            CHECK(!v3d_user_check(code,words,p->inputs,p->lookups),"avatar_cat steam target rejected");
            /* Keep each simulation's history on its own target, including
             * eight unpowered ticks. Compare the accumulated error. */
            int cpu[2]={cz_v3d_target_create(96,32),a};
            int gpu[2]={cz_v3d_target_create(96,32),b};
            for (int like=0;like<2;like++){
                target_steps=0;
                float args[10]={19,20,.86f,0,.03f,-.03f,48,1,.86f,.86f};
                u32 u[CZ_ARRAY_SIZE(args)],worst=0;
                for(int n=0;n<12;n++){
                    int srcId=n&1,dstId=srcId^1;
                    sl_bind_t ref={.tex={cpu[srcId]},.linear={true}};
                    sl_bind_t sim={.tex={gpu[srcId]},.linear={true}};
                    memcpy(u,args,sizeof(u));
                    CHECK(sl_draw_target(p,u,1,7,&ref,cpu[dstId]),"steam reference");
                    sl_like_v3d=like;
                    CHECK(qpu_target("steam",p,u,&sim,gpu[dstId]),"steam frame");
                    sl_like_v3d=0;
                    u32 delta=apart(cpu[dstId],gpu[dstId],&many);
                    worst=CZ_MAX(worst,delta);
                    args[3]=1;
                    if(n==3)args[2]=args[8]=args[9]=0;
                }
                u32 mass=0;
                for(int y=0;y<14;y++)for(int x=0;x<96;x++)
                    mass+=(cz_v3d_tex_pixel(gpu[0],0,x,y)>>16)&255;
                printf("  steam %s: %u words, %u mean steps, worst %u/255, lingering density %u\n",
                       like?"truncated":"exact",words,(u32)(target_steps/(12*192)),worst,mass);
                CHECK(mass>255 && worst<=2,"steam feedback");
            }
            cz_v3d_tex_free(cpu[0]);
            cz_v3d_tex_free(gpu[0]);
        }
        sl_free(p);
    }
    cz_v3d_tex_free(corners);
    CHECK(!cz_v3d_tex_pixel(corners, 0, 0, 0), "a freed texture");

    /* the ink of examples/tinygl/ink.c: both ways for 64 steps, from the same start */
    raw_text("examples/tinygl/ink.c", 0, src);
    sl_prog_t *drop = build(src, &err);
    CHECK(drop, "drop: %s", err.msg);
    raw_text("examples/tinygl/ink.c", 1, src);
    sl_prog_t *step = build(src, &err);
    CHECK(step && step->lookups == 5, "step: %s", err.msg);
    int cpu[2], qpu[2];
    for (int i = 0; i < 2; i++) { cpu[i] = cz_v3d_target_create(64, 64); qpu[i] = cz_v3d_target_create(64, 64); }
    for (sl_like_v3d = 0; drop && step && sl_like_v3d < 2; sl_like_v3d++) {
        CHECK(sl_draw_target(drop, NULL, 0, 0, NULL, cpu[0]) && sl_draw_target(drop, NULL, 0, 0, NULL, qpu[0]), "drop");
        for (int i = 0; i < 64; i++) {
            const sl_bind_t from_cpu = { .tex = { cpu[i & 1] } }, from_qpu = { .tex = { qpu[i & 1] } };
            const int like = sl_like_v3d;
            sl_like_v3d = 0;                    /* exact here, cut off there   */
            sl_draw_target(step, NULL, 0, 0, &from_cpu, cpu[~i & 1]);
            sl_like_v3d = like;
            if (!qpu_target("ink", step, NULL, &from_qpu, qpu[~i & 1])) break;
            if (i != 0 && i != 7 && i != 63) continue;
            const int d = apart(cpu[~i & 1], qpu[~i & 1], &many);
            printf("  ink, %s, step %d: %u of 4096 pixels differ, by %d/255 at most\n", like ? "cut off as on the V3D" : "exact", i + 1, many, d);
            CHECK(d <= 2, "ink step %d: %d", i + 1, d);
        }
    }
    sl_like_v3d = 0;
    if (step) printf("  ink: %u words, 5 lookups\n", step->words);
    /* what a pixel costs: the step into a target, the picture of the screen */
    raw_text("examples/tinygl/ink.c", 2, src);
    sl_prog_t *show = build(src, &err);
    CHECK(show && show->lookups == 1, "show: %s", err.msg);
    if (step && show) {
        const sl_bind_t from = { .tex = { qpu[0] }, .linear = { true } };
        u32 words;
        const u64 *plain = sl_code(show, false, &words);
        const u32 in_step = qpu_steps("ink step", step->code, step->words, step, &from, 64, 64);
        const u32 in_show = qpu_steps("ink show", show->code, show->words, show, &from, 320, 170);
        const u32 in_plain = qpu_steps("ink show, screen", plain, words, show, &from, 320, 170);
        printf("  ink step: %u words, %u instructions for 16 pixels; show: %u words, %u instructions; show for the screen: %u words, %u instructions\n",
               step->words, in_step, show->words, in_show, words, in_plain);
        CHECK(plain != show->code && words < show->words && in_plain < in_show, "the screen's program does not round: %u words, %u instructions", words, in_plain);
        CHECK(sl_code(step, true, &words) == step->code && words == step->words, "a target's program is the one that rounds");
    }
    sl_free(show);
    /* what the driver must refuse around a lookup */
    if (step) {
        u32 t = 0, s = 0, load = 0;
        for (u32 i = step->words; i-- > 0;) {
            const u32 to = (u32)(step->code[i] >> 38) & 63;
            if (to == 57) t = i;
            if (to == 56) s = i;
            if (step->code[i] >> 60 == 10) load = i;
        }
        const u32 n = step->words, in = step->inputs;
        u64 *c = step->code;
        #define BAD(what, change) do { u64 old[4096]; memcpy(old, c, n * 8); change; CHECK(v3d_user_check(c, n, in, 5), what); memcpy(c, old, n * 8); } while (0)
        CHECK(!v3d_user_check(c, n, in, 5), "a good one");
        CHECK(v3d_user_check(c, n, in, 4) && v3d_user_check(c, n, in, 6) && v3d_user_check(c, n, in, 0), "another number of lookups");
        CHECK(v3d_user_check(c, n, in + 1, 5), "uniforms that are not read: a lookup would take them");
        BAD("S without T reads any address", c[t] = v3d_qpu_nop(1));
        BAD("T twice", c[s] = c[t]);
        BAD("no load", c[load] = v3d_qpu_nop(1));
        BAD("a load too early", { c[load] = v3d_qpu_nop(1); c[t] = v3d_qpu_nop(10); });
        BAD("a lookup under a condition", c[s] = (c[s] & ~(7ull << 49)) | 2ull << 49);
        BAD("a uniform read by the same instruction", c[t] = (c[t] & ~(63ull << 18)) | (u64)QPU_R_UNIF << 18);
        BAD("TMU1", c[s] = (c[s] & ~(63ull << 38)) | 60ull << 38);
        /* a branch over the first lookup, and one back to before it */
        const u64 always = 15ull << 60 | 15ull << 52 | 1ull << 51 | (u64)QPU_W_NOP << 38 | (u64)QPU_W_NOP << 32;
        BAD("jumped over", c[t - 4] = always | (u32)(8 * (int)(load + 1 - (t - 4) - 4)));
        BAD("repeated", c[load + 1] = always | (u32)(8 * ((int)t - (int)(load + 1) - 4)));
    }
    sl_free(drop);
    sl_free(step);
    for (int i = 0; i < 2; i++) { cz_v3d_tex_free(cpu[i]); cz_v3d_tex_free(qpu[i]); }
    cz_v3d_tex_free(a);
    cz_v3d_tex_free(b);

    /* the moon: numbers in, one picture; the turn of the region */
    raw_text("examples/tinygl/moon.c", 0, src);
    const float in[11] = { 320, 170, 3.5f, 2, 0x5a0a, 0x1234, 200, 58, 34, 0, .5f };
    u32 u[11];
    memcpy(u, in, sizeof(u));
    static u16 px[320 * 170];
    both("moon.c", src, u, 0, px, 320, 170, 6);
    #define LUMA(x, y) (px[(y) * 320 + (x)] >> 5 & 63)
    CHECK(LUMA(200, 58) > 52 && LUMA(200, 100) < 48, "the moon is at (200, 58) from the top: %d, %d", LUMA(200, 58), LUMA(200, 100));
}

/* ---- random programs ------------------------------------------------------------------- */
static u32 seed = 1;
static u32 rnd(u32 n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }
static char text[32768];
static int at;
CZ_PRINTF(1, 2) static void say(const char *f, ...) { va_list ap; va_start(ap, f); at += vsnprintf(text + at, sizeof(text) - (size_t)at, f, ap); va_end(ap); }
static void number(int deep)
{
    static const char *const names[] = { "a", "b", "c", "v.x", "v.y", "v.z", "p.x", "p.y", "u", "iTime", "h.w", "h.q.x", "w[2]", "w[at(a)]", "l[at(b)].w", "l[1].q.y" };
    if (deep <= 0 || !rnd(4)) { if (rnd(3)) say("%s", names[rnd(16)]); else say("%d.%d", (int)rnd(4), (int)rnd(100)); return; }
    static const char *const one[] = { "sin", "cos", "abs", "floor", "fract", "sqrt", "sign", "-", "trunc", "half" };
    static const char *const two[] = { "min", "max", "mod", "step", "atan" };
    switch (rnd(7)) {
    case 0: say("%s(", one[rnd(10)]); number(deep - 1); say(")"); break;
    case 1: say("%s(", two[rnd(5)]); number(deep - 1); say(", "); number(deep - 1); say(")"); break;
    case 2: say("("); number(deep - 1); say(rnd(2) ? " < " : " >= "); number(deep - 1); say(" ? "); number(deep - 1); say(" : "); number(deep - 1); say(")"); break;
    case 3: say("dot(v, vec3("); number(deep - 1); say(", b, "); number(deep - 1); say("))"); break;
    default: say("("); number(deep - 1); say(" %c ", "+-**"[rnd(4)]); number(deep - 1); say(")");
    }
}
static void act(int deep, int loops)
{
    static const char *const to[] = { "a", "b", "c", "v.x", "v.zy", "v", "g", "h.w", "h", "w[at(c)]", "l[at(b)]", "l[at(a)].q.y", "w[1]" };
    static int id;
    switch (rnd(deep > 0 ? 9 : 5)) {
    default: {
        const u32 k = rnd(13);
        if (k == 8 || k == 10) { say("%s = %s;\n", to[k], rnd(2) ? "S(b, vec2(a, c))" : k == 8 ? "l[at(c)]" : "h"); break; }
        if (k > 8 && !rnd(12)) { say("if (a > 2.) discard;\n"); break; }
        say("%s %s ", to[k], rnd(3) ? "=" : rnd(2) ? "+=" : "*=");
        if (k == 4) { say("vec2("); number(1); say(", c)"); } else if (k == 5) { say("v.yzx * "); number(1); } else number(2);
        say(";\n");
        break;
    }
    case 4: say("bump(%s, ", rnd(2) ? "a" : "v.y"); number(1); say(");\n"); break;
    case 5: case 6:
        say("if ("); number(1); say(rnd(2) ? " < " : " > "); number(1);
        if (rnd(2)) { say(rnd(2) ? " && " : " || "); number(1); say(" > 0.5"); }
        say(") {\n");
        for (u32 i = rnd(3) + 1; i; i--) act(deep - 1, loops);
        if (loops && !rnd(3)) say(rnd(2) ? "break;\n" : "continue;\n");
        else if (!rnd(6)) { say("return "); number(1); say(";\n"); }
        say("}\n");
        if (rnd(2)) { say("else {\n"); act(deep - 1, loops); say("}\n"); }
        break;
    case 7: case 8:
        if (loops >= 2) { act(0, loops); break; }
        id++;
        const u32 kind = rnd(4);
        if (kind == 1) say("float i%d = a; while (i%d < 3.) { i%d += .7;\n", id, id, id);
        else if (kind == 2) say("for (float i%d = 0.; i%d < 3. + b && c < 9.; i%d += .4 + abs(b)) {\n", id, id, id);
        else say("for (int i%d = 0; i%d < %u; i%d++) {\n", id, id, rnd(3) ? rnd(5) : 10 + rnd(20), id);
        { const int me = id; if (rnd(2)) say("a += float(i%d) * .1;\n", me); }
        for (u32 i = rnd(3) + 1; i; i--) act(deep - 1, loops + 1);
        say("}\n");
    }
}
extern int sl_unroll;

static void test_small_unroll(void)
{
    static const int trips[] = { 12, 16, 17 };
    const int keep = sl_unroll;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(trips); i++) {
        char src[256];
        snprintf(src, sizeof(src), "void main(){vec2 p=gl_FragCoord.xy*.003;"
                 "for(int i=0;i<%d;i++)p=fract(p.yx*.319+p*p+.33);"
                 "gl_FragColor=vec4(p,0.,1.);}", trips[i]);
        u16 pic[2][32 * 12];
        bool ok = true;
        for (int mode = 0; mode < 2; mode++) {
            sl_unroll = mode ? 0 : keep;
            tgl_error_t err;
            sl_prog_t *p = build(src, &err);
            CHECK(p, "simple loop %d: %s", trips[i], err.msg);
            if (!p) { ok = false; break; }
            bool rolled = false;
            for (u32 k = 0; k < p->nraw; k++) rolled |= p->raw[k].op == SL_LOOP;
            CHECK(rolled == (mode || trips[i] > 16), "simple loop %d, mode %d", trips[i], mode);
            ok &= on_qpu("simple loop", p, NULL, 1.f, pic[mode], 32, 12, 1);
            sl_free(p);
        }
        sl_unroll = keep;
        CHECK(ok && !memcmp(pic[0], pic[1], sizeof(pic[0])), "simple loop %d pixels", trips[i]);
    }
}
static int compared;
static bool sl_draw_all(sl_prog_t *p, const u32 *u, u16 *px);
static u32 tidied;
static bool dump;               /* the programs, for `tgltest shaders` on the device */
/* sl_draw() needs the uniform stream, which sl_qpu() leaves alone. */
static bool sl_draw_all(sl_prog_t *p, const u32 *u, u16 *px) { return sl_draw(p, u, 1.3f, 1, NULL, px, 32, 12, 1); }
static void randoms(int from, int count)
{
    static u16 px[W * H];
    int ran = 0;
    for (int k = from; k < from + count; k++) {
        sl_like_v3d = k % 3;
        seed = (u32)k * 7919 + 1;
        at = 0;
        say("uniform float u;\nfloat g = 1.;\nstruct S { float w; vec2 q; };\nint at(float x) { return int(mod(x * 7., 3.)); }\nfloat half(float x) { return x * .5; }\nvoid bump(inout float x, float y) { if (y > x) { g += .1; return; } x = fract(x + y); }\n"
            "float f(vec2 p) {\nfloat a = p.x, b = p.y, c = sin(iTime * .7) * u; vec3 v = vec3(a, b, a * b); S h = S(b, p); float w[3] = float[](a, .5, b); S l[3]; l[1] = h;\n");
        for (u32 i = 3 + rnd(5); i; i--) act(3, 0);
        say("return a + b * c + v.x - v.y * v.z + g;\n}\nvoid main() { vec2 p = gl_FragCoord.xy / 16. - 1.; float r0 = fract(f(p)), r1 = f(p.yx * .5), r2 = fract(f(p + .1) * 3.); gl_FragColor = vec4(r0, r1, r2, 1.); }\n");
        /* against wild numbers: what is not finite may differ */
        tgl_error_t err;
        sl_prog_t *p = build(text, &err);
        if (!p) { CHECK(strstr(err.msg, "too "), "random %d: %d: %s\n%s", k, err.line, err.msg, text); continue; }
        sl_free(p);
        if (dump) { printf("%s%s", ran++ ? "\n//---\n" : "", text); continue; }
        const tgl_cell_t u = { .f = .7f };
        if (!sl_like_v3d) {                     /* loops written out, and as loops */
            static u16 pic[3][32 * 12];
            const int keep = sl_unroll;
            bool ok = true;
            for (int i = 0; i < 2; i++) {
                sl_unroll = i ? 0 : 1500;
                p = sl_compile(text, strlen(text), &err);
                sl_like_v3d = 3;
                if (!p || !sl_draw_all(p, &u.u, pic[i])) ok = false;
                if (ok && !i && sl_qpu(p, &err)) {      /* and as shader_tidy.c rearranged them */
                    CHECK(sl_draw_all(p, &u.u, pic[2]) && !memcmp(pic[0], pic[2], sizeof(pic[0])), "random %d: rearranged differs\n%s", k, text);
                    tidied += p->nown;
                }
                sl_like_v3d = 0;
                sl_free(p);
            }
            sl_unroll = keep;
            if (ok) { CHECK(!memcmp(pic[0], pic[1], sizeof(pic[0])), "random %d: loops written out differ\n%s", k, text); compared++; }
        }
        char name[32];
        snprintf(name, sizeof(name), "random %d", k);
        both(name, text, &u.u, 1.3f, px, 32, 12, 1);
        ran++;
        if (failures > 5) return;
    }
    if (!dump) printf("  %d random shaders the same on the QPU model and the CPU, %d with loops written out, %u values once a frame\n", ran, compared, tidied);
}

/* All, half and none of the lanes return early. Only the first group
 * may bypass the tail. The other two must still agree lane for lane. */
static void early_return(void)
{
    char src[2048] = "float f(float x){if(x<24.)return 0.;";
    for (int i = 0; i < 56; i++) strcat(src, "x=x*.5+.25;");
    strcat(src, "return x*2.;}void main(){gl_FragColor=vec4(f(gl_FragCoord.x));}");
    tgl_error_t err;
    sl_prog_t *p = build(src, &err);
    CHECK(p, "early return: %s", err.msg);
    if (!p) return;
    u32 u[SL_MAX_INPUTS];
    sl_inputs(p, NULL, 0, 7, NULL, W, H, u);
    u64 steps[3] = {0};
    for (int group = 0; group < 3; group++) {
        static qsim_t q;
        memset(&q, 0, sizeof(q));
        q.code = p->code; q.words = p->words; q.unif = u; q.unif_words = p->inputs;
        for (int l = 0; l < 16; l++) q.vary[0][l] = group * 16 + l + .5f;
        CHECK(!qsim_run(&q, 4000000), "early return: %s", q.err);
        steps[group] = q.instructions;
        CHECK(q.color_mask == 0xffff, "early return: missing lanes");
        for (int l = 0; l < 16; l++)
            CHECK((q.color[l] & 255u) == (group * 16 + l < 24 ? 0u : 255u),
                  "early return: group %d lane %d", group, l);
    }
    CHECK(steps[0] < steps[1] && steps[1] == steps[2], "skip only a fully inactive tail");
    sl_free(p);
}

/* What shader_tidy.c must find. */
static void tidy(void)
{
    /* Model expressions further apart than the parser's reuse window.
     * The intervening sampler overwrites r4. Only extracted bytes survive. */
    sl_ins_t raw[] = {
        { .op=SL_VARY, .d=0 }, { .op=SL_VARY, .d=1, .a=1 },
        { .op=SL_FMUL, .d=2, .a=0, .b=1 },
        { .op=SL_TEX, .d=3, .a=2, .b=1 }, { .op=SL_BYTE, .d=4, .a=3 },
        { .op=SL_TEX, .d=5, .a=2, .b=1, .cc=1 }, { .op=SL_BYTE, .d=6, .a=5 },
        { .op=SL_FMUL, .d=7, .a=0, .b=1 },
        { .op=SL_TEX, .d=8, .a=7, .b=1 }, { .op=SL_BYTE, .d=9, .a=8 },
        { .op=SL_COLOR, .d=-1, .a=4, .b=6, .c=9 },
    };
    for (int variant = 0; variant < 3; variant++) {
        raw[9].cc = variant == 1;
        raw[8].b = variant == 2 ? 0 : 1;
        sl_prog_t prog = { .nv=10, .raw=raw, .nraw=CZ_ARRAY_SIZE(raw) };
        CHECK(sl_tidy(&prog,48,true) && prog.n == (variant ? 10u : 8u) &&
              prog.lookups == (variant ? 3u : 2u) && prog.lookup[0] == 0 && prog.lookup[1] == 1 &&
              prog.ins[prog.n-1].c == (variant ? 9 : 4), "TMU reuse variant %d", variant);
        cz_free(prog.ins);
        cz_free(prog.pre);
    }
    static const struct { const char *src; u32 own, inputs, most; } t[] = {
        /* a circle's place, in a loop: nothing of it is left for a pixel */
        { "void main() { float d = 9.; for (int i = 0; i < 40; i++) d = min(d, length(gl_FragCoord.xy + d - vec2(sin(iTime), cos(iTime)) * 80.)); gl_FragColor = vec4(d); }", 2, 2, 900 },
        { "uniform float a[2]; void main() { gl_FragColor = vec4(a[0] * 2. + a[1] * a[1] + gl_FragCoord.x); }", 1, 1, 20 },
        { "uniform float a; void main() { gl_FragColor = vec4(a + gl_FragCoord.x); }", 0, 1, 20 },
        /* the same in both branches, and in every round */
        { "void main() { float x = gl_FragCoord.x, s = 0.; for (int i = 0; i < 100; i++) { s += sqrt(x) * exp(x * .01) * sin(float(i) + s); if (s > 9.) s = exp(x * .01); } gl_FragColor = vec4(s); }", 0, 0, 3200 },
    };
    /* Moving one subtraction consumes a single-use uniform without
     * adding FIFO traffic. The other operand is also used per pixel. */
    {
        tgl_error_t err;
        sl_prog_t *p = build("uniform vec2 u; void main(){gl_FragColor="
                             "vec4((u.x-u.y)*gl_FragCoord.x+u.y);}", &err);
        CHECK(p && p->nown == 1 && p->inputs == 2 && p->npre == 1,
              "single-use uniform: %s", err.msg);
        if (p && p->inputs == 2 && p->nown == 1 && p->npre == 1) {
            const tgl_cell_t a = {.f = 1.f}, b = {.f = .2f};
            const u32 u[] = {a.u, b.u};
            u32 in[2];
            for (sl_like_v3d = 0; sl_like_v3d <= 1; ++sl_like_v3d) {
                sl_inputs(p, u, 0, 0, NULL, 1, 1, in);
                const tgl_cell_t expected = {.f = sl_like_v3d ?
                    sl_chop((double)a.f - b.f) : a.f - b.f};
                CHECK(in[0] == b.u && in[1] == expected.u, "uniform rounding %d", sl_like_v3d);
            }
            sl_like_v3d = 0;
        }
        sl_free(p);
    }
    for (u32 i = 0; i < CZ_ARRAY_SIZE(t); i++) {
        tgl_error_t err;
        sl_prog_t *p = build(t[i].src, &err);
        CHECK(p, "tidy %u: %s", i, err.msg);
        if (!p) continue;
        const u32 before = sl_cost(p->raw, (i32)p->nraw);
        CHECK(p->nown == t[i].own && p->inputs == t[i].inputs, "tidy %u: %u once a frame, %u inputs", i, p->nown, p->inputs);
        CHECK(p->cost <= t[i].most && p->cost <= before, "tidy %u: %u instructions, %u before", i, p->cost, before);
        sl_free(p);
    }
}

static void damaged(const char *src, int count)
{
    const size_t n = strlen(src);
    char *s = malloc(n + 1);
    tgl_error_t err;
    for (int k = 0; k < count; k++) {
        seed = (u32)k * 31337 + 5;
        memcpy(s, src, n + 1);
        for (u32 i = 1 + rnd(4); i; i--) {
            const size_t q = rnd((u32)n);
            switch (rnd(3)) {
            case 0: s[q] = "(){};,.+-*/=<>&|!?:09azx#\n\\"[rnd(28)]; break;
            case 1: { const size_t r = rnd((u32)n), g = rnd(30), m = CZ_MIN(CZ_MIN(n - q, n - r), g); memmove(s + q, s + r, m); break; }
            default: s[q] = ' ';
            }
        }
        const size_t len = rnd(4) ? n : rnd((u32)n);
        char *exact = malloc(len ? len : 1);
        memcpy(exact, s, len);
        sl_prog_t *p = sl_compile(exact, len, &err);
        if (p) { if (sl_qpu(p, &err)) CHECK(!v3d_user_check(p->code, p->words, p->inputs, p->lookups), "a damaged shader the driver refuses"); }
        sl_free(p);
        free(exact);
    }
    free(s);
}

#define X(body, e, tol) { body, ({ float fn(float x, float y) { (void)x; (void)y; return e; } fn; }), tol },

extern long shim_blocks, shim_fail;
static void ppm(const char *file, const u16 *px, int w, int h)
{
    FILE *f = fopen(file, "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", w, h);
    for (int i = 0; i < w * h; i++) { const u8 c[3] = { (u8)((px[i] >> 11) * 255 / 31), (u8)((px[i] >> 5 & 63) * 255 / 63), (u8)((px[i] & 31) * 255 / 31) }; fwrite(c, 1, 3, f); }
    fclose(f);
}

int main(int argc, char **argv)
{
    const case_t cases[] = { CASES(X) };
    dump = argc > 3 && !strcmp(argv[1], "--dump");
    if (dump) { randoms(atoi(argv[2]) * 1000000, atoi(argv[3])); return 0; }
    if (argc == 2 && !strcmp(argv[1], "--landscape")) {
        /* Large enough to exercise register-bank balancing near 16 KiB.
         * Vary cue.x so that several paths feed the same colour output. */
        static char src[65536];
        static u16 pixels[96 * 64];
        src[fread(src, 1, sizeof(src) - 1, stdin)] = 0;
        if (!feof(stdin) || ferror(stdin)) return 1;
        u32 uniforms[SL_MAX_UNIFORMS];
        for (int j = 0; j < SL_MAX_UNIFORMS; j++)
            uniforms[j] = (tgl_cell_t){.f = .25f + .125f * (j % 7)}.u;
        for (int scene = 0; scene <= 6; scene += 3) {
            uniforms[0] = (tgl_cell_t){.f = (float)scene}.u;
            both("landscape", src, uniforms, 2, pixels, 96, 64, 4);
        }
        printf("  landscape: %u words, %u max steps\n", most_words, most_steps);
    } else if (argc > 2 && !strcmp(argv[1], "--random")) randoms(atoi(argv[2]) * 1000000, argc > 3 ? atoi(argv[3]) : 300);
    else if (argc == 1) {
        for (u32 i = 0; i < CZ_ARRAY_SIZE(cases); i++) for (sl_like_v3d = 0; sl_like_v3d < 3; sl_like_v3d++) value(cases[i].body, cases[i].f, cases[i].tol);
        sl_like_v3d = 0;
        errors();
        early_return();
        tidy();
        wholes();
        test_small_unroll();
        refuse();
        textures();
    } else for (int i = 1; i < argc; i++) {         /* files: .glsl, whole pictures */
        FILE *f = fopen(argv[i], "rb");
        if (!f) continue;
        static char src[65536];
        src[fread(src, 1, sizeof(src) - 1, f)] = 0;
        fclose(f);
        static u16 px[320 * 170];
        const u32 before = most_steps;
        most_steps = most_words = 0;
        both(argv[i], src, NULL, 2, px, 320, 170, 10);
        tgl_error_t err;
        sl_prog_t *p = build(src, &err);
        if (p) printf("  %s: %u words, up to %u instructions for 16 pixels (limit counts %u)\n", argv[i], p->words, most_steps, p->cost);
        sl_free(p);
        most_steps = CZ_MAX(most_steps, before);
        char out[512];
        snprintf(out, sizeof(out), "build/tgl-host/%s.ppm", strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i]);
        ppm(out, px, 320, 170);
        damaged(src, 1500);
        for (long k = 0; k < 16; k++) { shim_fail = k; p = build(src, &err); shim_fail = -1; sl_free(p); }
    }
    CHECK(!shim_blocks, "%ld blocks leaked", shim_blocks);
    printf("tgl shaders: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
