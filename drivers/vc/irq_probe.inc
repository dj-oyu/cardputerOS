/* Compare the same offscreen draw with only one V3D source enabled.
 * No persistent change to the system's wait policy. Long IRQ runs have
 * previously stopped the firmware answering property requests. */
#include <cz/tty.h>

int cz_v3d_irq_probe(cz_tty_t *tty, bool binning)
{
    static bool used;
    if (cz_is_emulated() || cz_v3d_init() < 0) {
        cz_tty_printf(tty, "irqprobe: no V3D hardware\n");
        return 1;
    }
    enum { SIDE = 64, PIXELS = SIDE * SIDE, RUNS = 3 };
    const u32 modes[] = {0, binning ? INT_FLDONE : INT_FRDONE};
    const char *labels[] = {"poll", binning ? "FLDONE" : "FRDONE"};
    struct { u32 n, irq, bin, render, total, bad; int mailbox; } r[CZ_ARRAY_SIZE(modes)] = {0};
    const float edge[] = {0, 0, 255, 255};
    cz_v3d_lock();
    if (used || g_lent || gpu_busy || g_target || g_irq_on) {
        cz_v3d_unlock();
        cz_tty_printf(tty, "irqprobe: busy, IRQ enabled or already tested this boot\n");
        return 1;
    }
    u16 *out = cz_dma_alloc(PIXELS * 2, 64);
    u16 *ref = cz_malloc(PIXELS * 2);
    u32 rev = 0;
    int rc = out && ref ? v3d_quad(SIDE, SIDE, edge) : -CZ_ENOMEM;
    if (!rc) rc = cz_mbox_get_firmware_revision(&rev);
    cz_v3d_frame_t frame = {.verts = g_quad, .count = 6, .mode = CZ_V3D_PRIM_TRIANGLES,
                            .w = SIDE, .h = SIDE, .out_rgb565 = out, .store_ms = true};
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(modes) && !rc; i++) {
        for (int k = 0; k < RUNS && !rc; k++) {
            memset(out, 0, PIXELS * 2);
            cz_v3d_stats_t st = {0};
            u32 before = g_irq_count;
            used = true;
            probe_source = modes[i];
            rc = v3d_submit(&frame, &st);
            v3d_wr(R_INTDIS, INT_FRDONE | INT_FLDONE);
            v3d_wr(R_INTCTL, INT_FRDONE | INT_FLDONE);
            v3d_dsb();
            probe_source = 0;
            u32 delta = g_irq_count - before;
            r[i].n++;
            r[i].irq += delta;
            r[i].bin += st.bin_us;
            r[i].render += st.render_us;
            r[i].total += st.us;
            if (!i && !k) {
                memcpy(ref, out, PIXELS * 2);
                if (!ref[PIXELS / 2 + SIDE / 2]) rc = -CZ_EIO;
            }
            for (unsigned j = 0; j < PIXELS; j++) r[i].bad += out[j] != ref[j];
            u32 check = 0;
            r[i].mailbox = cz_mbox_get_firmware_revision(&check);
            if (!rc && (r[i].mailbox || check != rev || delta != !!i || st.irq != !!i || r[i].bad))
                rc = -CZ_EIO;
        }
    }
    cz_dma_free(out);
    cz_free(ref);
    cz_v3d_unlock();
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(modes); i++) {
        u32 n = r[i].n;
        if (n) cz_tty_printf(tty, "irqprobe %s frames=%u irq=%u bin_us=%u render_us=%u mean_us=%u wrong=%u mailbox=%d\n",
                             labels[i], n, r[i].irq, r[i].bin/n, r[i].render/n, r[i].total/n,
                             r[i].bad, r[i].mailbox);
    }
    cz_tty_printf(tty, "irqprobe rc=%d\n", rc);
    return rc ? 1 : 0;
}
