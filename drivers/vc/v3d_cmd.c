/* drivers/vc/v3d_cmd.c — the `v3d` shell command: report what the 3D block is,
   run a hardware triangle and a lit TinyGL cube, and dump the structures the
   GPU wrote so a real device can be checked against the docs. */
#include <cz/v3d.h>
#include "profile.h"
int cz_v3d_extended_test(cz_tty_t *tty, int argc, char **argv);
#include <cz/gl.h>
#include <cz/gfx.h>
#include <cz/tty.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/soc.h>
#include <string.h>
#include <stdlib.h>
int cz_v3d_dma_probe(cz_tty_t *tty, int step, int arg);
int cz_v3d_vcm_test(cz_tty_t *tty, int n);
int cz_v3d_early_z_test(cz_tty_t *tty);
int cz_v3d_panel_check(cz_tty_t *tty);
int cz_v3d_store_test(cz_tty_t *tty);
int cz_v3d_dma_loop(cz_tty_t *tty, int seconds, const char *mode);

#define TRI_W 320
#define TRI_H 158

/* Diagnostics register offsets (same numbers the driver uses). */
enum { OFF_IDENT0 = 0x00000, OFF_IDENT1 = 0x00004, OFF_IDENT2 = 0x00008,
       OFF_L2CACTL = 0x00020, OFF_SLCACTL = 0x00024, OFF_CT0CS = 0x00100,
       OFF_CT1CS = 0x00104, OFF_CT0EA = 0x00108, OFF_CT1EA = 0x0010c,
       OFF_CT0CA = 0x00110, OFF_CT1CA = 0x00114, OFF_PCS = 0x00130,
       OFF_BFC = 0x00134, OFF_RFC = 0x00138, OFF_ERRSTAT = 0x00f20 };

static void print_info(cz_tty_t *tty)
{
    const cz_v3d_info_t *i = cz_v3d_get_info();
    if (!i->present) {
        cz_tty_printf(tty, "v3d: not present (IDENT0=0x%08x -> no V3D block here;"
                           " QEMU/emulator has none)\n", i->ident0);
        if (i->qpu_enable_err < 0)
            cz_tty_printf(tty, "     QPU enable mailbox tag 0x00030012 -> %d\n",
                          i->qpu_enable_err);
        return;
    }
    cz_tty_printf(tty, "V3D ident0=0x%08x magic 'V','3','D' ver=%u\n", i->ident0, i->ver);
    cz_tty_printf(tty, "V3D ident1=0x%08x slices=%u qpus/slice=%u qpu=%u tmus/slice=%u rev=%u vpm=%u KB\n",
                  i->ident1, i->slices, i->qpus_per_slice, i->qpus_total,
                  i->tmus_per_slice, i->rev, i->vpm_kb);
    cz_tty_printf(tty, "V3D ident2=0x%08x\n", i->ident2);
    cz_tty_printf(tty, "V3D completion: %s (%u interrupts)\n",
                  i->irq ? "interrupt" : "polling", i->irqs);
}

static int sub_info(cz_tty_t *tty)
{
    const int rc = cz_v3d_init();
    print_info(tty);
    if (rc == -CZ_ENODEV)
        return 0;                     /* a clean answer is still an answer   */
    return rc < 0 ? 1 : 0;
}

