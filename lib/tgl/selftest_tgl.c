/* `tgltest`: the machine code against the register VM, inside the kernel.
 * Only with -D CZ_SELFTEST_TGL; tests/integration/tgl_jit.py runs it. */
#ifdef CZ_SELFTEST_TGL
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../tests/host/tgl/test_tgl.c"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include "../../lib/tgl/selftest_count.h"

int  tgl_selftest_parts(cz_tty_t *tty, const char *only);
int  bench_app_setup(int scene, int n, float angle, cz_gl_ctx_t *c);

/* CPU time of one frame's C code, 1/100 us: the app compiled by gcc, machine code, VM */
static void scenes(cz_tty_t *tty, char *src, size_t n)
{
    char *at = strstr(src, "#define SCENE 1");
    enum { FRAMES = 20 };
    static const char *const who[] = { "gcc", "machine", "VM" };
    const bool counters = tgl_count_open();
    for (int s = 0; at && s < 7; s++) {
        u32 t[3] = { 0 };
        tgl_count_t c[3][2] = { 0 };
        at[14] = (char)('1' + s);
        for (int v = 0; v < 3; v++) {
            tgl_host_t h = host;
            h.interpret = v == 2;
            h.frame_limit_ms = 60000;
            const u64 open = cz_time_us();
            tgl_run_t *r = tgl_run_open(src, n, 320, 158, &h, &err);
            if (!s && v) cz_tty_printf(tty, "open%s: %u us\n", v == 1 ? " with machine code" : "", (u32)(cz_time_us() - open));
            if (!r) { cz_tty_printf(tty, "%s\n", err.msg); tgl_count_close(); return; }
            /* the ray tracers: nothing for the CPU, and natively a real submission */
            if (r->gpu && (s == 4 || s == 5)) { tgl_run_close(r); break; }
            for (int k = 0; k < FRAMES; k++) {
                const tgl_cell_t a = { .f = 0 };
                cz_gl_begin_frame(r->gl);
                gl1_begin_frame(r);
                r->call_start = r->polled = r->yielded = cz_time_us();
                const u64 from = cz_time_us();
                tgl_count_begin(k & 1);
                if (v == 0) bench_app_setup(s, 3000, 25 + 2.8f * (float)k, r->gl);
                else if (tgl_vm_call(&r->vm, r->prog->draw, &a, r->prog->draw_t)) cz_tty_printf(tty, "%s\n", r->vm.err.msg);
                tgl_count_end(&c[v][k & 1]);
                t[v] += (u32)(cz_time_us() - from);
            }
            tgl_run_close(r);
        }
        cz_tty_printf(tty, "scene %d: native %u.%02u us, machine code %u.%02u, VM %u.%02u\n", s + 1, t[0] / FRAMES, t[0] * 5 % 100,
                      t[1] / FRAMES, t[1] * 5 % 100, t[2] / FRAMES, t[2] * 5 % 100);
        if (!counters || !t[2]) continue;
        tgl_count_head(tty, "one frame");
        for (int v = 0; v < 3; v++) tgl_count_line(tty, "", who[v], c[v], FRAMES / 2);
    }
    tgl_count_close();
}

/* Shaders (GLSL, `//---` lines between them) on the V3D and as sl_draw() computes them.
 * The V3D's 1/x, sin and so on are coarser: some pixels at an edge may differ. */
