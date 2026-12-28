/* Keep the programmable GL profile separate from the sketch recorder ABI. */
#include <cz/v3d.h>
#include <cz/webgl.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <string.h>
#include "pingpong.h"
#include "gl_probe_extended.h"
#include "gl_probe_web.h"
#include "compute.h"

static void print_transfer(cz_tty_t *tty, const char *path, unsigned n,
                           u64 elapsed, const vc_add_profile *p)
{
    cz_tty_printf(tty, "%s n=%u total=%llu prep=%llu queue=%llu finish=%llu jobs=%u copied=%u\n",
                  path, n, (unsigned long long)elapsed, (unsigned long long)p->prepare,
                  (unsigned long long)p->submit, (unsigned long long)p->finish,
                  p->launches, p->copied);
}

/* Private driver sweep: one input pair, no GL upload or readback in the
 * timed interval. Keep the input allocation pinned on ambiguous completion. */
static int sub_parallel(cz_tty_t *tty)
{
    if (cz_v3d_init() < 0 || !cz_vc_worker_limit(2)) {
        cz_tty_printf(tty, "v3d gltest: no V3D hardware or VPM reservation\n");
        return 1;
    }
    enum { N = 65536 };
    float *a = cz_memalign(64, 3 * N * sizeof(float));
    if (!a) return 1;
    float *b = a + N, *ref = b + N;
    for (unsigned i = 0; i < N; ++i) {
        a[i] = (float)((int)i - 31017) * 0.25f;
        b[i] = (float)((int)(i % 983) - 111) * 0.5f;
    }
    probe_cpu_add(ref, a, b, N);
    const unsigned sizes[] = {4096, 4112, N};
    unsigned limit = CZ_MIN(cz_vc_worker_limit(2), (unsigned)VC_ADD_WORKERS);
    for (unsigned w = 1; w <= limit; w *= 2) {
        for (unsigned overlap = 0; overlap <= 1; ++overlap) {
            for (unsigned s = 0; s < sizeof(sizes)/sizeof(sizes[0]); s++) {
                cz_yield();
                unsigned n = sizes[s];
                u8 *base = NULL;
                u64 start = cz_time_us();
                int rc = cz_vc_vadd_run(&base, a, b, n, w, overlap);
                u64 us = cz_time_us() - start;
                if (rc) {
                    cz_tty_printf(tty, "parallel w=%u overlap=%u n=%u rc=%d srq=%08x err=%08x\n",
                                  w, overlap, n, rc, cz_is_emulated() ? 0 : cz_v3d_hw_read(0x43c),
                      cz_is_emulated() ? 0 : cz_v3d_hw_read(0xf20));
                    if (rc != -CZ_EIO) cz_free(a);
                    return 1;
                }
                vc_add_profile p = cz_vc_vadd_profile();
                const float *out = (const float *)(base + 64);
                unsigned i = 0;
                while (i < n && out[i] == ref[i]) i++;
                cz_free(base);
                if (i != n || p.workers != w) {
                    cz_tty_printf(tty, "parallel w=%u overlap=%u n=%u verified=%u workers=%u\n",
                                  w, overlap, n, i, p.workers);
                    cz_free(a);
                    return 1;
                }
                cz_tty_printf(tty, "w=%u overlap=%u rows=%u ", w, overlap, p.rows);
                print_transfer(tty, "parallel", n, us, &p);
            }
        }
    }
    cz_free(a);
    return 0;
}

static int sub_transfer(cz_tty_t *tty)
{
    if (cz_v3d_init() < 0) {
        cz_tty_printf(tty, "v3d gltest: no V3D hardware -> TinyGL has no backend\n");
        return 1;
    }
    static const unsigned sizes[] = {256, 1031, 4096, 65536};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(sizes[0]); ++i) {
        probe_times t;
        unsigned stage = probe_run(sizes[i], &t, true);
        if (!t.qpu && !stage) stage = 8;
        if (stage) {
            cz_tty_printf(tty, "transfer n=%u stage=%u SRQCS=%08x err=%08x\n",
                          sizes[i], stage, cz_is_emulated() ? 0 : cz_v3d_hw_read(0x43c),
                      cz_is_emulated() ? 0 : cz_v3d_hw_read(0xf20));
            return 1;
        }
        print_transfer(tty, "shared", sizes[i], t.dispatch_us, &t.shared);
        if (t.staged.launches)
            print_transfer(tty, "staged", sizes[i], t.staged_us, &t.staged);
    }
    return 0;
}

static int sub_web(cz_tty_t *tty)
{
    if (!cz_is_emulated() && (cz_v3d_init() < 0 || !cz_v3d_available())) {
        cz_tty_printf(tty, "v3d gltest: no V3D hardware -> TinyGL has no backend\n");
        return 1;
    }
    web_times t;
    int rc = probe_web(&t);
    cz_tty_printf(tty, "web glyphs=400 rc=%d vertices=%u wrong=%u upload_us=%llu frame_us=%llu cpu_us=%llu\n",
                  rc, t.vertices, t.wrong, (unsigned long long)t.upload_us,
                  (unsigned long long)t.frame_us, (unsigned long long)t.cpu_us);
    return rc != 0;
}

