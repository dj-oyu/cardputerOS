/* A sketch on the path of the real device: lib/tgl, the TinyGL front end and
 * drivers/vc/v3d.c as they are in the kernel.  Only the registers are mocked
 * (tests/host/v3d/mock_regs.c), so no pixel is painted; the vertex shaders
 * the driver would start run on tests/host/v3d/qpu_sim.h, and each vertex must
 * land where the wireframe of the emulator draws it, in the same colour. */
#include "../../../lib/tgl/wire.c"
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/ui.h>
#include <stdio.h>
#include <stdlib.h>
#include "../v3d/qpu_sim.h"
#include "v3d_vs_shader.h"
#include <cz/v3d_chain.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

void cz_v3d_mock_reset(int wedged, int no_block);
bool cz_should_yield(void) { return false; }
int cz_cpu_load(void) { return 120; }
int cz_mbox_get_clock_rate(u32 clk, u32 *hz) { *hz = clk == CZ_CLK_V3D ? 300000000u : 0; return 0; }
int cz_mbox_get_temperature(u32 *t) { *t = 51500; return 0; }
#ifndef __APPLE__
size_t shim_strlcpy(char *d, const char *s, size_t n)
{
    const size_t l = strlen(s);
    if (n) { const size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; }
    return l;
}
#endif
static void quiet(void *u, const char *s, size_t n) { }
static const tgl_host_t host = { .print = quiet, .frame_limit_ms = 60000 };

static float clamp01(float v) { return v > 0 ? v < 1 ? v : 1 : 0; }
static float real(u32 u) { float f; memcpy(&f, &u, 4); return f; }

/* The driver's shader `which` on up to 16 vertices of a draw. */
static int shade(u32 which, u32 draw, const cz_v3d_gl_vertex_t *v, u32 n, qsim_t *s)
{
    u32 words = 0, nu = 0;
    memset(s, 0, sizeof(*s));
    s->code = cz_v3d_gl_code(which, &words);
    s->words = words;
    s->unif = cz_v3d_gl_draw_uniforms(draw, &nu);
    s->unif_words = which ? nu : V3D_GLU_POS_WORDS;
    for (u32 l = 0; l < 16; l++) {
        const cz_v3d_gl_vertex_t *p = &v[l < n ? l : 0];
        const float a[9] = { p->x, p->y, p->z, p->nx, p->ny, p->nz, p->r, p->g, p->b };
        for (u32 k = 0; k < 9; k++) memcpy(&s->vpm[k][l], &a[k], 4);
    }
    return qsim_run(s, 10000);
}