/* One Gouraud triangle straight into the hardware. */
static int sub_tri(cz_tty_t *tty, int argc, char **argv)
{
    if (cz_v3d_init() < 0) {
        cz_tty_printf(tty, "v3d tri: no V3D hardware -> nothing to render\n");
        return 1;
    }
    u32 max = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&max);
    if (!vb || max < 3u)
        return 1;

    u16 *out = cz_dma_alloc(TRI_W * TRI_H * 2u, 64);
    if (!out)
        return 1;

    const u32 bg = CZ_RGB(16, 20, 32);     /* dark navy clear color          */
    vb[0].xs = (TRI_W * 16) / 2; vb[0].ys = 12 * 16;
    vb[0].zs = 0.5f;       vb[0].rhw = 1.0f;
    vb[0].r = 1.0f;        vb[0].g = 0.0f;   vb[0].b = 0.0f;
    vb[1].xs = (TRI_W - 40) * 16; vb[1].ys = (TRI_H - 12) * 16;
    vb[1].zs = 0.5f;       vb[1].rhw = 1.0f;
    vb[1].r = 0.0f;        vb[1].g = 1.0f;   vb[1].b = 0.0f;
    vb[2].xs = 40 * 16;    vb[2].ys = (TRI_H - 12) * 16;
    vb[2].zs = 0.5f;       vb[2].rhw = 1.0f;
    vb[2].r = 0.0f;        vb[2].g = 0.0f;   vb[2].b = 1.0f;

    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb;
    f.count = 3;
    f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = TRI_W;
    f.h = TRI_H;
    f.out_rgb565 = out;
    f.clear_rgb565 = bg;
    f.depth_test = true;
    f.store_ms = true;
    /* Options for bring-up experiments on hardware:
     *   ms  -> store tiles with the MS-resolved packets (codes 24/25)
     *   noz -> no hardware depth test / Z updates                         */
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "ms"))
            f.store_ms = true;
        else if (!strcmp(argv[i], "noz"))
            f.depth_test = false;
        else if (!strcmp(argv[i], "gen"))
            f.store_ms = false;
        else if (!strcmp(argv[i], "rec2"))
            cz_v3d_set_shader_record_variant(1);
        else if (!strcmp(argv[i], "recnv"))
            cz_v3d_set_shader_record_variant(0);
        else if (!strcmp(argv[i], "np"))
            f.no_prims = true;
        else if (!strcmp(argv[i], "nb"))
            f.no_branch = true;
        else if (!strcmp(argv[i], "sem"))
            f.wait_semaphore = true;
        else if (!strcmp(argv[i], "min"))
            f.minimal_rcl = true;
        else if (!strcmp(argv[i], "dfs"))
            f.dummy_fs = true;
        else if (!strncmp(argv[i], "fl=", 3))
            cz_v3d_set_shader_flags((u32)strtoul(argv[i] + 3, NULL, 0));
    }

    cz_v3d_stats_t st;
    const int rc = cz_v3d_submit_frame(&f, &st);
    if (rc < 0) {
        cz_tty_printf(tty, "v3d tri: submit failed (%d) at pass %s\n", rc,
                      cz_v3d_last_stage());
        cz_tty_printf(tty, "  CT0CS=0x%08x CT1CS=0x%08x PCS=0x%08x ERRSTAT=0x%08x\n",
                      cz_v3d_hw_read(0x100), cz_v3d_hw_read(0x104),
                      cz_v3d_hw_read(0x130), cz_v3d_hw_read(0xf20));
        cz_tty_printf(tty, "  CA0=0x%08x EA0=0x%08x CA1=0x%08x EA1=0x%08x BFC=%u RFC=%u\n",
                      cz_v3d_hw_read(0x110), cz_v3d_hw_read(0x108),
                      cz_v3d_hw_read(0x114), cz_v3d_hw_read(0x10c), st.bfc, st.rfc);
        cz_dma_free(out);
        return 1;
    }
    const u32 px = cz_v3d_count_pixels(out, TRI_W, TRI_H, (u16)bg);
    cz_gfx_blit(0, 12, TRI_W, TRI_H, out);
    cz_gfx_present();
    cz_tty_printf(tty, "v3d tri: ok=%d px=%u us=%llu bin=%u render=%u %s bfc=%u rfc=%u err=0x%x\n",
                  px > 0u ? 1 : 0, px, (unsigned long long)st.us, st.bin_us,
                  st.render_us, st.irq ? "irq" : "poll", st.bfc, st.rfc, st.errstat);
    cz_dma_free(out);
    return px > 0u ? 0 : 1;
}

/* A lit cube through the TinyGL Option A frontend. */
static const float k_cube_pos[8][3] = {
    { -1, -1, -1 }, { 1, -1, -1 }, { 1, 1, -1 }, { -1, 1, -1 },
    { -1, -1, 1 },  { 1, -1, 1 },  { 1, 1, 1 },  { -1, 1, 1 },
};
static const u8 k_cube_face[6][4] = {
    { 4, 5, 6, 7 }, { 1, 0, 3, 2 }, { 0, 4, 7, 3 },
    { 5, 1, 2, 6 }, { 3, 7, 6, 2 }, { 0, 1, 5, 4 },
};
static const float k_cube_norm[6][3] = {
    { 0, 0, 1 }, { 0, 0, -1 }, { -1, 0, 0 },
    { 1, 0, 0 }, { 0, 1, 0 },  { 0, -1, 0 },
};
static const float k_face_rgb[6][3] = {
    { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 },
    { 1, 1, 0 }, { 1, 0, 1 }, { 0, 1, 1 },
};

