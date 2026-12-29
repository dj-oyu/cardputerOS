#include "lab.h"
#include "profile.h"
#include <cz/board.h>
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <string.h>
#if defined(CZ_LAB_SWEEP) && defined(CZ_V3D_STALL_BENCH)
#include <cz/v3d_stall.h>
#define LAB_SWEEP
#endif

static int number(const char *p)
{
    if (!*p) return -1;
    int n = 0;
    while (*p) {
        if (*p < '0' || *p > '9') return -1;
        n = n * 10 + (*p++ - '0');
        if (n > 360) return -1;
    }
    return n;
}

static cz_v3d_frame_t make_frame(const cz_lab_experiment_t *e, unsigned frame,
                                cz_v3d_nv_vertex_t *vb, u16 *out, u32 *bits)
{
    cz_lab_scene_t s = {.verts = vb, .mode = CZ_V3D_PRIM_TRIANGLES, .depth = true};
    e->build(&s, frame);
    float phase = frame / 360.0f;
    memcpy(bits, &phase, sizeof(*bits));
    return (cz_v3d_frame_t){
        .verts = vb, .count = s.count, .mode = s.mode, .depth_test = s.depth,
        .cull_back = s.cull,
        .w = 320, .h = 170, .out_rgb565 = out, .clear_rgb565 = s.clear,
        .store_ms = true, .fs_id = e->shader,
        .uniforms = bits, .num_uniforms = e->shader >= CZ_V3D_FS_RINGS ? 1u : 0u
    };
}

static int run(cz_tty_t *tty, const cz_lab_experiment_t *e, int start, int count,
               cz_v3d_perf_t *perf)
{
    if (cz_platform() != CZ_PLATFORM_HW || cz_v3d_init() < 0) {
        cz_tty_printf(tty, "v3dlab: V3D unavailable\n");
        return 1;
    }
    u32 cap;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    if (!vb || cap < CZ_LAB_CAP) return 1;
    u16 *out = cz_dma_alloc(320 * 170 * sizeof(u16), 64);
    if (!out) {
        cz_tty_printf(tty, "v3dlab: no DMA output buffer\n");
        return 1;
    }
    u64 build = 0, submit = 0, display = 0;
    cz_v3d_stats_t st = {0};
    int rc = 0;
    for (int i = 0; i < count; i++) {
        unsigned frame = (start + i) % 360;
        u64 t = cz_time_us();
        u32 bits;
        cz_v3d_frame_t f = make_frame(e, frame, vb, out, &bits);
        build += cz_time_us() - t;
        rc = cz_v3d_submit_profiled(&f, &st, perf);
        if (rc < 0) {
            cz_tty_printf(tty, "v3dlab: %s frame=%u rc=%d stage=%s\n",
                          e->name, frame, rc, cz_v3d_last_stage());
            break;
        }
        submit += st.us;
        t = cz_time_us();
        cz_gfx_blit(0, 0, 320, 170, out);
        cz_gfx_present();
        display += cz_time_us() - t;
        cz_yield();
    }
    cz_dma_free(out);
    if (rc < 0) return 1;
    cz_tty_printf(tty, "v3dlab %s start=%d frames=%d build_us=%lu submit_us=%lu "
                  "present_us=%lu last_verts=%u bfc=%u rfc=%u err=0x%x\n",
                  e->name, start, count, build/count, submit/count, display/count,
                  st.vertex_count, st.bfc, st.rfc, st.errstat);
    cz_perf_report(tty, perf);
    return 0;
}