static void frame(const char *name, tgl_run_t *r)
{
    cz_gl_frame_info_t f;
    cz_gl_frame_info(r->gl, &f);
    static qsim_t vs, cs;
    u32 compared = 0, wrong = 0, fx = 0;
    float worst = 0;
    CHECK(f.verts == cz_v3d_gl_vertex_buffer(NULL), "%s: the sketch writes the GPU's vertex buffer", name);
    for (u32 i = 0; i < f.num_draws; i++) {
        const cz_v3d_gl_draw_t *d = &f.draws[i];
        CHECK(cz_v3d_gl_record(i, NULL), "%s: shader record %u", name, i);
        if (d->how & CZ_V3D_HOW_FX) { fx += d->count; continue; }       /* tests/host/v3d has these shaders */
        for (u32 at = 0; at < d->count; at += 16) {
            const u32 n = CZ_MIN(d->count - at, 16u);
            const cz_v3d_gl_vertex_t *v = &f.verts[d->first + at];
            const bool ok = !shade(d->lit ? 1 : 2, i, v, n, &vs) && !shade(0, i, v, n, &cs);
            CHECK(ok, "%s: shaders: %s %s", name, vs.err, cs.err);
            if (!ok) return;
            for (u32 l = 0; l < n; l++) {
                const v4_t p = project(d->mvp, &v[l]);
                if (!in_front(p)) continue;             /* the binner clips it */
                const pt_t s = screen(d, p);
                if (fabsf(s.x) > 1500 || fabsf(s.y) > 1500) continue;
                const u32 xy = vs.vpm[0][l];
                const float x = (float)(i16)xy / 16 + d->vp[0] + d->vp[2] / 2, y = (float)(i16)(xy >> 16) / 16 + d->vp[1] + d->vp[3] / 2;
                const float off = fmaxf(fabsf(x - s.x), fabsf(y - s.y));
                worst = fmaxf(worst, off);
                const u16 c = colour(d, &v[l]);
                const float rgb[3] = { (float)(c >> 11) / 31, (float)(c >> 5 & 63) / 63, (float)(c & 31) / 31 };
                bool same = off < .13f && cs.vpm[4][l] == xy && fabsf(real(vs.vpm[2][l]) * p.w - 1) < 1e-3f;
                for (int k = 0; k < 3; k++) same &= fabsf(clamp01(real(vs.vpm[3 + k][l])) - rgb[k]) < .04f;
                wrong += !same;
                compared++;
            }
        }
    }
    CHECK(compared >= (f.num_verts - fx) / 3 && !wrong, "%s: %u of %u vertices differ (up to %.3f px)", name, wrong, compared, worst);
    u32 bcl = 0, rcl = 0;
    cz_v3d_bcl_bytes(&bcl);
    cz_v3d_rcl_bytes(&rcl);
    CHECK(bcl > 0 && rcl > 0, "%s: control lists", name);
    if (r->m.frames == 1)
        printf("  %-10s %4u triangles, %4u vertices, %2u draws: bin list %u bytes, render list %u; QPU vertices within %.3f px\n",
               name, r->m.triangles, f.num_verts, f.num_draws, bcl, rcl, worst);
}

int bench_app_frame(int scene, int n, float angle, cz_gl_ctx_t **out);
#define BENCH_H CZ_UI_APP_H

/* examples/tinygl/v3dbench.c in the VM against the app compiled to native code:
 * the same vertices, matrices, lights and shader inputs reach the driver. */