static int sub_extended(cz_tty_t *tty)
{
    if (cz_v3d_init() < 0) {
        cz_tty_printf(tty, "v3d gltest: no V3D hardware -> TinyGL has no backend\n");
        return 1;
    }
    unsigned geometry = probe_isolated(probe_geometry);
    unsigned surface = probe_isolated(probe_surfaces);
    unsigned state = probe_isolated(probe_state);
    cz_tty_printf(tty, "GL failure stages (0=pass): geometry=%u surface=%u state=%u\n",
                  geometry, surface, state);
    static const unsigned sizes[] = {255, 256, 1024, 1031, 4096, 65536};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(sizes[0]); ++i) {
        probe_times t;
        unsigned stage = probe_batch(sizes[i], &t);
        if (!stage && t.qpu != (sizes[i] >= 256)) stage = 8;
        cz_tty_printf(tty, "n=%u stage=%u qpu=%u dispatch_us=%llu neon16_us=%llu\n",
                      sizes[i], stage, t.qpu, (unsigned long long)t.dispatch_us,
                      (unsigned long long)t.cpu_us);
        if (stage) return 1;
    }
    probe_times scaled;
    unsigned stage = probe_vector(8453, &scaled, false, true);
    if (!stage && (!scaled.qpu || scaled.shared.launches < 3 ||
                   scaled.shared.checks_in_flight + 1 != scaled.shared.launches)) stage = 8;
    cz_tty_printf(tty, "scaled SSBO stage=%u workers=%u groups=%u overlap_checks=%u dispatch_us=%llu\n",
                  stage, scaled.shared.workers, scaled.shared.launches, scaled.shared.checks_in_flight,
                  (unsigned long long)scaled.dispatch_us);
    return geometry || surface || state || stage;
}

static int sub_pipeline(cz_tty_t *tty)
{
    if (!cz_is_emulated() && cz_v3d_init() < 0) {
        cz_tty_printf(tty, "v3d gltest: no V3D hardware -> TinyGL has no backend\n");
        return 1;
    }
    {
        cz_gl_ctx_t *probe = cz_gl_create(64, 64);
        if (!probe) {
            cz_tty_printf(tty, "v3d gltest: cz_gl_create failed\n");
            return 1;
        }
        u64 start = cz_time_us();
        u32 pixels[2] = {0};
        bool draw = probe_draw(probe, pixels);
        u64 middle = cz_time_us();
        u32 before = cz_vc_vadd_completions();
        bool compute = probe_compute();
        u64 end = cz_time_us();
        cz_tty_printf(tty, "v3d gltest pipeline: draw=%d draw_us=%llu compute=%d compute_us=%llu qpu=%d\n",
                      draw, (unsigned long long)(middle - start), compute,
                      (unsigned long long)(end - middle),
                      cz_vc_vadd_completions() != before);
        cz_tty_printf(tty, "RGB center=%06x corner=%06x SRQCS=%08x err=%08x gl=%x\n",
                      pixels[0], pixels[1], cz_is_emulated() ? 0 : cz_v3d_hw_read(0x43c),
                      cz_is_emulated() ? 0 : cz_v3d_hw_read(0xf20), glGetError());
        cz_gl_destroy(probe);
        return !(draw && compute);
    }
}

static bool ping_number(const char *p, unsigned *value)
{
    unsigned n = 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        n = 10 * n + (unsigned)(*p - '0');
        if (n > 65536) return false;
    }
    *value = n;
    return n != 0;
}

static int sub_pingpong(cz_tty_t *tty, int argc, char **argv)
{
    unsigned workers = 2, count = 65536;
    if (argc > 5 || (argc >= 4 && !ping_number(argv[3], &workers)) ||
        (workers != 1 && workers != 2 && workers != 4) ||
        (argc == 5 && !ping_number(argv[4], &count))) {
        cz_tty_printf(tty, "usage: v3d gltest pingpong [1|2|4 [1..65536]]\n");
        return 1;
    }
    if (!cz_vc_pingpong_cpu_check()) {
        cz_tty_printf(tty, "pingpong: CPU self-test failed\n");
        return 1;
    }
    if (cz_v3d_init() < 0 || !cz_v3d_available() || cz_v3d_get_info()->qpu_enable_err < 0) {
        cz_tty_printf(tty, "v3d gltest: NEON check passed, no V3D hardware or QPU unavailable\n");
        return 1;
    }
    int rc = cz_vc_pingpong(tty, workers, count);
    if (rc) cz_tty_printf(tty, "pingpong rc=%d\n", rc);
    return rc != 0;
}

int cz_v3d_extended_test(cz_tty_t *tty, int argc, char **argv)
{
    if (!strcmp(argv[2], "pingpong")) return sub_pingpong(tty, argc, argv);
    if (argc == 3) {
        if (!strcmp(argv[2], "parallel")) return sub_parallel(tty);
        if (!strcmp(argv[2], "transfer")) return sub_transfer(tty);
        if (!strcmp(argv[2], "web")) return sub_web(tty);
        if (!strcmp(argv[2], "extended")) return sub_extended(tty);
        if (!strcmp(argv[2], "pipeline")) return sub_pipeline(tty);
    }
    cz_tty_printf(tty, "usage: v3d gltest [pipeline|extended|web|transfer|parallel|pingpong]\n");
    return 1;
}