static void shaders(cz_tty_t *tty, char *all)
{
    static const char head[] = "float u[64]; void setup(void) { for (int i = 0; i < 64; i++) u[i] = 0.7f; }\nvoid draw(float t) { tglShader(tglFragmentShader(R\"(",
                      tail[] = ")\"), u, %u); }";
    u16 *want = cz_malloc(320 * 170 * 2);
    char *src = cz_malloc(strlen(all) + sizeof(head) + sizeof(tail) + 16);
    enum { STEP = 4 };                          /* one pixel of 16: the CPU is slow */
    int number = 0;
    for (char *next; want && src && all; all = next) {
        next = strstr(all, "\n//---\n");
        if (next) { *next = 0; next += 7; }
        number++;
        sl_prog_t *p = NULL;
        u32 uniforms = 0;
        for (const char *q = all; (q = strstr(q, "uniform float ")); q++) uniforms++;       /* all these files have */
        strcpy(src, head);
        strcat(src, all);
        snprintf(src + strlen(src), sizeof(tail) + 16, tail, uniforms);
        tgl_host_t h = host;
        h.frame_limit_ms = 60000;
        tgl_run_t *r = tgl_run_open(src, strlen(src), 320, 170, &h, &err);
        checks++;
        const u64 t0 = cz_time_us();
        if (!r || tgl_run_frame(r, 1.3f, 0, &err)) { failures++; cz_tty_printf(tty, "FAIL shader %d: %s\n", number, err.msg); tgl_run_close(r); continue; }
        const u64 t1 = cz_time_us();
        p = r->shaders[0];
        const u16 *got = tgl_run_pixels(r);
        u32 off = 0, near = 0, worst = 0;
        sl_like_v3d = r->gpu;
        const bool drawn = sl_draw(p, &r->uniforms[0].u, 1.3f, 0, NULL, want, 320, 170, STEP);
        sl_like_v3d = 0;
        if (!drawn) off = ~0u;
        else for (int y = 0; y < 170; y += STEP) for (int x = 0; x < 320; x += STEP) {
            const u32 a = got[y * 320 + x], b = want[y * 320 + x];
            const u32 d = (u32)CZ_MAX(abs((int)(a >> 11) - (int)(b >> 11)), CZ_MAX(abs((int)(a >> 6 & 31) - (int)(b >> 6 & 31)), abs((int)(a & 31) - (int)(b & 31))));
            near += d == 1; off += d > 1; worst = CZ_MAX(worst, d);
        }
        const bool bad = r->gpu && off > 320 * 170 / (STEP * STEP) / 50;
        failures += bad;
        cz_tty_printf(tty, "%sshader %d: %u words, cost %u, frame %u us, render %u us, off by 1/31: %u, more: %u (worst %u)\n", bad ? "FAIL " : "", number,
                      p->words, p->cost, (u32)(t1 - t0), r->m.render_us, near, off, worst);
        tgl_run_close(r);
    }
    cz_free(want);
    cz_free(src);
}

static int cmd(cz_tty_t *tty, int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "";
    const int count = argc > 2 ? atoi(argv[2]) : 0;
    if (argc > 3) seed = (u32)atoi(argv[3]);
    if (!strcmp(what, "parts")) return tgl_selftest_parts(tty, argc > 2 ? argv[2] : NULL);
    checks = failures = compared = 0;
    undefined = -1;
    if (!strcmp(what, "language")) { language(); errors(); opengl(); }
    else if (!strcmp(what, "random")) random_programs(count);
    else if (argc > 4) {
        char *src;
        size_t n;
        if (cz_read_file(argv[4], &src, &n)) { cz_tty_puts(tty, "cannot read the file\n"); return 1; }
        if (!strcmp(what, "scenes")) scenes(tty, src, n);
        else if (!strcmp(what, "shaders")) shaders(tty, src);
        else {
            both(src, n, &host);
            undefined = 0;
            fuzz(src, n, count);
        }
        cz_free(src);
    } else { cz_tty_puts(tty, "usage: tgltest language | random COUNT SEED | fuzz COUNT SEED FILE | scenes 0 0 v3dbench.c | shaders 0 0 FILE.glsl | parts [NAME]\n"); return 2; }
    cz_tty_printf(tty, "tgltest %s: %d checks, %d failures, %d compared, %d undefined\n", what, checks, failures, compared, CZ_MAX(undefined, 0));
    return failures != 0;
}
CZ_SHELL_CMD(tgltest, "tgltest - machine code of sketches against the VM", cmd);
#endif
