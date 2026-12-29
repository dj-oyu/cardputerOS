/* A sketch on the path of the real device: lib/tgl, the TinyGL front end and
 * drivers/vc/v3d.c as they are in the kernel.  Only the registers are mocked
 * (tests/host/v3d/mock_regs.c), so no pixel is painted; the vertex shaders
 * the driver would start run on tests/host/v3d/qpu_sim.h, and each vertex must
 * land where the wireframe of the emulator draws it, in the same colour. */
#include "../../../lib/tgl/wire.c"
#include <cz/kernel.h>
#include <cz/mem.h>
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
/* the panel, for tgl_run_show() */
static struct { const u16 *px; int sent, waits, rc; } G;
int cz_gfx_direct(const u16 *px) { if (G.rc) return G.rc; G.px = px; G.sent++; return 0; }
void cz_gfx_direct_end(void) { G.px = NULL; }
bool cz_gfx_direct_active(void) { return G.px != NULL; }
void cz_display_wait_idle(void) { G.waits++; }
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
__attribute__((weak)) cz_thread_t *cz_proc_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio) { fn(arg); return (cz_thread_t *)arg; }
__attribute__((weak)) void cz_thread_join(cz_thread_t *t) { }
__attribute__((weak)) cz_thread_t *cz_thread_self(void) { return NULL; }
__attribute__((weak)) int cz_thread_get_prio(cz_thread_t *t) { return CZ_PRIO_NORMAL; }

/* The mock has no rasterizer. Verify that the NV pass clips a single
 * draw to the original target even for an oversized triangle. */
static bool target_draw(u32 vertices)
{
    u32 len;
    const u8 *b = cz_v3d_bcl_bytes(&len);
    bool drawn = false;
    u16 clip[4] = {0};
    for (u32 i = 0; i < len;) {
        switch (b[i++]) {
        case 112: i += 15; break;                    /* binning config */
        case 6: break;                               /* start binning */
        case 103: case 64: case 65: i += 4; break;  /* viewport, shader */
        case 96: i += 3; break;                      /* config bits */
        case 102:
            if (len - i < sizeof(clip)) return false;
            memcpy(clip, b + i, sizeof(clip));
            i += sizeof(clip);
            break;
        case 33: {
            u32 count, first;
            if (drawn || len - i < 9 || b[i] != CZ_V3D_PRIM_TRIANGLES) return false;
            memcpy(&count, b + i + 1, 4);
            memcpy(&first, b + i + 5, 4);
            i += 9;
            if (count != vertices || first || clip[0] || clip[1] ||
                clip[2] != 320 || clip[3] != 128) return false;
            drawn = true;
            break;
        }
        case 5: return drawn;                        /* flush all */
        default: return false;
        }
    }
    return false;
}

static void target_geometry(const sl_prog_t *p)
{
    /* Pad a real texture-free shader to either side of the threshold. */
    u64 code[1024];
    CHECK(p && !p->lookups && p->words < 1024, "short fullscreen shader");
    if (!p || p->lookups || p->words >= 1024) return;
    const u32 inputs[CZ_V3D_MAX_UNIFORMS] = {0};
    cz_v3d_pass_t pass = { .target = cz_v3d_target_create(320, 128),
                           .uniforms = inputs, .num_uniforms = p->inputs };
    CHECK(pass.target > 0, "fullscreen geometry target");
    if (pass.target <= 0) return;
    for (u32 i = 0; i < 1024 - p->words; i++) code[i] = v3d_qpu_nop(QPU_SIG_NONE);
    memcpy(code + 1024 - p->words, p->code, p->words * sizeof(*code));
    for (u32 skip = 0; skip < 2; skip++)
        CHECK(!cz_v3d_user_shader(code + skip, 1024 - skip, p->inputs) &&
              !cz_v3d_user_pass(&pass, NULL) && target_draw(skip ? 6 : 3),
              "fullscreen geometry and clip coverage at %u words", 1024 - skip);
    cz_v3d_tex_free(pass.target);
}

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
    target_geometry(r->shaders[1]);
    tgl_run_close(r);
}

