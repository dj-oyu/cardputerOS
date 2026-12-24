/* `v3d dmaloop`: a spinning cube on cz/v3d_chain.h, drawn and shown with no
 * CPU in the loop, and the numbers and checks around it.  `swap` renders
 * ordinary RGB565 and lets a DMA channel swap the bytes, `one` keeps that on
 * one channel, `bars` swaps a fixed picture instead (the `lcd test` bars), to
 * compare the panel's colours with the normal driver's; `dry` starts
 * nothing, to compare the CPU's idle time.
 * Where a frame's time goes: `time` has the ring write down the system timer
 * at each stage; `empty` does so with the cube out of sight, which leaves what
 * clearing and storing the tiles costs; `overlap` sends a fixed picture while
 * the V3D draws, as double buffering would. */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <cz/tty.h>
#include <cz/soc.h>
#include <cz/display_lcd.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "v3d_chain_priv.h"

#define POSES 256u

/* ---- the scene: a lit cube, 256 precomputed poses ------------------------------- */
static void mat_mul(float *o, const float *a, const float *b)   /* column-major */
{
    float t[16];
    for (int c = 0; c < 4; c++)
        for (int rr = 0; rr < 4; rr++) {
            float s = 0;
            for (int k = 0; k < 4; k++)
                s += a[k * 4 + rr] * b[c * 4 + k];
            t[c * 4 + rr] = s;
        }
    memcpy(o, t, sizeof(t));
}

static void cube_pose(cz_v3d_gl_draw_t *d, u32 frame)
{
    const float a = (float)frame * (6.2831853f / (float)POSES);
    const float cy = cosf(a), sy = sinf(a), cx = cosf(2.0f * a), sx = sinf(2.0f * a);
    /* MV = translate(0,0,-4) * rotY(a) * rotX(2a) */
    const float ry[16] = { cy, 0, -sy, 0,  0, 1, 0, 0,  sy, 0, cy, 0,  0, 0, 0, 1 };
    const float rx[16] = { 1, 0, 0, 0,  0, cx, sx, 0,  0, -sx, cx, 0,  0, 0, 0, 1 };
    float mv[16];
    mat_mul(mv, ry, rx);
    mv[14] = -4.0f;
    const float f = 1.0f / tanf(0.5f * 0.9f), asp = (float)CZ_LCD_WIDTH / (float)CZ_LCD_HEIGHT;
    const float n = 1.0f, fa = 10.0f;
    const float p[16] = { f / asp, 0, 0, 0,  0, f, 0, 0,  0, 0, (fa + n) / (n - fa), -1,
                          0, 0, 2 * fa * n / (n - fa), 0 };
    mat_mul(d->mvp, p, mv);
    for (int c = 0; c < 3; c++)
        for (int rr = 0; rr < 3; rr++)
            d->nmat[c * 3 + rr] = mv[c * 4 + rr];
}

/* hidden: beside the view, so the binner drops every triangle */
static void pose(cz_v3d_gl_draw_t *d, u32 frame, bool hidden)
{
    cube_pose(d, frame);
    for (int c = 0; hidden && c < 4; c++)
        d->mvp[c * 4] += 1000.0f * d->mvp[c * 4 + 3];       /* x += 1000 w */
}

static u32 cube_mesh(cz_v3d_gl_vertex_t *v)
{
    static const float col[6][3] = { { 1, .3f, .2f }, { .2f, 1, .3f }, { .3f, .4f, 1 },
                                     { 1, 1, .2f }, { .2f, 1, 1 }, { 1, .3f, 1 } };
    u32 n = 0;
    for (int face = 0; face < 6; face++) {
        const int ax = face >> 1;
        const float s = (face & 1) ? -1.0f : 1.0f;
        float q[4][3];
        for (int c = 0; c < 4; c++) {
            const float u = (c == 1 || c == 2) ? 1.0f : -1.0f, w = (c >= 2) ? 1.0f : -1.0f;
            q[c][ax] = s;
            q[c][(ax + 1) % 3] = u * s;
            q[c][(ax + 2) % 3] = w;
        }
        static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
        for (int k = 0; k < 6; k++) {
            cz_v3d_gl_vertex_t *o = &v[n++];
            o->x = q[idx[k]][0]; o->y = q[idx[k]][1]; o->z = q[idx[k]][2];
            o->nx = ax == 0 ? s : 0; o->ny = ax == 1 ? s : 0; o->nz = ax == 2 ? s : 0;
            o->r = col[face][0]; o->g = col[face][1]; o->b = col[face][2];
        }
    }
    return n;
}