static void draw_cube(cz_gl_ctx_t *ctx, float angle)
{
    cz_gl_begin_frame(ctx);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -4.0f);
    glRotatef(angle, 0.35f, 1.0f, 0.2f);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const float amb[3] = { 0.30f, 0.30f, 0.30f };
    const float dif[3] = { 0.85f, 0.85f, 0.85f };
    const float dir[4] = { -0.4f, -0.7f, -0.6f, 0.0f };
    glLightfv(GL_LIGHT0, GL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glClearColor(0.05f, 0.05f, 0.10f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    for (int f = 0; f < 6; f++) {
        glNormal3f(k_cube_norm[f][0], k_cube_norm[f][1], k_cube_norm[f][2]);
        glColor3f(k_face_rgb[f][0], k_face_rgb[f][1], k_face_rgb[f][2]);
        glBegin(GL_TRIANGLES);
        glVertex3f(k_cube_pos[k_cube_face[f][0]][0], k_cube_pos[k_cube_face[f][0]][1], k_cube_pos[k_cube_face[f][0]][2]);
        glVertex3f(k_cube_pos[k_cube_face[f][1]][0], k_cube_pos[k_cube_face[f][1]][1], k_cube_pos[k_cube_face[f][1]][2]);
        glVertex3f(k_cube_pos[k_cube_face[f][2]][0], k_cube_pos[k_cube_face[f][2]][1], k_cube_pos[k_cube_face[f][2]][2]);
        glEnd();
        glBegin(GL_TRIANGLES);
        glVertex3f(k_cube_pos[k_cube_face[f][0]][0], k_cube_pos[k_cube_face[f][0]][1], k_cube_pos[k_cube_face[f][0]][2]);
        glVertex3f(k_cube_pos[k_cube_face[f][2]][0], k_cube_pos[k_cube_face[f][2]][1], k_cube_pos[k_cube_face[f][2]][2]);
        glVertex3f(k_cube_pos[k_cube_face[f][3]][0], k_cube_pos[k_cube_face[f][3]][1], k_cube_pos[k_cube_face[f][3]][2]);
        glEnd();
    }

    const int tris = cz_gl_end_frame(ctx, NULL);
    (void)tris;
}

static int sub_gltest(cz_tty_t *tty)
{
    if (cz_v3d_init() < 0) {
        cz_tty_printf(tty, "v3d gltest: no V3D hardware -> TinyGL has no backend\n");
        return 1;
    }
    cz_gl_ctx_t *ctx = cz_gl_create(TRI_W, TRI_H);
    if (!ctx) {
        cz_tty_printf(tty, "v3d gltest: cz_gl_create failed\n");
        return 1;
    }
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-0.5f, 0.5f, -0.5f * ((float)TRI_H / (float)TRI_W),
              0.5f * ((float)TRI_H / (float)TRI_W), 0.5f, 20.0f);
    glViewport(0, 0, TRI_W, TRI_H);

    draw_cube(ctx, 35.0f);

    const u32 tris = cz_gl_triangles_last(ctx);
    const u16 *out = cz_gl_output(ctx);
    const u32 px = cz_v3d_count_pixels(out, TRI_W, TRI_H, CZ_RGB(12, 12, 25));
    cz_gfx_blit(0, 12, TRI_W, TRI_H, out);
    cz_gfx_present();

    cz_v3d_stats_t st;
    cz_v3d_last_stats(&st);
    cz_tty_printf(tty, "v3d gltest: ok=%d tris=%u px=%u us=%llu\n",
                  tris > 0u && px > 0u ? 1 : 0, tris, px,
                  (unsigned long long)st.us);
    cz_gl_destroy(ctx);
    return (tris > 0u && px > 0u) ? 0 : 1;
}