static void bench(const char *src, size_t len)
{
    static cz_v3d_gl_vertex_t verts[16384];
    static cz_v3d_gl_draw_t draws[CZ_V3D_GL_MAX_DRAWS];
    static u32 unif[CZ_V3D_MAX_UNIFORMS];
    char *text = malloc(len + 1);
    tgl_error_t err;
    memcpy(text, src, len);
    text[len] = 0;
    char *first = strstr(text, "#define SCENE 1");
    CHECK(first, "the sketch has a first scene");
    for (int scene = 0; first && scene < 7; scene++) {
        u32 words = 0, off = 0;
        float angle = 25.0f;
        first[14] = (char)('1' + scene);
        for (int k = 0; k < 4; k++, angle += 2.8f) {
            cz_v3d_mock_reset(0, 0);
            cz_gl_ctx_t *ctx;
            const int want = bench_app_frame(scene, 3000, angle, &ctx);
            cz_gl_frame_info_t a, b;
            cz_gl_frame_info(ctx, &a);
            CHECK(want >= 0, "scene %d: the app: %d", scene + 1, want);
            const bool rt = scene == 4 || scene == 5;
            if (rt) {
                const u32 *u = cz_v3d_uniforms_ptr(&words);
                memcpy(unif, u, words * 4);
                memcpy(verts, cz_v3d_vertex_buffer(NULL), 6 * sizeof(cz_v3d_nv_vertex_t));
            } else {
                memcpy(verts, a.verts, a.num_verts * sizeof(*verts));
                memcpy(draws, a.draws, a.num_draws * sizeof(*draws));
            }
            const u32 nv = a.num_verts, nd = a.num_draws;
            cz_gl_destroy(ctx);

            tgl_run_t *r = tgl_run_open(text, len, 320, BENCH_H, &host, &err);
            CHECK(r, "scene %d: %d:%d %s", scene + 1, err.line, err.col, err.msg);
            if (!r) break;
            for (int i = 0; i <= k; i++) CHECK(!tgl_run_frame(r, (float)i / 60, 0, &err), "scene %d: %d %s", scene + 1, err.line, err.msg);
            if (rt) {
                u32 n = 0;
                const u32 *u = cz_v3d_uniforms_ptr(&n);
                CHECK(n == words && !memcmp(u, unif, n * 4), "scene %d: shader inputs", scene + 1);
                CHECK(!memcmp(verts, cz_v3d_vertex_buffer(NULL), 6 * sizeof(cz_v3d_nv_vertex_t)), "scene %d: quad", scene + 1);
                CHECK(r->m.triangles == 2 && tgl_run_pixels(r) == cz_gl_output(r->gl), "scene %d: picture", scene + 1);
            } else {
                cz_gl_frame_info(r->gl, &b);
                CHECK(nv && b.num_verts == nv && b.num_draws == nd, "scene %d: %u/%u vertices, %u/%u draws", scene + 1, b.num_verts, nv, b.num_draws, nd);
                CHECK((int)r->m.triangles == want, "scene %d: triangles", scene + 1);
                if (b.num_verts == nv && b.num_draws == nd) {
                    CHECK(!memcmp(b.verts, verts, nv * sizeof(*verts)), "scene %d: vertices", scene + 1);
                    for (u32 i = 0; i < nd; i++) {
                        const cz_v3d_gl_draw_t *x = &b.draws[i], *y = &draws[i];
                        CHECK(x->first == y->first && x->count == y->count && x->mode == y->mode && x->lit == y->lit &&
                              x->depth_test == y->depth_test && x->cull_back == y->cull_back, "scene %d: draw %u", scene + 1, i);
                        /* the app's light direction is 1.005 long, sketches get unit length */
                        const float *q = draws[i].light, len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
                        for (int j = 0; j < 3; j++) {
                            CHECK(fabsf(x->light[j] - q[j] / len) < 1e-6f, "scene %d: light", scene + 1);
                            draws[i].light[j] = x->light[j];
                        }
                        const float *m = x->mvp, *n = y->mvp;       /* mvp .. vp: floats only */
                        for (u32 j = 0; j < (sizeof(*x) - offsetof(cz_v3d_gl_draw_t, mvp)) / 4; j++)
                            if (m[j] != n[j]) { off++; if (off < 4) printf("  scene %d field %u: %.9g %.9g\n", scene + 1, j, m[j], n[j]); }
                    }
                }
            }
            tgl_run_close(r);
        }
        CHECK(!off, "scene %d: matrices or lights differ: %u values", scene + 1, off);
    }
    free(text);
}

/* ---- the DMA chain, played: the real one is tested in tests/host/v3d/test_chain.c ---- */
static struct { bool open, run; int open_rc, push_rc; u32 opens, pushes, ndraws; u16 clear; cz_v3d_gl_draw_t draws[CZ_V3D_GL_MAX_DRAWS]; u16 out[320 * 170]; } C;
u32 cz_v3d_chain_max_rows(u32 n) { return n && n < 200 ? 2 : 0; }
int cz_v3d_chain_open(const cz_v3d_chain_cfg_t *cfg, cz_v3d_chain_t **out)
{
    *out = NULL;
    if (C.open_rc) return C.open_rc;
    CHECK(!C.open && cfg->stream && cfg->rows == 2, "chain: open");
    C.open = true;
    C.opens++;
    C.ndraws = cfg->num_draws;
    C.clear = cfg->clear_rgb565;
    cz_v3d_lend(true);
    *out = (cz_v3d_chain_t *)&C;
    return 0;
}
int cz_v3d_chain_start(cz_v3d_chain_t *c) { C.run = true; return 0; }
int cz_v3d_chain_push(cz_v3d_chain_t *c, const cz_v3d_gl_draw_t *d, int ms)
{
    CHECK(C.open && C.run && ms > 0, "chain: push");
    if (C.push_rc) return C.push_rc;
    memcpy(C.draws, d, C.ndraws * sizeof(*d));
    C.pushes++;
    return 0;
}
int cz_v3d_chain_stop(cz_v3d_chain_t *c) { C.run = false; return 0; }
void cz_v3d_chain_close(cz_v3d_chain_t *c) { if (!c) return; CHECK(C.open, "chain: close"); C.open = C.run = false; cz_v3d_lend(false); }
const u16 *cz_v3d_chain_output(cz_v3d_chain_t *c) { return C.out; }