/* A pass into a target: its tiles, its textures, its corners; the GL frame
 * around it is not disturbed. */
static void passes(void)
{
    static const char src[] =
        "int s, a[2]; void setup(void) { s = tglFragmentShader(\"uniform float k; uniform sampler2D p; void main() { gl_FragColor = texture(p, gl_FragCoord.xy / iResolution.xy) * k; }\");"
        "a[0] = tglTarget(96, 64); a[1] = tglTarget(96, 64); }"
        "void draw(float t) { float k = .5; glBegin(GL_TRIANGLES); glVertex3f(0, 0, 0); glVertex3f(1, 0, 0); glVertex3f(0, 1, 0); glEnd();"
        "tglTexture(0, a[0], GL_LINEAR); tglPass(a[1], s, &k, 1); if (tglFrame() == 1) tglShader(s, &k, 1); }";
    tgl_error_t err;
    cz_v3d_mock_reset(0, 0);
    tgl_run_t *r = tgl_run_open(src, sizeof(src) - 1, 320, 170, &host, &err);
    CHECK(r, "passes: %s", err.msg);
    if (!r) return;
    const sl_prog_t *p = r->shaders[0];
    CHECK(p->lookups == 1 && p->inputs == 3, "passes: %u inputs", p->inputs);
    u32 len, n, w, h;
    CHECK(!tgl_run_frame(r, 0, 0, &err) && r->m.triangles == 1 && r->m.vertices == 3, "passes: the GL frame, %s", err.msg);
    CHECK(!tgl_run_frame(r, 0, 0, &err), "passes: %s", err.msg);     /* the last pass is the picture's */
    const u8 *rcl = cz_v3d_rcl_bytes(&len);
    CHECK(rcl[14] == 113 && (rcl[23] & 0xcf) == (2 << 2) && rcl[19] == (320 & 255) && rcl[20] == 320 >> 8, "passes: the picture is RGB565 in rows: %02x", rcl[23]);
    /* now the driver by itself */
    const float in[3] = { .5f, 96, 64 };
    cz_v3d_pass_t q = { .target = r->target[1], .uniforms = (const u32 *)(const void *)in, .num_uniforms = 3, .tex = { r->target[0] }, .linear = { true } };
    cz_v3d_stats_t st;
    CHECK(!cz_v3d_user_pass(&q, &st) && st.tile_count == 2, "a pass of %u tiles", st.tile_count);
    rcl = cz_v3d_rcl_bytes(&len);
    const u8 *mem = cz_v3d_target_memory(r->target[1], &w, &h);
    u32 bus;
    memcpy(&bus, rcl + 15, 4);
    CHECK(rcl[14] == 113 && bus == CZ_DMA_BUS(mem) && !(bus & 4095) && rcl[19] == 96 && rcl[21] == 64 && (rcl[23] & 0xcf) == (1 << 2 | 1 << 6), "a target is RGBA8888 in tiles: %02x", rcl[23]);
    CHECK(rcl[len - 3] == 25 && rcl[len - 2] == 1 && rcl[len - 1] == 0, "the last store ends the frame");
    const u32 *u = cz_v3d_uniforms_ptr(&n);
    u32 want[2];
    cz_v3d_tex_config(r->target[0], CZ_V3D_TEX_MODE(CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_LINEAR, false), want);
    CHECK(n == 5 && !memcmp(u, in, 12) && !memcmp(u + 3, want, 8), "the driver adds where the texture is: %u words", n);
    /* what it refuses; nothing is started */
    q.tex[0] = q.target; CHECK(cz_v3d_user_pass(&q, NULL) == -CZ_EINVAL, "reading the target it draws into");
    q.tex[0] = 0; CHECK(cz_v3d_user_pass(&q, NULL) == -CZ_EINVAL, "no texture");
    q.tex[0] = 99; CHECK(cz_v3d_user_pass(&q, NULL) == -CZ_EINVAL, "a texture that is not there");
    q.tex[0] = r->target[0]; q.num_uniforms = 2; CHECK(cz_v3d_user_pass(&q, NULL) == -CZ_EINVAL, "too few uniforms");
    q.num_uniforms = 3; q.target = 99; CHECK(cz_v3d_user_pass(&q, NULL) == -CZ_EINVAL, "a target that is not there");
    const int tex = cz_v3d_tex_create(64, 64);
    q.target = tex; CHECK(cz_v3d_user_pass(&q, NULL) == -CZ_EINVAL, "a texture is not a target");
    cz_v3d_tex_free(tex);
    q.target = 0; CHECK(cz_v3d_user_pass(&q, NULL) == -CZ_EINVAL, "nowhere to draw");
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(NULL);
    cz_v3d_frame_t f = { .verts = vb, .count = 6, .mode = CZ_V3D_PRIM_TRIANGLES, .w = 320, .h = 170, .out_rgb565 = (u16 *)(uintptr_t)cz_gl_output(r->gl),
                         .store_ms = true, .fs_id = CZ_V3D_FS_USER, .uniforms = q.uniforms, .num_uniforms = 3 };
    CHECK(cz_v3d_submit_frame(&f, NULL) == -CZ_EINVAL, "a program with lookups the old way");
    static const u8 unit = 4;
    CHECK(cz_v3d_user_shader_tex(p->code, p->words, 3, &unit, 1) == -CZ_EINVAL, "a unit that is not there");
    CHECK(cz_v3d_user_shader(p->code, p->words, 3) == -CZ_EINVAL, "lookups that are not declared");
    q.target = r->target[1];
    cz_v3d_lend(true);
    CHECK(cz_v3d_user_pass(&q, NULL) == -CZ_EBUSY, "the V3D is lent");
    cz_v3d_lend(false);
    /* a hang: an error, and everything can be freed and used again */
    cz_v3d_mock_reset(1, 0);
    CHECK(tgl_run_frame(r, 0, 0, &err) && strstr(err.msg, "tglPass: the V3D did not finish"), "a hang: %s", err.msg);
    cz_v3d_mock_reset(0, 0);
    tgl_run_close(r);
    CHECK(!cz_v3d_target_memory(1, &w, &h) && !cz_v3d_target_memory(2, &w, &h), "closing after a hang frees the targets");
    r = tgl_run_open(src, sizeof(src) - 1, 320, 170, &host, &err);
    CHECK(r && !tgl_run_frame(r, 0, 0, &err), "after a hang: %s", err.msg);
    if (!r) return;
    /* with the DMA chain on: passes take the V3D back */
    memset(&C, 0, sizeof(C));
    tgl_run_direct(r, true);
    for (int i = 0; i < 12; i++) CHECK(!tgl_run_frame(r, 0, 0, &err) && !tgl_run_direct_active(r) && r->m.triangles == (i ? 1 : 2), "direct: %s, %u triangles", err.msg, r->m.triangles);
    tgl_run_close(r);
    CHECK(!cz_v3d_target_memory(1, &w, &h) && !cz_v3d_target_memory(2, &w, &h), "closing frees the targets");
}

