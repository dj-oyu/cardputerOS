/* A sketch on the path of the real device: lib/tgl, the TinyGL front end and
 * drivers/vc/v3d.c as they are in the kernel.  Only the registers are mocked
 * (tests/host/v3d/mock_regs.c), so no pixel is painted; the vertex shaders
 * the driver would start run on tests/host/v3d/qpu_sim.h, and each vertex must
 * land where the wireframe of the emulator draws it, in the same colour. */
#include "../../../lib/tgl/wire.c"
#include <cz/soc.h>
#include <stdio.h>
#include <stdlib.h>
#include "../v3d/qpu_sim.h"
#include "v3d_vs_shader.h"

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
    u32 compared = 0, wrong = 0;
    float worst = 0;
    CHECK(f.verts == cz_v3d_gl_vertex_buffer(NULL), "%s: the sketch writes the GPU's vertex buffer", name);
    for (u32 i = 0; i < f.num_draws; i++) {
        const cz_v3d_gl_draw_t *d = &f.draws[i];
        CHECK(cz_v3d_gl_record(i, NULL), "%s: shader record %u", name, i);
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
    CHECK(compared > f.num_verts / 2 && !wrong, "%s: %u of %u vertices differ (up to %.3f px)", name, wrong, compared, worst);
    u32 bcl = 0, rcl = 0;
    cz_v3d_bcl_bytes(&bcl);
    cz_v3d_rcl_bytes(&rcl);
    CHECK(bcl > 0 && rcl > 0, "%s: control lists", name);
    if (r->m.frames == 1)
        printf("  %-10s %4u triangles, %4u vertices, %2u draws: bin list %u bytes, render list %u; QPU vertices within %.3f px\n",
               name, r->m.triangles, f.num_verts, f.num_draws, bcl, rcl, worst);
}

int main(int argc, char **argv)
{
    tgl_error_t err;
    for (int i = 1; i < argc; i++) {
        FILE *in = fopen(argv[i], "rb");
        static char src[65536];
        const size_t n = in ? fread(src, 1, sizeof(src), in) : 0;
        if (in) fclose(in);
        const char *name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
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
        CHECK(m.gpu && m.frames == 6 && m.triangles && m.temp_mc == 51500, "%s: metrics", name);
        CHECK(m.v3d_permille <= 1000 && m.qpu_permille >= -1 && m.qpu_permille <= 1000, "%s: %u %d", name, m.v3d_permille, m.qpu_permille);
        CHECK(tgl_run_pixels(r) == cz_gl_output(r->gl), "%s: the picture is the GPU's buffer", name);
        tgl_run_close(r);
    }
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