/* The same sketch the ordinary way and with the chain allowed. */
static void direct(const char *name, const char *src, size_t len, bool want)
{
    enum { N = 40 };
    static cz_v3d_gl_draw_t draws[N][32];
    static cz_v3d_gl_vertex_t verts[N][2100];
    static u32 nd[N], nv[N];
    tgl_error_t err;
    memset(&C, 0, sizeof(C));
    cz_v3d_mock_reset(0, 0);
    for (int pass = 0; pass < 2; pass++) {
        tgl_run_t *r = tgl_run_open(src, len, 320, 170, &host, &err);
        CHECK(r, "%s: %s", name, err.msg);
        if (!r) return;
        u32 through = 0;
        for (int i = 0; i < N; i++) {
            const u32 pushes = C.pushes;
            if (pass) tgl_run_direct(r, true);
            CHECK(!tgl_run_frame(r, (float)i / 30, 0, &err), "%s: %s", name, err.msg);
            cz_gl_frame_info_t f;
            cz_gl_frame_info(r->gl, &f);
            CHECK(f.num_draws <= 32 && f.num_verts <= 2100, "%s: size", name);
            if (f.num_draws > 32 || f.num_verts > 2100) break;
            if (!pass) {
                nd[i] = f.num_draws; nv[i] = f.num_verts;
                memcpy(draws[i], f.draws, nd[i] * sizeof(draws[0][0]));
                memcpy(verts[i], f.verts, nv[i] * sizeof(verts[0][0]));
                continue;
            }
            CHECK(f.num_draws == nd[i] && f.num_verts == nv[i] && !memcmp(draws[i], f.draws, nd[i] * sizeof(draws[0][0])), "%s: frame %d: draws", name, i);
            CHECK(!memcmp(verts[i], cz_v3d_gl_vertex_buffer(NULL), nv[i] * sizeof(verts[0][0])), "%s: frame %d: the V3D's vertices", name, i);
            if (tgl_run_direct_active(r)) {
                CHECK(C.pushes == pushes + 1 && !memcmp(C.draws, draws[i], nd[i] * sizeof(draws[0][0])), "%s: frame %d: pushed", name, i);
                through++;
            } else CHECK(tgl_run_pixels(r) == cz_gl_output(r->gl), "%s: frame %d: ordinary", name, i);
        }
        if (pass) {
            CHECK(want ? through == N - 4 && C.opens == 1 : !through, "%s: %u frames through the chain, %u opened", name, through, C.opens);
            for (int i = 0; i < 320 * 170; i++) C.out[i] = (u16)(i * 7);
            const bool was = tgl_run_direct_active(r);
            tgl_run_direct(r, false);
            const u16 *px = tgl_run_pixels(r);
            CHECK(!C.open && (!was || px[0x123] == (u16)((0x123 * 7) << 8 | (0x123 * 7) >> 8)), "%s: the last picture", name);
            CHECK(!tgl_run_frame(r, 9, 0, &err) && tgl_run_pixels(r) == cz_gl_output(r->gl), "%s: ordinary again", name);
            tgl_run_direct(r, true);
        }
        tgl_run_close(r);
    }
    CHECK(!C.open, "%s: closed", name);
}

/* a thread runs at once, on the caller's stack */
__attribute__((weak)) cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio) { fn(arg); return (cz_thread_t *)arg; }
__attribute__((weak)) void cz_thread_join(cz_thread_t *t) { }
__attribute__((weak)) cz_thread_t *cz_thread_self(void) { return NULL; }
__attribute__((weak)) int cz_thread_get_prio(cz_thread_t *t) { return CZ_PRIO_NORMAL; }