#ifdef LAB_SWEEP
static int sweep(cz_tty_t *tty, int argc, char **argv)
{
    const char *name = argc > 2 ? argv[2] : "all";
    int phase = argc > 3 ? number(argv[3]) : 0;
    int scale = argc > 4 ? number(argv[4]) : 100;
    bool all = !strcmp(name, "all");
    unsigned index = 0;
    while (!all && index < cz_lab_count && strcmp(name, cz_lab_experiments[index].name))
        index++;
    if (argc > 5 || index == cz_lab_count || phase < 0 || phase >= 360 ||
        (scale != 50 && scale != 100)) {
        cz_tty_printf(tty, "usage: v3dlab sweep [NAME|all [0..359 [50|100]]]\n");
        return 1;
    }
    if (cz_platform() != CZ_PLATFORM_HW || cz_v3d_init() < 0) {
        cz_tty_printf(tty, "v3dlab: V3D unavailable\n");
        return 1;
    }
    u32 cap;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    if (!vb || cap < CZ_LAB_CAP) return 1;
    u16 *out = cz_dma_alloc(320 * 170 * sizeof(u16), 64);
    if (!out) return 1;
    unsigned cases = 0;
    for (unsigned i = index; i < (all ? cz_lab_count : index+1); ++i) {
        const cz_lab_experiment_t *e = &cz_lab_experiments[i];
        for (unsigned j = 0; j < (argc > 3 ? 1u : 2u); ++j) {
            unsigned frame = j ? 288u : (unsigned)phase;
            for (unsigned k = 0; k < (argc > 4 ? 1u : 2u); ++k) {
                u32 bits, words = 0;
                cz_v3d_stats_t st = {0};
                cz_v3d_stall_t sample;
                cz_v3d_lock();
                cz_v3d_frame_t f = make_frame(e, frame, vb, out, &bits);
                /* Scale both the clip window and the 12.4 coordinates. */
                if (k || scale == 50) {
                    f.w /= 2;
                    f.h /= 2;
                    for (u32 n = 0; n < f.count; ++n) {
                        vb[n].xs /= 2;
                        vb[n].ys /= 2;
                    }
                }
                cz_v3d_stall_begin(&sample, 1, NULL);
                int rc = cz_v3d_submit_frame(&f, &st);
                int captured = cz_v3d_stall_end();
                if (!rc) cz_v3d_fs_code_for(f.fs_id, &words);
                cz_v3d_unlock();
                if (rc || captured != 1 || !words) {
                    cz_tty_printf(tty, "vsweep failed name=%s frame=%u w=%d rc=%d samples=%d\n",
                                  e->name, frame, f.w, rc, captured);
                    cz_dma_free(out);
                    return 1;
                }
                const u32 *v = sample.render;
                cz_tty_printf(tty, "vsweep name=%s frame=%u w=%d h=%d verts=%u shader=%u words=%u us=%u "
                              "counts=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
                              e->name, frame, f.w, f.h, f.count, f.fs_id, words, st.render_us,
                              v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7],
                              v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
                cases++;
                cz_sleep_ms(2);
                if (cz_shell_interrupted(tty)) {
                    cz_dma_free(out);
                    return 1;
                }
            }
        }
    }
    cz_dma_free(out);
    cz_tty_printf(tty, "vsweep cases=%u\n", cases);
    return 0;
}
#endif

static int cmd_lab(cz_tty_t *tty, int argc, char **argv)
{
    static bool busy;
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "list"))) {
        for (unsigned i = 0; i < cz_lab_count; i++)
            cz_tty_printf(tty, "%s\n", cz_lab_experiments[i].name);
        return 0;
    }
#ifdef LAB_SWEEP
    if (!strcmp(argv[1], "sweep")) {
        if (busy) return 1;
        busy = true;
        int rc = sweep(tty, argc, argv);
        busy = false;
        return rc;
    }
#endif
    bool profile = !strcmp(argv[1], "profile");
    int pos = profile ? 3 : 1;
    cz_v3d_perf_t perf = {0};
    if (profile && argc > 2) perf.group = cz_perf_group(argv[2]);
    const cz_lab_experiment_t *e = NULL;
    for (unsigned i = 0; i < cz_lab_count && argc > pos; i++) {
        if (!strcmp(argv[pos], cz_lab_experiments[i].name)) e = &cz_lab_experiments[i];
    }
    int start = argc > pos+1 ? number(argv[pos+1]) : 0;
    int count = argc > pos+2 ? number(argv[pos+2]) : 1;
    if (!e || (profile && !perf.group) || argc > pos+3 || start < 0 || start >= 360 || count < 1) {
        cz_tty_printf(tty, "usage: v3dlab list | [profile core|raster] NAME [0..359 [1..360]]\n");
        return 1;
    }
    if (busy) {
        cz_tty_printf(tty, "v3dlab: busy\n");
        return 1;
    }
    busy = true;
    int rc = run(tty, e, start, count, profile ? &perf : NULL);
    busy = false;
    return rc;
}

CZ_SHELL_CMD(v3dlab, "v3dlab list | [profile core|raster] NAME [start [count]] - V3D experiments", cmd_lab);