static void hexdump(cz_tty_t *tty, const char *what, const u8 *p, u32 n)
{
    if (!p) {
        cz_tty_printf(tty, "%s: not allocated\n", what);
        return;
    }
    for (u32 i = 0; i < n; i += 16u) {
        cz_tty_printf(tty, "  %s+%04x:", what, i);
        for (u32 j = 0; j < 16u && i + j < n; j++)
            cz_tty_printf(tty, " %02x", p[i + j]);
        cz_tty_printf(tty, "\n");
    }
}

static int sub_dump(cz_tty_t *tty)
{
    if (cz_v3d_init() < 0) {
        cz_tty_printf(tty, "v3d dump: no V3D hardware\n");
        return 1;
    }
    static const struct { const char *n; u32 off; } regs[] = {
        { "IDENT0", OFF_IDENT0 }, { "IDENT1", OFF_IDENT1 }, { "IDENT2", OFF_IDENT2 },
        { "L2CACTL", OFF_L2CACTL }, { "SLCACTL", OFF_SLCACTL },
        { "CT0CS", OFF_CT0CS }, { "CT1CS", OFF_CT1CS },
        { "CT0CA", OFF_CT0CA }, { "CT0EA", OFF_CT0EA },
        { "CT1CA", OFF_CT1CA }, { "CT1EA", OFF_CT1EA },
        { "PCS", OFF_PCS }, { "BFC", OFF_BFC }, { "RFC", OFF_RFC },
        { "ERRSTAT", OFF_ERRSTAT },
    };
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
        cz_tty_printf(tty, "%-8s = 0x%08x\n", regs[i].n, cz_v3d_hw_read(regs[i].off));

    u32 len = 0, off = 0;
    const u8 *tiles = cz_v3d_tile_memory(&len, &off);
    if (tiles) {
        /* The first two tile entries tell us what the binner really writes. */
        cz_tty_printf(tty, "tile memory: %u B, allocation at +%u\n", len, off);
        hexdump(tty, "tile_alloc", tiles + off, 64u);
        hexdump(tty, "tsda", tiles, 64u);
    }

    /* What the GPU actually fetched: the wire bytes of both control lists. */
    u32 bl = 0, rl = 0;
    const u8 *bcl = cz_v3d_bcl_bytes(&bl);
    const u8 *rcl = cz_v3d_rcl_bytes(&rl);
    if (bcl)
        cz_tty_printf(tty, "bcl bus=0x%08x..0x%08x\n", CZ_DMA_BUS(bcl),
                      CZ_DMA_BUS(bcl) + bl);
    if (rcl)
        cz_tty_printf(tty, "rcl bus=0x%08x..0x%08x\n", CZ_DMA_BUS(rcl),
                      CZ_DMA_BUS(rcl) + rl);
    if (bcl)
        hexdump(tty, "bcl", bcl, bl > 128u ? 128u : bl);
    if (rcl)
        hexdump(tty, "rcl", rcl, rl > 128u ? 128u : rl);

    u32 rec_len = 0;
    const u8 *rec = cz_v3d_shader_record(&rec_len);
    hexdump(tty, "shader_rec", rec, rec_len > 48u ? 48u : rec_len);
    return 0;
}

static void print_wait(cz_tty_t *tty, const char *pass, const cz_v3d_pass_wait_t *w)
{
    if (!w->attempted) {
        cz_tty_printf(tty, "v3d waits %s skipped\n", pass);
        return;
    }
    cz_tty_printf(tty, "v3d waits %s mode=%s checks=%u sleeps=%u requested_us=%u "
                      "predicted_sleep_us=%u first_check_us=%u elapsed_us=%u rc=%d\n",
                  pass, w->irq_wait ? "irq" : "poll", w->checks, w->sleeps, w->requested_us,
                  w->predicted_sleep_us, w->first_check_us, w->elapsed_us, w->result);
}