/* ---- the command ------------------------------------------------------------------ */
static int by_value(const void *a, const void *b)
{
    const u32 x = *(const u32 *)a, y = *(const u32 *)b;
    return x < y ? -1 : x > y;
}

static void print_times(cz_tty_t *tty, cz_v3d_chain_t *c, bool overlap)
{
    static const struct { const char *name; u8 from, to; } parts[] = {
        { "start V3D", V3D_T_START, V3D_T_BIN }, { "bin", V3D_T_BIN, V3D_T_BINNED },
        { "to render", V3D_T_BINNED, V3D_T_RENDER }, { "render", V3D_T_RENDER, V3D_T_RENDERED },
        { "to send", V3D_T_RENDERED, V3D_T_SEND }, { "command", V3D_T_SEND, V3D_T_PIXELS },
        { "pixels", V3D_T_PIXELS, V3D_T_SENT }, { "wait, stop?", V3D_T_SENT, V3D_T_END },
        { "wait for SPI", V3D_T_RENDERED, V3D_T_END },
        { "whole frame", V3D_T_START, V3D_T_COUNT },                /* start to start */
    };
    u32 (*t)[V3D_T_COUNT] = cz_malloc(256u * sizeof(*t)), *v = cz_malloc(256u * 4u);
    const u32 n = t && v ? v3d_chain_times(c, t, 256u) : 0;
    if (n < 2u)
        cz_tty_printf(tty, "no times\n");
    else
        cz_tty_printf(tty, "us over %u frames    min  median     max  (waits are seen within 50 us)\n", n);
    for (u32 p = 0; n >= 2u && p < CZ_ARRAY_SIZE(parts); p++) {
        const u32 from = parts[p].from, to = parts[p].to;
        /* side by side, the V3D's end and the transfer's start have no order */
        if (overlap ? from == V3D_T_SENT || (from == V3D_T_RENDERED && to == V3D_T_SEND)
                    : from == V3D_T_RENDERED && to == V3D_T_END)
            continue;
        for (u32 i = 0; i + 1u < n; i++)
            v[i] = (to == V3D_T_COUNT ? t[i + 1u][V3D_T_START] : t[i][to]) - t[i][from];
        qsort(v, n - 1u, 4, by_value);
        cz_tty_printf(tty, "  %-14s %8u%8u%8u\n", parts[p].name, v[0], v[(n - 1u) / 2u], v[n - 2u]);
    }
    cz_free(t);
    cz_free(v);
}

/* The clocks while the chain runs: the firmware moves them with the load. */
static void print_clocks(cz_tty_t *tty)
{
    u32 v3d = 0, core = 0;
    cz_spi_cfg_t spi;
    u32 cmd = 0;
    cz_mbox_get_clock_rate_measured(CZ_CLK_V3D, &v3d);
    cz_mbox_get_clock_rate_measured(CZ_CLK_CORE, &core);
    cz_st7789_raw_spi(&spi, &cmd);
    const u32 hz = cz_spi_actual_hz(spi.hz);
    cz_tty_printf(tty, "clocks: V3D %u kHz, core %u kHz (SPI divider made for %u), SPI %u kHz: a frame's pixels take %u us at best\n",
                  v3d / 1000u, core / 1000u, cz_soc_core_clock() / 1000u, hz / 1000u,
                  hz ? (u32)((u64)CZ_LCD_WIDTH * CZ_LCD_HEIGHT * 16u * 1000000u / hz) : 0u);
}