/* A sketch's own shader: the program, its inputs and the pixels' places reach the driver. */
static void own_shader(void)
{
    static const char src[] =
        "int a, b; void setup(void) { a = tglFragmentShader(R\"(uniform vec2 k; void main() { gl_FragColor = vec4(k.y, iTime, gl_FragCoord.x / iResolution.x, 1.); })\");"
        "b = tglFragmentShader(\"void main() {\\n gl_FragColor = vec4(.5); }\"); if (a != 4 || b != 5) exit(1); }"
        "void draw(float t) { float k[2]; k[0] = 1; k[1] = 0.25f; if (tglFrame() == 1) tglShader(b, 0, 0); else tglShader(a, k, 2); }";
    tgl_error_t err;
    cz_v3d_mock_reset(0, 0);
    tgl_run_t *r = tgl_run_open(src, sizeof(src) - 1, 320, 170, &host, &err);
    CHECK(r, "own shader: %s", err.msg);
    if (!r) return;
    u32 words[3], n;
    for (int i = 0; i < 3; i++) {
        CHECK(!tgl_run_frame(r, 1.5f, 0, &err), "own shader: %s", err.msg);
        const u64 *code = cz_v3d_fs_code_for(CZ_V3D_FS_USER, &words[i]);
        CHECK(code && words[i] == r->shaders[i == 1]->words && !memcmp(code, r->shaders[i == 1]->code, words[i] * 8), "own shader: the program of frame %d", i);
        const u32 *u = cz_v3d_uniforms_ptr(&n);
        if (i == 1) continue;
        const sl_prog_t *p = r->shaders[0];
        CHECK(n == p->inputs && n == 3, "own shader: %u inputs", n);
        for (u32 k = 0; k < n; k++) {
            const tgl_cell_t v = { .u = u[k] };
            CHECK(v.f == (p->input[k] == 1 ? .25f : p->input[k] == SL_U_TIME ? 1.5f : 320.f), "own shader: input %u is %g", k, v.f);
        }
        const cz_v3d_nv_vertex_t *q = cz_v3d_vertex_buffer(NULL);
        for (int k = 0; k < 6; k++) CHECK(q[k].r == (float)q[k].xs / 16 && q[k].g == 170 - (float)q[k].ys / 16, "own shader: gl_FragCoord in corner %d", k);
        CHECK(tgl_run_pixels(r) == cz_gl_output(r->gl), "own shader: the picture");
    }
    tgl_run_close(r);
}

static const char spin[] =
    "void draw(float t) { int f = tglFrame(); %s"
    "glLoadIdentity(); glRotatef(t * 90, 0, 0, 1); glBegin(GL_TRIANGLES);"
    "glVertex3f(0, 0, 0); glVertex3f(1, 0, 0); glVertex3f(0, 1, f >= 20 ? %s : 0); glEnd(); }";
static tgl_run_t *spinning(const char *extra, const char *z)
{
    char src[600];
    tgl_error_t err;
    memset(&C, 0, sizeof(C));
    snprintf(src, sizeof(src), spin, extra, z);
    tgl_run_t *r = tgl_run_open(src, strlen(src), 320, 170, &host, &err);
    CHECK(r, "%s", err.msg);
    if (r) tgl_run_direct(r, true);
    return r;
}
static u32 active(tgl_run_t *r, int from, int to)
{
    u32 n = 0;
    tgl_error_t err;
    for (int i = from; i < to; i++) { CHECK(!tgl_run_frame(r, (float)i / 30, 0, &err), "frame %d: %s", i, err.msg); n += tgl_run_direct_active(r); }
    return n;
}
static void direct_changes(void)
{
    tgl_run_t *r = spinning("", "0.5");                     /* one other vertex, once */
    CHECK(active(r, 0, 4) == 0 && active(r, 4, 20) == 16, "it starts after 4 equal frames");
    CHECK(active(r, 20, 36) == 0 && active(r, 36, 60) == 24 && C.opens == 2, "it comes back later, %u opened", C.opens);
    tgl_run_close(r);
    CHECK(!C.open, "close ends the chain");
    r = spinning("", "f * 0.01");                           /* vertices that move */
    CHECK(active(r, 0, 20) == 16 && active(r, 20, 60) == 0, "moving vertices");
    tgl_run_close(r);
    r = spinning("glClearColor(f >= 20 ? 1 : 0, 0, 0, 1);", "0");
    CHECK(active(r, 0, 20) == 16 && active(r, 20, 22) == 0, "another clear colour");
    CHECK(active(r, 22, 60) && C.clear == 0xf800, "the new colour: %04x", C.clear);
    tgl_run_close(r);
    r = spinning("if (f >= 20) return;", "0");              /* an empty picture */
    CHECK(active(r, 0, 20) == 16 && active(r, 20, 30) == 0 && tgl_run_pixels(r)[0] == 0, "nothing drawn");
    tgl_run_close(r);
    r = spinning("", "0");                                  /* a chain that hangs */
    CHECK(active(r, 0, 10) == 6, "running");
    C.push_rc = -CZ_ETIMEDOUT;
    CHECK(active(r, 10, 40) == 0 && C.opens == 1 && tgl_run_pixels(r) == cz_gl_output(r->gl), "it goes on without the chain");
    tgl_run_close(r);
    for (int again = 0; again < 2; again++) {               /* a refusal: for good, or the panel was off */
        r = spinning("", "0");
        C.open_rc = again ? -CZ_EAGAIN : -CZ_EBUSY;
        CHECK(active(r, 0, 10) == 0, "refused");
        C.open_rc = 0;
        CHECK(!!active(r, 10, 40) == again, "refusal %d", again);
        tgl_run_close(r);
    }
    CHECK(!C.open, "closed");
}