static int cmd_v3d(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc >= 2 ? argv[1] : "info";
    if (!strcmp(sub, "waits") && argc == 2) {
        cz_v3d_wait_stats_t waits;
        if (!cz_v3d_last_waits(&waits)) {
            cz_tty_printf(tty, "v3d waits no completed attempt\n");
            return 0;
        }
        print_wait(tty, "bin", &waits.bin);
        print_wait(tty, "render", &waits.render);
        return 0;
    }
    if (!strcmp(sub, "events") && argc == 2) {
        cz_perf_events(tty);
        return 0;
    }
    if (!strcmp(sub, "gltest") && argc > 2)
        return cz_v3d_extended_test(tty, argc, argv);
#ifdef CZ_V3D_IRQ_PROBE
    if (!strcmp(sub, "irqprobe") && argc == 3) {
        extern int cz_v3d_irq_probe(cz_tty_t *, bool);
        if (strcmp(argv[2], "bin") && strcmp(argv[2], "render")) return 2;
        return cz_v3d_irq_probe(tty, !strcmp(argv[2], "bin"));
    }
#endif
    if (!strcmp(sub, "irq") && argc > 2) {
        int rc = cz_v3d_set_irq(!strcmp(argv[2], "on"));
        print_info(tty);
        return rc < 0 ? 1 : 0;
    }
    if (!strcmp(sub, "rtstop") && argc > 2) {
        if (cz_v3d_init() < 0)
            return 1;
        int n = cz_v3d_raytrace_debug_stop((u32)atoi(argv[2]));
        cz_tty_printf(tty, "v3d rtstop %s: %d words\n", argv[2], n);
        return n > 0 ? 0 : 1;
    }
    if (!strcmp(sub, "reset")) {
        const int r = cz_v3d_reset();
        cz_tty_printf(tty, "v3d reset: %d, ERRSTAT 0x%x\n", r, cz_v3d_hw_read(0xf20u));
        return r < 0;
    }
    if (!strcmp(sub, "rd") && argc > 2) {        /* bring-up: read a register */
        const u32 off = (u32)strtoul(argv[2], NULL, 0);
        cz_tty_printf(tty, "V3D[0x%03x] = 0x%08x\n", off, cz_v3d_hw_read(off));
        return 0;
    }
    if (!strcmp(sub, "wr") && argc > 3) {        /* bring-up: write a register */
        const u32 off = (u32)strtoul(argv[2], NULL, 0), v = (u32)strtoul(argv[3], NULL, 0);
        cz_v3d_hw_write(off, v);
        cz_tty_printf(tty, "V3D[0x%03x] = 0x%08x (wrote 0x%x)\n", off, cz_v3d_hw_read(off), v);
        return 0;
    }
    if (!strcmp(sub, "storetest"))
        return cz_v3d_store_test(tty);
    if (!strcmp(sub, "panelcheck"))
        return cz_v3d_panel_check(tty);
    if (!strcmp(sub, "earlyz")) {
        if (argc > 2 && !strcmp(argv[2], "test"))
            return cz_v3d_early_z_test(tty);
        if (argc > 2)
            cz_v3d_set_early_z(!strcmp(argv[2], "on"));
        cz_tty_printf(tty, "v3d early-Z: %s\n", cz_v3d_early_z() ? "on" : "off");
        return 0;
    }
    if (!strcmp(sub, "pack")) {
        if (argc > 2 && cz_v3d_set_packed(!strcmp(argv[2], "on")) < 0)
            return 1;
        u32 fs = 0, cs = 0, vl = 0, vf = 0, rt = 0;
        cz_v3d_fs_code_ptr(&fs);
        cz_v3d_gl_code(0, &cs);
        cz_v3d_gl_code(1, &vl);
        cz_v3d_gl_code(2, &vf);
        cz_v3d_fs_code_for(CZ_V3D_FS_RAYTRACE, &rt);
        cz_tty_printf(tty, "v3d shaders: %s; words: triangle %u, coordinate %u, vertex lit %u, vertex %u, "
                      "raytracer %u\n", cz_v3d_packed() ? "packed" : "as emitted", fs, cs, vl, vf, rt);
        return 0;
    }
    if (!strcmp(sub, "vcmtest"))
        return cz_v3d_vcm_test(tty, argc > 2 ? atoi(argv[2]) : 40);
    if (!strcmp(sub, "err")) {
        cz_tty_printf(tty, "ERRSTAT 0x%x\n", cz_v3d_hw_read(0xf20u));
        return 0;
    }
    if (!strcmp(sub, "dmaloop"))
        return cz_v3d_dma_loop(tty, argc > 2 ? atoi(argv[2]) : 5, argc > 3 ? argv[3] : "");
    if (!strcmp(sub, "dmaprobe") && argc > 2)
        return cz_v3d_dma_probe(tty, atoi(argv[2]), argc > 3 ? atoi(argv[3]) : 0);
    if (!strcmp(sub, "rthpad") && argc > 2) {
        cz_v3d_rth_pad((u32)atoi(argv[2]));
        return 0;
    }
    if (!strcmp(sub, "perf")) {
        if (argc > 2) {
            cz_v3d_perf_enable(!strcmp(argv[2], "on"));
            return 0;
        }
        static const char *const names[32] = {
            [2] = "quads clipped (early-Z)", [3] = "quads shaded", [5] = "quads failing Z test",
            [13] = "qpu idle cycles", [14] = "qpu vertex cycles", [15] = "qpu fragment cycles", [16] = "qpu valid instr cycles",
            [17] = "qpu stall tmu", [18] = "qpu stall scoreboard", [19] = "qpu stall varyings",
            [20] = "icache hits", [21] = "icache misses", [22] = "ucache hits",
            [23] = "ucache misses", [28] = "l2 hits", [29] = "l2 misses",
        };
        u32 ev[CZ_V3D_PERF_MAX], cnt[CZ_V3D_PERF_MAX];
        const int n = cz_v3d_perf_read(ev, cnt);
        if (n <= 0) {
            cz_tty_printf(tty, "v3d perf: no frame counted (v3d perf on, then draw)\n");
            return 1;
        }
        for (int i = 0; i < n; i++)
            cz_tty_printf(tty, "  %2u %-24s %10u\n", ev[i], ev[i] < 32u && names[ev[i]] ? names[ev[i]] : "?",
                          cnt[i]);
        return 0;
    }
    if (!strcmp(sub, "clock")) {        /* [MHz]: until the CPU's clock changes */
        u32 v3d = 0, arm = 0, core = 0;
        if (argc > 2) {
            u32 lo = 0, hi = 0;             /* what config.txt allows, nothing above */
            const u32 hz = (u32)atoi(argv[2]) * 1000000u;
            if (cz_mbox_get_min_clock_rate(CZ_CLK_V3D, &lo) < 0 || cz_mbox_get_max_clock_rate(CZ_CLK_V3D, &hi) < 0 ||
                hz < lo || hz > hi || cz_mbox_set_clock_rate(CZ_CLK_V3D, hz, false) < 0) {
                cz_tty_printf(tty, "v3d clock: %u to %u MHz\n", lo / 1000000u, hi / 1000000u);
                return 1;
            }
        }
        cz_mbox_get_clock_rate_measured(CZ_CLK_V3D, &v3d);
        cz_mbox_get_clock_rate_measured(CZ_CLK_ARM, &arm);
        cz_mbox_get_clock_rate_measured(CZ_CLK_CORE, &core);
        cz_tty_printf(tty, "measured: v3d %u, arm %u, core %u MHz\n", v3d / 1000000u, arm / 1000000u, core / 1000000u);
        return 0;
    }
    if (!strcmp(sub, "info"))
        return sub_info(tty);
    if (!strcmp(sub, "tri"))
        return sub_tri(tty, argc, argv);
    if (!strcmp(sub, "gltest"))
        return sub_gltest(tty);
    if (!strcmp(sub, "dump"))
        return sub_dump(tty);
    cz_tty_printf(tty, "usage: v3d [info|tri|gltest [pipeline|extended|web|transfer|parallel|pingpong]|events|waits|dump|clock [MHz]|perf [on|off]|earlyz [on|off|test]|pack [on|off]] - VideoCore IV V3D hardware 3D\n");
    return 1;
}

CZ_SHELL_CMD(v3d, "v3d [info|tri|gltest [pipeline|extended|web|transfer|parallel|pingpong]|events|waits|dump|clock [MHz]|perf [on|off]|earlyz [on|off|test]|pack [on|off]] - VideoCore IV V3D HW 3D + TinyGL Option A",
             cmd_v3d);