int cz_v3d_dma_loop(cz_tty_t *tty, int seconds, const char *mode)
{
    const bool no_cull = !strcmp(mode, "nocull"), dry = !strcmp(mode, "dry"), dump = !strcmp(mode, "dump");
    const bool bars = !strcmp(mode, "bars"), single_swap = !strcmp(mode, "one");
    const bool swap = !strcmp(mode, "swap") || bars || single_swap;      /* those two test the swap */
    const bool empty = !strcmp(mode, "empty"), overlap = !strcmp(mode, "overlap");
    const bool timed = !strcmp(mode, "time") || empty || overlap;
    if (*mode && !no_cull && !dry && !dump && !swap && !timed) {
        cz_tty_printf(tty, "usage: v3d dmaloop [seconds] [nocull|dry|dump|bars|one|swap|time|empty|overlap]\n");
        return 1;
    }
    if (cz_platform() != CZ_PLATFORM_HW) {
        cz_tty_printf(tty, "dmaloop: real hardware only\n");
        return 1;
    }
    if (seconds <= 0 || seconds > 600)
        seconds = 5;
    const u32 W = CZ_LCD_WIDTH, H = CZ_LCD_HEIGHT, npx = W * H;
    int rc = 1;
    cz_v3d_chain_t *c = NULL;
    u16 *plain = cz_dma_alloc(npx * 2u, 64);        /* a second picture        */
    u32 cap = 0;
    cz_v3d_gl_vertex_t *vb = cz_v3d_gl_vertex_buffer(&cap);
    if (!plain || !vb || cap < 36u) {
        cz_tty_printf(tty, "dmaloop: %s\n", plain ? "no V3D" : "no DMA memory");
        goto done;
    }
    cz_v3d_gl_draw_t d;
    memset(&d, 0, sizeof(d));
    d.count = cube_mesh(vb);
    d.mode = CZ_V3D_PRIM_TRIANGLES;
    d.lit = true;
    d.depth_test = true;
    d.cull_back = !no_cull;
    d.light[0] = 0.35f; d.light[1] = -0.45f; d.light[2] = -0.82f;
    for (int i = 0; i < 3; i++) {
        d.amb[i] = 0.22f;
        d.diff[i] = 0.85f;
    }
    d.vp[2] = (float)W;
    d.vp[3] = (float)H;
    pose(&d, 0, empty);
    const u16 clear = 0x0861u;
    if (bars) {
        static const u16 bc[8] = { 0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000 };
        for (u32 i = 0; i < npx; i++)
            plain[i] = bc[i % W * 8u / W];
    } else if (!swap) {
        /* the same frame in plain RGB565, to check the panel-order one */
        cz_v3d_frame_t fr;
        memset(&fr, 0, sizeof(fr));
        fr.w = (int)W;
        fr.h = (int)H;
        fr.out_rgb565 = plain;
        fr.clear_rgb565 = clear;
        fr.draws = &d;
        fr.num_draws = 1;
        const int e = cz_v3d_submit_frame(&fr, NULL);
        if (e < 0) {
            cz_tty_printf(tty, "dmaloop: first frame failed (%d, %s)\n", e, cz_v3d_last_stage());
            goto done;
        }
    }
    const v3d_chain_test_t test = { .swap = swap, .single = single_swap, .swap_src = bars ? plain : NULL,
                                    .time = timed, .overlap = overlap };
    const cz_v3d_chain_cfg_t cfg = { .draws = &d, .num_draws = 1, .clear_rgb565 = clear, .rows = POSES };
    const int e = v3d_chain_open(&cfg, &test, &c);
    if (e < 0) {
        cz_tty_printf(tty, "dmaloop: cannot open the chain (%d%s)\n", e,
                      e == -CZ_EAGAIN ? ", the panel is off" : e == -CZ_EBUSY ? ", busy" : "");
        goto done;
    }
    const u16 *out = cz_v3d_chain_output(c);
    u32 po_exact = 0, po_near = 0;
    for (u32 i = 0; !swap && i < npx; i++) {
        /* the plain store dithers and the panel one does not: equal, or one
         * step apart in each channel */
        const u16 a = plain[i], b = (u16)((out[i] >> 8) | (out[i] << 8));
        const int dr = (int)(a >> 11) - (int)(b >> 11);
        const int dg = (int)((a >> 5) & 63u) - (int)((b >> 5) & 63u);
        const int db = (int)(a & 31u) - (int)(b & 31u);
        if (dump && a != b && (i % 997u) == 0u)
            cz_tty_printf(tty, "px %u: plain %04x panel %04x\n", i, a, out[i]);
        if (a == b) po_exact++;
        else if (dr >= -1 && dr <= 1 && dg >= -1 && dg <= 1 && db >= -1 && db <= 1) po_near++;
    }
    for (u32 k = 0; k < POSES; k++) {
        pose(&d, k, empty);
        cz_v3d_chain_set(c, k, &d);
    }
    cz_v3d_chain_info_t in;
    cz_v3d_chain_info(c, &in);
    cz_tty_printf(tty, "dmaloop: %u control blocks (+%u side), %u branches, channels %d/%d, "
                  "%d s; the CPU now sleeps\n", in.blocks, in.side_blocks, in.branches, in.dma, in.dma_rx, seconds);
    cz_tty_printf(tty, swap ? "the bytes are swapped by DMA\n" : "the V3D writes panel byte order: no swap\n");

    cz_sched_stats_t s0, s1;
    cz_sched_stats(&s0);
    const u64 t0 = cz_time_us();
    if (!dry && cz_v3d_chain_start(c) < 0) {
        cz_tty_printf(tty, "dmaloop: no PWM clock\n");
        goto done;
    }
    /* the frame counter is a byte: 2 s are at most 255 frames up to 127 fps */
    bool stalled = false;
    for (int left = seconds; left > 0 && !stalled; left -= 2) {
        cz_sleep_ms((u32)CZ_MIN(left, 2) * 1000u);
        stalled = !dry && cz_v3d_chain_check(c) < 0;
    }
    if (timed)
        print_clocks(tty);
    cz_v3d_chain_info(c, &in);
    const u64 t1 = cz_time_us();
    cz_sched_stats(&s1);
    int at = -1;
    const char *where = v3d_chain_where(c, &at);
    const int stop = cz_v3d_chain_stop(c);
    const double secs = (double)(t1 - t0) / 1e6;
    cz_tty_printf(tty, "frames %u in %.2f s = %.1f fps; at stop: cb %d (%s), stop %s%s, BFC %u RFC %u\n",
                  in.frames, secs, in.frames / secs, at, where, stop == 0 ? "clean" : "forced",
                  stalled ? " after a stall" : "", cz_v3d_hw_read(0x134u), cz_v3d_hw_read(0x138u));
    cz_tty_printf(tty, "CPU while it ran: idle %.1f%%, %llu IRQs (%llu timer), %llu thread switches\n",
                  100.0 * (double)(s1.idle_us - s0.idle_us) / (double)(t1 - t0),
                  (unsigned long long)(s1.irqs - s0.irqs),
                  (unsigned long long)(s1.timer_irqs - s0.timer_irqs),
                  (unsigned long long)(s1.ctx_switches - s0.ctx_switches));
    if (timed)
        print_times(tty, c, overlap);
    /* the last frame: drawn, and swapped right? */
    const u32 lit = cz_v3d_count_pixels(out, (int)W, (int)H, swap ? clear : (u16)(clear << 8 | clear >> 8));
    cz_tty_printf(tty, "last frame: %u of %u pixels are the cube%s\n", lit, npx, dry ? " (dry run)" : "");
    if (swap) {
        const u8 *stg = v3d_chain_swapped(c);
        const u16 *src = bars ? plain : out;
        u32 bad = 0;
        for (u32 i = 0; i < npx; i++)
            if (stg[2 * i] != (u8)(src[i] >> 8) || stg[2 * i + 1] != (u8)src[i])
                bad++;
        cz_tty_printf(tty, "%u swapped pixels wrong%s\n", bad, dry ? " (dry run)" : "");
    } else {
        cz_tty_printf(tty, "panel order vs plain RGB565, first frame: %u equal, %u one step off "
                      "(dither), %u wrong\n", po_exact, po_near, npx - po_exact - po_near);
    }
    cz_tty_printf(tty, "pixels: corner 0x%04x, centre 0x%04x\n", out[0], out[(H / 2) * W + W / 2]);
    if (dump)                                   /* every 4th pixel, as hex rows */
        for (u32 y = 0; y < H; y += 4) {
            cz_tty_printf(tty, "D");
            for (u32 x = 0; x < W; x += 4)
                cz_tty_printf(tty, "%04x", out[y * W + x]);
            cz_tty_printf(tty, "\n");
        }
    rc = stop < 0 || stalled;

done:
    cz_v3d_chain_close(c);
    if (plain) cz_dma_free(plain);
    return rc;
}
