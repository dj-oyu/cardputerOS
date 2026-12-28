#include "lab.h"
#include "profile.h"
#include <cz/board.h>
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <string.h>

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
        cz_lab_scene_t s = {.verts = vb, .mode = CZ_V3D_PRIM_TRIANGLES, .depth = true};
        e->build(&s, frame);
        float phase = frame / 360.0f;
        u32 bits;
        memcpy(&bits, &phase, sizeof(bits));
        cz_v3d_frame_t f = {
            .verts = vb, .count = s.count, .mode = s.mode, .depth_test = s.depth,
            .cull_back = s.cull,
            .w = 320, .h = 170, .out_rgb565 = out, .clear_rgb565 = s.clear,
            .store_ms = true, .fs_id = e->shader,
            .uniforms = &bits, .num_uniforms = e->shader >= CZ_V3D_FS_RINGS ? 1u : 0u
        };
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

static int cmd_lab(cz_tty_t *tty, int argc, char **argv)
{
    static bool busy;
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "list"))) {
        for (unsigned i = 0; i < cz_lab_count; i++)
            cz_tty_printf(tty, "%s\n", cz_lab_experiments[i].name);
        return 0;
    }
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