/* Programs that take turns, as a step into a target and the picture of it do
 * in every frame: the driver checks and copies each once, and every pass runs
 * its own; a program that reads textures has one for targets, which rounds to
 * bytes, and a shorter one for the screen. */
static bool chosen(const sl_prog_t *p, bool target)        /* the next pass's */
{
    u32 words, n;
    const u64 *want = sl_code(p, target, &n), *code = cz_v3d_fs_code_for(CZ_V3D_FS_USER, &words);
    return code && words == n && !memcmp(code, want, n * 8);
}
static bool runs(const sl_prog_t *p, bool target)          /* the last pass ran it */
{
    u32 words, len, bus;
    const u8 *rec = cz_v3d_shader_record(&len);
    memcpy(&bus, rec + 4, 4);
    return chosen(p, target) && bus == CZ_DMA_BUS(cz_v3d_fs_code_for(CZ_V3D_FS_USER, &words));
}
static void turns(void)
{
    static const char src[] =
        "int s[6], show, a[2], now; void setup(void) { char t[200]; for (int i = 0; i < 6; i++) {"
        "sprintf(t, \"uniform sampler2D p; void main() { gl_FragColor = texelFetch(p, ivec2(gl_FragCoord.xy), 0) + %d. / 255.; }\", i); s[i] = tglFragmentShader(t); }"
        "show = tglFragmentShader(\"uniform sampler2D p; void main() { gl_FragColor = texture(p, gl_FragCoord.xy / iResolution.xy); }\");"
        "a[0] = tglTarget(64, 64); a[1] = tglTarget(64, 64); }"
        "void draw(float t) { int f = tglFrame(), many = f < 20 ? 2 : 6; for (int i = 0; i < 4; i++) {"
        "tglTexture(0, a[now], GL_NEAREST); tglPass(a[!now], s[(f + i) % many], 0, 0); now = !now; }"
        "tglTexture(0, a[now], GL_LINEAR); tglShader(f % 5 == 4 ? s[0] : show, 0, 0); }";
    tgl_error_t err;
    cz_v3d_mock_reset(0, 0);
    tgl_run_t *r = tgl_run_open(src, sizeof(src) - 1, 320, 170, &host, &err);
    CHECK(r, "turns: %s", err.msg);
    if (!r) return;
    const sl_prog_t *show = r->shaders[6];
    CHECK(show && show->plain && show->plain_words < show->words && r->shaders[0]->plain, "turns: a program for the screen");
    u32 loads = cz_v3d_user_loads();
    for (int i = 0; i < 20; i++) {              /* s[0], s[1], show; in frame 4 also s[0] for the screen */
        CHECK(!tgl_run_frame(r, 0, 0, &err), "turns: %s", err.msg);
        CHECK(runs(i % 5 == 4 ? r->shaders[0] : show, false), "turns: the picture's program in frame %d", i);
        if (i == 0) CHECK(cz_v3d_user_loads() == loads + 3, "turns: 3 programs came, %u", cz_v3d_user_loads() - loads);
        if (i == 4) CHECK(cz_v3d_user_loads() == loads + 4, "turns: the screen's s[0] is another, %u", cz_v3d_user_loads() - loads);
    }
    CHECK(cz_v3d_user_loads() == loads + 4, "turns: 100 passes with 4 programs, %u checked and copied", cz_v3d_user_loads() - loads);
    /* the driver by itself: the one asked for last runs, whichever was there */
    for (int i = 0; i < 12; i++) {
        const sl_prog_t *p = r->shaders[i % 3];
        CHECK(!tgl_load_shader(p, true) && chosen(p, true), "turns: program %d is found again", i % 3);
        const float in[4] = { 64, 64, 0, 0 };
        cz_v3d_pass_t q = { .target = r->target[1], .uniforms = (const u32 *)(const void *)in, .num_uniforms = p->inputs, .tex = { r->target[0] } };
        CHECK(!cz_v3d_user_pass(&q, NULL) && runs(p, true), "turns: its pass");
    }
    /* more programs than the driver keeps: the oldest go, and come again */
    loads = cz_v3d_user_loads();
    for (int i = 20; i < 40; i++) CHECK(!tgl_run_frame(r, 0, 0, &err) && runs(i % 5 == 4 ? r->shaders[0] : show, false), "turns: 7 programs, frame %d: %s", i, err.msg);
    CHECK(cz_v3d_user_loads() > loads + 20, "turns: programs made room for each other, %u", cz_v3d_user_loads() - loads);
    /* a program that is not allowed is not found either, and the one before it stays */
    const sl_prog_t *p = r->shaders[1];
    CHECK(!tgl_load_shader(p, true) && chosen(p, true), "turns: a good one");
    u64 *bad = malloc(p->words * 8);
    memcpy(bad, p->code, p->words * 8);
    bad[4] = (bad[4] & ~(63ull << 38)) | 50ull << 38;      /* a write to the VPM's address */
    loads = cz_v3d_user_loads();
    CHECK(cz_v3d_user_shader_tex(bad, p->words, p->inputs, p->lookup, p->lookups) == -CZ_EINVAL && chosen(p, true) && cz_v3d_user_loads() == loads, "turns: a bad program");
    CHECK(cz_v3d_user_shader_tex(p->code, p->words, p->inputs + 1, p->lookup, p->lookups) == -CZ_EINVAL, "turns: the same words with another number of uniforms");
    free(bad);
    tgl_run_close(r);
}