int main(int argc, char **argv)
{
    own_shader();
    tgl_error_t err;
    for (int i = 1; i < argc; i++) {
        FILE *in = fopen(argv[i], "rb");
        static char src[65536];
        const size_t n = in ? fread(src, 1, sizeof(src), in) : 0;
        if (in) fclose(in);
        const char *name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
        const bool gl = strstr(argv[i], "/gl/");            /* as people write them */
        if (!strcmp(name, "v3dbench.c")) bench(src, n);
        cz_v3d_mock_reset(0, 0);
        tgl_run_t *r = tgl_run_open(src, n, 320, 170, &host, &err);
        CHECK(r && r->gpu, "%s: %s", name, err.msg);
        if (!r) continue;
        for (int k = 0; k < 6; k++) {
            CHECK(!tgl_run_frame(r, (float)k * .31f, 0, &err), "%s: %s", name, err.msg);
            frame(name, r);
        }
        tgl_metrics_t m;
        tgl_run_metrics(r, &m);
        CHECK(m.gpu && m.frames == 6 && m.triangles && !m.dropped && m.temp_mc == 51500, "%s: metrics", name);
        CHECK(m.v3d_permille <= 1000 && m.qpu_permille >= -1 && m.qpu_permille <= 1000, "%s: %u %d", name, m.v3d_permille, m.qpu_permille);
        CHECK(tgl_run_pixels(r) == cz_gl_output(r->gl), "%s: the picture is the GPU's buffer", name);
        tgl_run_close(r);
        if (!gl) direct(name, src, n, !strcmp(name, "cube.c") || !strcmp(name, "torus.c") || !strcmp(name, "v3dbench.c"));
    }
    direct_changes();
    /* a GPU that hangs: an error, not a frozen editor; the next run is fine */
    static const char tri[] = "void draw(float t) { glBegin(GL_TRIANGLES); glVertex3f(0,0,0); glVertex3f(1,0,0); glVertex3f(0,1,0); glEnd(); }";
    for (int hang = 1; hang >= 0; hang--) {
        cz_v3d_mock_reset(hang, 0);
        tgl_run_t *r = tgl_run_open(tri, sizeof(tri) - 1, 320, 170, &host, &err);
        CHECK(r, "%s", err.msg);
        const int rc = r ? tgl_run_frame(r, 0, 0, &err) : -1;
        CHECK(hang ? rc && strstr(err.msg, "V3D did not finish") : !rc, "hang %d: %d %s", hang, rc, err.msg);
        tgl_run_close(r);
    }
    /* nothing to draw: the clear colour comes from the CPU */
    static const char empty[] = "void draw(float t) { glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }";
    tgl_run_t *r = tgl_run_open(empty, sizeof(empty) - 1, 320, 170, &host, &err);
    CHECK(r && !tgl_run_frame(r, 0, 0, &err) && tgl_run_pixels(r)[0] == 0xf800, "clear only");
    tgl_run_close(r);
    printf("tgl on v3d.c: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