/* tests/device/passbench.c from its first frame to its last: a line for each
 * phase, and in none of them a program is checked and copied frame by frame. */
static char said[4096];
static void say(void *user, const char *t, size_t n)
{
    const size_t have = strlen(said);
    memcpy(said + have, t, CZ_MIN(n, sizeof(said) - 1 - have));
}
static void passbench(const char *src, size_t n)
{
    const tgl_host_t talk = { .print = say, .frame_limit_ms = 60000 };
    tgl_error_t err;
    cz_v3d_mock_reset(0, 0);
    memset(said, 0, sizeof(said));
    tgl_run_t *r = tgl_run_open(src, n, 320, 170, &talk, &err);
    CHECK(r, "passbench: %d: %s", err.line, err.msg);
    if (!r) return;
    const u32 loads = cz_v3d_user_loads();
    u32 passes = 0;
    for (int i = 0; i < 960; i++) {
        CHECK(!tgl_run_frame(r, (float)i / 30, 0, &err), "passbench: frame %d: %s", i, err.msg);
        passes += r->passes + 1;
    }
    int lines = 0, phase, frame, many, each, rest;
    for (const char *at = said; (at = strstr(at, "bench ")); at += 6)
        if (sscanf(at, "bench %d: frame %d us, %d passes of %d us, rest %d us;", &phase, &frame, &many, &each, &rest) == 5 && phase == lines) lines++;
    CHECK(lines == 11 && strlen(said) < 2048, "passbench: %d lines, %zu characters (tgl run keeps 2048)\n%s", lines, strlen(said), said);
    CHECK(passes > 4000 && cz_v3d_user_loads() - loads < 24, "passbench: %u passes, %u programs checked and copied", passes, cz_v3d_user_loads() - loads);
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

/* Pictures without a copy: the V3D never draws into the one that is being sent. */
static void shown(void)
{
    static const char src[] =
        "int s; void setup(void) { s = tglFragmentShader(\"void main() { gl_FragColor = vec4(iTime); }\"); }"
        "void draw(float t) { int f = tglFrame(); if (f % 10 == 9) return; if (f % 10 < 5) tglShader(s, 0, 0);"
        "else { glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); glBegin(GL_TRIANGLES); glVertex3f(0, 0, 0); glVertex3f(1, 0, 0); glVertex3f(0, 1, 0); glEnd(); } }";
    tgl_error_t err;
    cz_v3d_mock_reset(0, 0);
    memset(&G, 0, sizeof(G));
    tgl_run_t *r = tgl_run_open(src, sizeof(src) - 1, 320, 170, &host, &err);
    CHECK(r, "show: %s", err.msg);
    if (!r) return;
    int want = 0;
    for (int i = 0; i < 40; i++) {
        const u16 *busy = G.px;
        CHECK(!tgl_run_frame(r, (float)i, 0, &err), "show: %s", err.msg);
        const u16 *px = tgl_run_pixels(r);
        CHECK(!busy || px != busy, "show: frame %d is drawn over the one on its way", i);
        G.rc = i % 7 == 6 ? -CZ_EAGAIN : 0;         /* a toast */
        const bool ok = tgl_run_show(r), can = i % 7 != 6 && px != r->pixels;
        want += can;
        CHECK(ok == can && G.sent == want && (ok ? G.px == px : !G.px), "show: frame %d: %d, %d sent", i, ok, G.sent);
        CHECK(tgl_run_pixels(r) == px, "show: the picture stays readable");
        if (ok) CHECK(cz_gl_output(r->gl) != px && tgl_run_show(r) && G.sent == want, "show: the same one is sent once");
        if (ok && i % 10 == 3) {                    /* an overlay took it into the frame buffer */
            cz_gfx_direct_end();
            CHECK(tgl_run_show(r) && G.sent == ++want && G.px == px, "show: again after an overlay");
        }
    }
    G.waits = 0;
    tgl_run_close(r);
    CHECK(!G.px && G.waits == 1, "show: the end waits for the transfer");
    r = tgl_run_open(src, sizeof(src) - 1, 160, 96, &host, &err);
    CHECK(r && !tgl_run_frame(r, 0, 0, &err) && !tgl_run_show(r), "show: a small picture is not the panel's");
    tgl_run_close(r);
    memset(&G, 0, sizeof(G));
}

/* Exercise native filter switching and both target formats on the actual
 * driver path. test_shader.c checks the colours on the QPU simulator. */
static tgl_filter_t *cat_filter(const char *path)
{
    char src[32768];
    FILE *in = fopen(path, "rb");
    size_t n = in ? fread(src, 1, sizeof(src), in) : 0;
    if (in) fclose(in);
    tgl_error_t err = {0};
    tgl_filter_t *f = n ? tgl_filter_open(src, n, &err) : NULL;
    CHECK(f, "%s: %s", path, err.msg);
    return f;
}

static void cat_passes(void)
{
    cz_v3d_mock_reset(0, 0);
    CHECK(!cz_v3d_init(), "avatar_cat init");
    tgl_filter_t *steam = cat_filter("examples/zclaw/avatar/sketch/steam.glsl");
    tgl_filter_t *room = cat_filter("examples/zclaw/avatar/sketch/avatar_cat.glsl");
    int a = cz_v3d_target_create(96, 32), b = cz_v3d_target_create(96, 32);
    int wire = cz_v3d_tex_create(152, 54);
    u16 *out = cz_dma_alloc(128 * 54 * sizeof(*out), 64);
    float args[41] = {0};
    CHECK(a > 0 && b > 0 && wire > 0 && out, "avatar_cat resources");
    if (steam && room && out) {
        CHECK(!tgl_filter_draw(steam, true, a, 0, a, args, 10, 0, NULL, 0, 0), "avatar_cat feedback");
        for (int i = 0; i < 4; i++) {
            args[40] = i < 3;
            if (i < 3) {
                CHECK(tgl_filter_draw(steam, true, a, 0, b, args, 10, i / 30.f, NULL, 0, 0), "avatar_cat flow %d", i);
                int swap = a; a = b; b = swap;
            }
            CHECK(tgl_filter_draw(room, true, wire, i < 3 ? a : wire, 0, args, 41, i / 30.f, out, 128, 54), "avatar_cat room %d", i);
        }
    }
    cz_dma_free(out);
    cz_v3d_tex_free(wire);
    cz_v3d_tex_free(a);
    cz_v3d_tex_free(b);
    tgl_filter_close(steam);
    tgl_filter_close(room);
}

int main(int argc, char **argv)
{
    cat_passes();
    own_shader();
    passes();
    turns();
    shown();
    tgl_error_t err;
    for (int i = 1; i < argc; i++) {
        FILE *in = fopen(argv[i], "rb");
        static char src[65536];
        const size_t n = in ? fread(src, 1, sizeof(src), in) : 0;
        if (in) fclose(in);
        const char *name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
        const bool gl = strstr(argv[i], "/gl/");            /* as people write them */
        if (!strcmp(name, "v3dbench.c")) bench(src, n);
        if (!strcmp(name, "passbench.c")) passbench(src, n);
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
        if (!gl && strcmp(name, "passbench.c")) direct(name, src, n, !strcmp(name, "cube.c") || !strcmp(name, "torus.c") || !strcmp(name, "v3dbench.c"));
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
