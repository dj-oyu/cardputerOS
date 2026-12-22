/* `v3d dmaloop`: the V3D renders and the LCD shows frames with no CPU in the
 * loop.  One DMA channel runs a ring of control blocks that does, per frame:
 *
 *   clear BFC/RFC, flush the V3D caches, hand over the overflow pool,
 *   start binning, wait for BFC, start rendering, wait for RFC,
 *   copy the next frame's uniforms from a table (index = frame counter),
 *   count the frame, send RAMWR (DC low) and the frame (DC high) through
 *   SPI, waiting for SPI DONE after each part, then go round again unless
 *   told to stop.
 *
 * The V3D writes the frame in the panel's byte order (frame.panel_order),
 * so it goes to SPI as it is.  `swap` renders ordinary RGB565 instead and
 * has a third channel swap the bytes (2D DMA, one byte per row) into a
 * staging buffer, overlapped with SPI in NPARTS parts.
 *
 * A second channel drains the SPI RX FIFO for ever (SPI stops clocking when
 * it is full).  The waits are branches: a control block copies a status
 * byte into byte 1 of the next block's source address, so it reads row
 * <byte> of a 64 KiB table whose entries are control-block addresses
 * ("go on" or "wait"); the wait block is one word into the PWM FIFO, paced
 * by DREQ 5, then back to the read.  Counting uses a 256-byte table of
 * v + 1 the same way (byte 0 patched).  Measured building blocks: `v3d
 * dmaprobe 1..6`; notes in docs/modules/v3d-tinygl.md.                   */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/tty.h>
#include <cz/v3d.h>
#include <cz/mmio.h>
#include <cz/display_lcd.h>
#include <math.h>
#include <string.h>

/* ---- registers (bus addresses) ------------------------------------------- */
#define V3D_R(off)    CZ_PERIPH_BUS(0x00C00000u + (off))
#define V3D_L2CACTL   0x020u
#define V3D_SLCACTL   0x024u
#define V3D_CT0EA     0x108u
#define V3D_CT1EA     0x10cu
#define V3D_CT0CA     0x110u
#define V3D_CT1CA     0x114u
#define V3D_BFC       0x134u
#define V3D_RFC       0x138u
#define V3D_BPOA      0x308u
#define V3D_BPOS      0x30cu
#define SPI_R(off)    CZ_PERIPH_BUS(0x00204000u + (off))
#define SPI_CS_       0x00u
#define SPI_FIFO_     0x04u
#define SPI_CLK_      0x08u
#define SPI_DLEN_     0x0Cu
#define SPI_CLEAR     (3u << 4)
#define SPI_TA        (1u << 7)
#define SPI_DMAEN     (1u << 8)
#define SPI_ADCS      (1u << 11)
#define GPSET0        CZ_PERIPH_BUS(0x0020001Cu)
#define GPCLR0        CZ_PERIPH_BUS(0x00200028u)
#define PWM_OFF       0x0020C000u
#define PWM_FIF1_BUS  CZ_PERIPH_BUS(PWM_OFF + 0x18u)

/* ---- the PWM FIFO as a DMA pacer --------------------------------------------- */
static void pwm_wr(u32 off, u32 v) { mmio_write32(CZ_PERIPH_BASE + PWM_OFF + off, v); cz_delay_us(10); }

/* Channel 1 eats one FIFO word every 1/hz s (no pin is switched to PWM).
 * The block raises a bus error when its registers are written back to back,
 * hence the pauses in pwm_wr. */
static int v3d_pwm_pacer_on(u32 hz)
{
    u32 got = 0;
    if (!hz || cz_clk_set(CZ_CM_PWM, 1000000u, &got) < 0 || got < hz)
        return -CZ_EIO;
    pwm_wr(0x00, 0);
    pwm_wr(0x04, ~0u);
    pwm_wr(0x10, got / hz);                          /* RNG1                  */
    pwm_wr(0x08, (1u << 31) | (7u << 8) | 1u);      /* DMAC: DREQ below 1    */
    pwm_wr(0x00, 1u << 6);                           /* clear the FIFO        */
    pwm_wr(0x00, (1u << 5) | 1u);                    /* use the FIFO, enable  */
    return 0;
}

static void v3d_pwm_pacer_off(void)
{
    pwm_wr(0x00, 0);
    pwm_wr(0x08, 0);
    cz_clk_stop(CZ_CM_PWM);
}

/* ---- building the ring ------------------------------------------------------ */
#define MAX_CB     256u
#define MAX_K      192u
#define MAX_BR     32u
#define NPARTS     8u               /* swap / SPI pieces of a frame */
#define PACE_HZ    20000u           /* a waiting branch looks again every 50 us */
#define NFRAMES    256u
#define CMD_RAMWR  0x2C000000u      /* NOP NOP NOP RAMWR: the FIFO sends byte 0 first */

enum { COND_GE1, COND_BIT0, COND_EQ1 };
#define COND_GE(n) (0x100u | (n))   /* v >= n */

typedef struct {
    u32 col, cond;
    u16 c_idx;                      /* the block whose next the table sets   */
    u16 yes, no;                    /* targets (cb index)                    */
} branch_t;

typedef struct {
    cz_dma_cb_t *cb;
    bool  link[MAX_CB];             /* next = the following block            */
    u32   n, side;                  /* main ring grows up, side blocks down  */
    u32  *k;                        /* constant words                        */
    u32   nk;
    u8   *tab;                      /* 64 KiB, 64 KiB aligned: branch rows   */
    branch_t br[MAX_BR];
    u32   nbr;
    bool  full;
} ring_t;

static u32 bus(const void *p) { return CZ_PHYS_TO_BUS(p); }

static u16 cb_add(ring_t *r, u32 ti, u32 src, u32 dst, u32 len)
{
    if (r->n >= r->side) {
        r->full = true;
        return 0;
    }
    const u16 i = (u16)r->n++;
    cz_dma_cb_setup(&r->cb[i], ti | CZ_DMA_TI_WAIT_RESP, src, dst, len, NULL);
    r->link[i] = true;
    return i;
}

static u16 cb_side(ring_t *r, u32 ti, u32 src, u32 dst, u32 len, const cz_dma_cb_t *next)
{
    if (r->side <= r->n + 1u) {
        r->full = true;
        return 0;
    }
    const u16 i = (u16)--r->side;
    cz_dma_cb_setup(&r->cb[i], ti | CZ_DMA_TI_WAIT_RESP, src, dst, len, next);
    return i;
}

static u32 konst(ring_t *r, u32 v)
{
    if (r->nk >= MAX_K) {
        r->full = true;
        return bus(&r->k[0]);
    }
    r->k[r->nk] = v;
    return bus(&r->k[r->nk++]);
}

static void wr(ring_t *r, u32 reg_bus, u32 v) { cb_add(r, 0, konst(r, v), reg_bus, 4); }

/* Read a 32-bit register (or RAM word) into a scratch word, take byte `b`
 * of it as a table row, and jump.  `wait` true: "no" is a paced retry of
 * this same read; else yes/no are given (cb indices, no == 0xFFFF = the
 * following block). */
static void branch(ring_t *r, u32 src_bus, u32 b, u32 cond, bool wait, u16 yes, u16 no)
{
    if (r->nbr >= MAX_BR) {
        r->full = true;
        return;
    }
    branch_t *br = &r->br[r->nbr];
    br->col = r->nbr++;
    br->cond = cond;
    const u32 scratch = konst(r, 0);
    const u16 a0 = cb_add(r, 0, src_bus, scratch, 4);
    const u16 a = cb_add(r, 0, scratch + b, 0, 1);
    const u16 bb = cb_add(r, 0, bus(r->tab) + br->col * 4u, 0, 4);
    const u16 c = cb_add(r, 0, konst(r, 0), konst(r, 0), 4);
    r->cb[a].dest_ad = bus(&r->cb[bb].source_ad) + 1u;
    r->cb[bb].dest_ad = bus(&r->cb[c].nextconbk);
    r->link[c] = false;
    br->c_idx = c;
    if (wait) {
        br->yes = 0xFFFFu;          /* the block after c */
        br->no = cb_side(r, CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_PWM),
                         konst(r, 0), PWM_FIF1_BUS, 4, &r->cb[a0]);
    } else {
        br->yes = yes;
        br->no = no;
    }
}

static bool cond_true(u32 cond, u32 v)
{
    if (cond & 0x100u)
        return v >= (cond & 0xFFu);
    return cond == COND_GE1 ? v >= 1u : cond == COND_BIT0 ? (v & 1u) != 0u : v == 1u;
}

static void ring_finish(ring_t *r)
{
    for (u32 i = 0; i + 1u < r->n; i++)
        if (r->link[i])
            r->cb[i].nextconbk = bus(&r->cb[i + 1u]);
    for (u32 j = 0; j < r->nbr; j++) {
        const branch_t *br = &r->br[j];
        const u16 yes = br->yes == 0xFFFFu ? (u16)(br->c_idx + 1u) : br->yes;
        const u16 no = br->no == 0xFFFFu ? (u16)(br->c_idx + 1u) : br->no;
        const u32 ty = bus(&r->cb[yes]), tn = bus(&r->cb[no]);
        for (u32 v = 0; v < 256u; v++) {
            const u32 t = cond_true(br->cond, v) ? ty : tn;
            memcpy(&r->tab[v * 256u + br->col * 4u], &t, 4);
        }
    }
}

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
    const float a = (float)frame * (6.2831853f / (float)NFRAMES);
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
int cz_v3d_dma_loop(cz_tty_t *tty, int seconds, bool no_cull, bool dry, bool dump, bool bars,
                    bool single_swap, bool swap)
{
    swap = swap || bars || single_swap;             /* those two test the swap */
    if (cz_platform() != CZ_PLATFORM_HW) {
        cz_tty_printf(tty, "dmaloop: real hardware only\n");
        return 1;
    }
    if (seconds <= 0 || seconds > 600)
        seconds = 5;
    const u32 W = CZ_LCD_WIDTH, H = CZ_LCD_HEIGHT, npx = W * H;
    int rc = 1, tch = -1, rch = -1, sch = -1, sch2 = -1;
    bool raw = false, lease = false, pacer = false;
    u16 *bars_buf = NULL;
    ring_t R;
    memset(&R, 0, sizeof(R));
    R.side = MAX_CB;
    u16 *out = cz_dma_alloc(npx * 2u, 64);
    u8 *stg = cz_dma_alloc(npx * 2u, 64);
    u8 *utab = cz_dma_alloc(NFRAMES * 256u, 65536u);
    u8 *inc = cz_dma_alloc(256u, 256u);
    R.cb = cz_dma_alloc(MAX_CB * sizeof(cz_dma_cb_t), 32);
    R.k = cz_dma_alloc(MAX_K * 4u, 32);
    R.tab = cz_dma_alloc(65536u, 65536u);
    u32 *rx_sink = cz_dma_alloc(64, 32);
    if (!out || !stg || !utab || !inc || !R.cb || !R.k || !R.tab || !rx_sink) {
        cz_tty_printf(tty, "dmaloop: no DMA memory\n");
        goto done;
    }

    /* 1. one ordinary frame builds the control lists and records */
    u32 cap = 0;
    cz_v3d_gl_vertex_t *vb = cz_v3d_gl_vertex_buffer(&cap);
    if (!vb || cap < 36u) {
        cz_tty_printf(tty, "dmaloop: no V3D\n");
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
    for (int c = 0; c < 3; c++) {
        d.amb[c] = 0.22f;
        d.diff[c] = 0.85f;
    }
    d.vp[2] = (float)W;
    d.vp[3] = (float)H;
    cube_pose(&d, 0);
    cz_v3d_frame_t fr;
    memset(&fr, 0, sizeof(fr));
    fr.w = (int)W;
    fr.h = (int)H;
    fr.out_rgb565 = out;
    fr.clear_rgb565 = 0x0861u;
    fr.draws = &d;
    fr.num_draws = 1;
    cz_v3d_stats_t st;
    /* panel order: first the same frame in plain RGB565 (into stg), to check
     * the panel-order frame against it */
    u32 po_exact = 0, po_near = 0;
    if (!swap) {
        fr.out_rgb565 = (u16 *)stg;
        if ((rc = cz_v3d_submit_frame(&fr, &st)) < 0) {
            cz_tty_printf(tty, "dmaloop: first frame failed (%d, %s)\n", rc, cz_v3d_last_stage());
            rc = 1;
            goto done;
        }
        fr.out_rgb565 = out;
        fr.panel_order = true;
    }
    if ((rc = cz_v3d_submit_frame(&fr, &st)) < 0) {
        cz_tty_printf(tty, "dmaloop: first frame failed (%d, %s)\n", rc, cz_v3d_last_stage());
        rc = 1;
        goto done;
    }
    rc = 1;
    if (!swap) {
        /* the plain store dithers and the panel one does not: equal, or one
         * step apart in each channel */
        const u16 *pl = (const u16 *)stg;
        for (u32 i = 0; i < npx; i++) {
            const u16 a = pl[i], b = (u16)((out[i] >> 8) | (out[i] << 8));
            const int dr = (int)(a >> 11) - (int)(b >> 11);
            const int dg = (int)((a >> 5) & 63u) - (int)((b >> 5) & 63u);
            const int db = (int)(a & 31u) - (int)(b & 31u);
            if (dump && a != b && (i % 997u) == 0u)
                cz_tty_printf(tty, "px %u: plain %04x panel %04x\n", i, a, out[i]);
            if (a == b) po_exact++;
            else if (dr >= -1 && dr <= 1 && dg >= -1 && dg <= 1 && db >= -1 && db <= 1) po_near++;
        }
    }
    cz_v3d_replay_t rp;
    if (cz_v3d_replay_info(&rp) < 0 || !rp.unif) {
        cz_tty_printf(tty, "dmaloop: no replay info\n");
        goto done;
    }
    /* 2. the uniform table: one 256-byte row per pose */
    u32 nu = 0;
    for (u32 k = 0; k < NFRAMES; k++) {
        cube_pose(&d, k);
        u32 u[64];
        nu = cz_v3d_gl_build_uniforms(&d, u);
        memcpy(utab + k * 256u, u, nu * 4u);
    }
    for (u32 v = 0; v < 256u; v++)
        inc[v] = (u8)(v + 1u);
    volatile u8 *ctl = (volatile u8 *)rx_sink + 32;   /* [0] frame counter, [1] stop */
    ctl[0] = 0;
    ctl[1] = 0;

    /* 3. the LCD and SPI */
    cz_spi_cfg_t scfg;
    u32 cmd_hz = 0;
    cz_st7789_raw_spi(&scfg, &cmd_hz);
    if (cz_st7789_raw_begin() < 0) {
        cz_tty_printf(tty, "dmaloop: the panel is off\n");
        goto done;
    }
    raw = true;
    cz_spi_lease_t ls;
    if (cz_spi_lease(&scfg, cmd_hz, &ls) < 0) {
        cz_tty_printf(tty, "dmaloop: SPI busy\n");
        goto done;
    }
    lease = true;

    /* 4. channels: T runs the ring, S swaps bytes (2D: a full channel), R drains RX */
    {
        int lite[8], nl = 0;
        for (;;) {
            const int c = cz_dma_channel_alloc();
            if (c < 0 || !cz_dma_is_lite(c) || nl == 8) {
                sch = c;
                break;
            }
            lite[nl++] = c;
        }
        sch2 = cz_dma_channel_alloc();          /* a second swap channel if full */
        if (sch2 >= 0 && cz_dma_is_lite(sch2)) {
            if (nl < 8) lite[nl++] = sch2; else cz_dma_channel_free(sch2);
            sch2 = -1;
        }
        if (nl > 0) { tch = lite[0]; nl--; } else tch = cz_dma_channel_alloc();
        if (nl > 0) { rch = lite[1]; nl--; } else rch = cz_dma_channel_alloc();
        for (int i = 2; i < 2 + nl; i++)
            cz_dma_channel_free(lite[i]);
        if (!swap) {                                /* no swap, no third channel */
            if (sch >= 0) cz_dma_channel_free(sch);
            if (sch2 >= 0) cz_dma_channel_free(sch2);
            sch = sch2 = -1;
        }
        if (tch < 0 || rch < 0 || (swap && (sch < 0 || cz_dma_is_lite(sch)))) {
            cz_tty_printf(tty, "dmaloop: no DMA channels\n");
            goto done;
        }
    }
    const u32 s_cs = swap ? CZ_PERIPH_BUS(0x7000u + (u32)sch * 0x100u) : 0u;
    const bool two = sch2 >= 0 && !single_swap;     /* low bytes on S, high on S2 */
    const u32 s2_cs = two ? CZ_PERIPH_BUS(0x7000u + (u32)sch2 * 0x100u) : 0u;

    /* 5. the ring */
    const u32 frame0 = R.n;
    wr(&R, V3D_R(V3D_BFC), 1u);
    wr(&R, V3D_R(V3D_RFC), 1u);
    wr(&R, V3D_R(V3D_L2CACTL), 5u);                /* L2CCLR | L2CENA */
    wr(&R, V3D_R(V3D_SLCACTL), 0x0f0f0f0fu);
    wr(&R, V3D_R(V3D_BPOA), rp.binpool);
    wr(&R, V3D_R(V3D_BPOS), rp.binpool_bytes);
    wr(&R, V3D_R(V3D_CT0CA), rp.bcl);
    wr(&R, V3D_R(V3D_CT0EA), rp.bcl_end);
    branch(&R, V3D_R(V3D_BFC), 0, COND_GE1, true, 0, 0);
    const u32 bin_wait = R.nbr - 1u;
    wr(&R, V3D_R(V3D_L2CACTL), 5u);
    wr(&R, V3D_R(V3D_SLCACTL), 0x0f0f0f0fu);
    wr(&R, V3D_R(V3D_CT1CA), rp.rcl);
    wr(&R, V3D_R(V3D_CT1EA), rp.rcl_end);
    branch(&R, V3D_R(V3D_RFC), 0, COND_GE1, true, 0, 0);
    const u32 render_wait = R.nbr - 1u;
    /* next pose: utab[counter] -> uniforms, then counter = inc[counter] */
    {
        const u16 sel = cb_add(&R, 0, bus((const void *)&ctl[0]), 0, 1);
        const u16 cp = cb_add(&R, CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_INC, bus(utab),
                              bus(rp.unif), nu * 4u);
        R.cb[sel].dest_ad = bus(&R.cb[cp].source_ad) + 1u;
        const u16 sel2 = cb_add(&R, 0, bus((const void *)&ctl[0]), 0, 1);
        const u16 ic = cb_add(&R, 0, bus(inc), bus((const void *)&ctl[0]), 1);
        R.cb[sel2].dest_ad = bus(&R.cb[ic].source_ad);
    }
    /* byte swap out -> stg on channel S, NPARTS parts of (low, high) one-byte
     * 2D rows, each part then writing its number to ctl[2]; T sends part p
     * as soon as ctl[2] >= p + 1, so the swap and the SPI transfer overlap.
     * `bars` swaps a fixed colour-bar image instead (the `lcd test` bars),
     * to compare the panel's colours with the normal driver's. */
    u16 *src16 = out;
    if (bars) {
        static const u16 bc[8] = { 0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000 };
        src16 = cz_dma_alloc(npx * 2u, 64);
        if (!src16) {
            cz_tty_printf(tty, "dmaloop: no DMA memory\n");
            goto done;
        }
        for (u32 y = 0; y < H; y++)
            for (u32 x = 0; x < W; x++)
                src16[y * W + x] = bc[x * 8u / W];
        bars_buf = src16;
    }
    volatile u8 *progress = &ctl[2], *progress2 = &ctl[3];
    u32 s_first_k = 0, s2_first_k = 0;
    if (swap) {
        cb_add(&R, 0, konst(&R, 0), bus((const void *)progress), 2);   /* both */
        wr(&R, s_cs, 6u);                                     /* clear END / INT */
        s_first_k = R.nk;
        wr(&R, s_cs + 4u, 0u);                                /* CONBLK_AD, set below */
        wr(&R, s_cs, 1u | (8u << 16) | (15u << 20) | (1u << 28) | (1u << 29));   /* ACTIVE */
    }
    if (two) {
        wr(&R, s2_cs, 6u);
        s2_first_k = R.nk;
        wr(&R, s2_cs + 4u, 0u);
        wr(&R, s2_cs, 1u | (8u << 16) | (15u << 20) | (1u << 28) | (1u << 29));
    }
    /* RAMWR with DC low, while S swaps */
    wr(&R, SPI_R(SPI_CS_), ls.cs_base | SPI_CLEAR);
    wr(&R, SPI_R(SPI_CLK_), ls.cdiv_cmd);
    wr(&R, GPCLR0, 1u << CZ_LCD_GPIO_DC);
    wr(&R, SPI_R(SPI_DLEN_), 4u);
    wr(&R, SPI_R(SPI_CS_), ls.cs_base | SPI_CLEAR | SPI_DMAEN | SPI_ADCS | SPI_TA);
    cb_add(&R, CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_TX), konst(&R, CMD_RAMWR),
           SPI_R(SPI_FIFO_), 4);
    branch(&R, SPI_R(SPI_CS_), 2, COND_BIT0, true, 0, 0);     /* CS.DONE */
    const u32 cmd_wait = R.nbr - 1u;
    wr(&R, GPSET0, 1u << CZ_LCD_GPIO_DC);
    wr(&R, SPI_R(SPI_CLK_), ls.cdiv_data);
    /* the pixels, one SPI transfer per part (DLEN is 16 bits: at least 2) */
    const u32 nparts = swap ? NPARTS : 2u;
    const u32 part_px = npx / nparts, part_bytes = part_px * 2u;
    const u8 *spi_src = swap ? stg : (const u8 *)out;
    for (u32 h = 0; h < nparts; h++) {
        if (swap)
            branch(&R, bus((const void *)ctl), 2, COND_GE(h + 1u), true, 0, 0);
        if (two)
            branch(&R, bus((const void *)ctl), 3, COND_GE(h + 1u), true, 0, 0);
        wr(&R, SPI_R(SPI_CS_), ls.cs_base | SPI_CLEAR);
        wr(&R, SPI_R(SPI_DLEN_), part_bytes);
        wr(&R, SPI_R(SPI_CS_), ls.cs_base | SPI_CLEAR | SPI_DMAEN | SPI_ADCS | SPI_TA);
        cb_add(&R, CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_TX),
               bus(spi_src + h * part_bytes), SPI_R(SPI_FIFO_), part_bytes);
        branch(&R, SPI_R(SPI_CS_), 2, COND_BIT0, true, 0, 0);
    }
    const u32 px_wait = R.nbr - 1u;
    /* stop? */
    const u16 end = cb_side(&R, CZ_DMA_TI_INTEN, konst(&R, 0x600DF00Du), konst(&R, 0), 4, NULL);
    branch(&R, bus((const void *)ctl), 1, COND_EQ1, false, end, (u16)frame0);
    /* channel S: the swap, ending after the last part */
    u32 s_first = 0, s2_first = 0;
    for (u32 ch2 = 0; ch2 < (!swap ? 0u : two ? 2u : 1u); ch2++) {
    if (ch2 == 0) s_first = R.n; else s2_first = R.n;
    for (u32 part = 0; part < NPARTS; part++) {
        for (u32 half = two ? ch2 : 0u; half < (two ? ch2 + 1u : 2u); half++) {
            const u16 i = cb_add(&R, CZ_DMA_TI_TDMODE | CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_INC,
                                 bus((const u8 *)src16 + part * part_bytes + half),
                                 bus(stg + part * part_bytes + (1u - half)),
                                 ((part_px - 1u) << 16) | 1u);   /* YLENGTH n = n + 1 rows */
            R.cb[i].stride = (1u << 16) | 1u;
        }
        cb_add(&R, 0, konst(&R, part + 1u), bus((const void *)(ch2 ? progress2 : progress)), 1);
    }
    R.link[R.n - 1u] = false;                                 /* S stops here */
    }
    if (swap)
        R.k[s_first_k] = bus(&R.cb[s_first]);
    if (two)
        R.k[s2_first_k] = bus(&R.cb[s2_first]);
    /* RX drain, its own channel, for ever */
    cz_dma_cb_t *rxcb = &R.cb[cb_side(&R, CZ_DMA_TI_SRC_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_RX) |
                                      CZ_DMA_TI_DEST_IGNORE, SPI_R(SPI_FIFO_), bus(rx_sink), 65532u, NULL)];
    rxcb->nextconbk = bus(rxcb);
    if (R.full) {
        cz_tty_printf(tty, "dmaloop: ring too small\n");
        goto done;
    }
    ring_finish(&R);

    if (v3d_pwm_pacer_on(PACE_HZ) < 0) {
        cz_tty_printf(tty, "dmaloop: no PWM clock\n");
        goto done;
    }
    pacer = true;
    cz_tty_printf(tty, "dmaloop: %u control blocks (+%u side), %u branches, channels %d/%d, "
                  "%d s; the CPU now sleeps\n", R.n, MAX_CB - R.side, R.nbr, tch, rch, seconds);
    if (swap)
        cz_tty_printf(tty, "swap on channel %d%s, %u parts\n", sch, two ? " and a second one" : " only", NPARTS);
    else
        cz_tty_printf(tty, "the V3D writes panel byte order: no swap, SPI in %u parts\n", nparts);

    /* 5. run */
    cz_sched_stats_t s0, s1;
    cz_sched_stats(&s0);
    const u64 t0 = cz_time_us();
    if (!dry) {
        cz_dma_start(rch, rxcb);
        cz_dma_start(tch, &R.cb[frame0]);
    }
    cz_sleep_ms((u32)seconds * 1000u);
    const u8 frames_mod = ctl[0];
    const u64 t1 = cz_time_us();
    cz_sched_stats(&s1);
    const u32 at = cz_dma_current_cb(tch);
    ctl[1] = 1;
    const int wr_ = dry ? 0 : cz_dma_wait(tch, 500);
    if (wr_ < 0)
        cz_dma_stop(tch);
    cz_dma_stop(rch);
    if (sch >= 0) cz_dma_stop(sch);
    if (sch2 >= 0) cz_dma_stop(sch2);
    const u32 vbfc = cz_v3d_hw_read(V3D_BFC), vrfc = cz_v3d_hw_read(V3D_RFC);

    /* where it stood if it stalled */
    int at_i = -1;
    for (u32 i = 0; i < MAX_CB; i++)
        if (bus(&R.cb[i]) == (at & ~0x1Fu)) {
            at_i = (int)i;
            break;
        }
    const char *where = "running";
    for (u32 j = 0; j < R.nbr; j++) {
        const u32 c = R.br[j].c_idx;
        if (at_i >= 0 && ((u32)at_i + 3u >= c && (u32)at_i <= c)) {
            where = j == bin_wait ? "waiting for binning" : j == render_wait ? "waiting for render" :
                    j == cmd_wait ? "waiting for SPI (RAMWR)" : j >= cmd_wait && j <= px_wait ?
                    "waiting for SPI (pixels)" : "branch";
            break;
        }
    }
    const double secs = (double)(t1 - t0) / 1e6;
    const u64 idle = s1.idle_us - s0.idle_us;
    cz_tty_printf(tty, "frames %u (mod 256) in %.2f s = %.1f fps; at stop: cb %d (%s), "
                  "stop %s, BFC %u RFC %u\n", frames_mod, secs, frames_mod / secs, at_i, where,
                  wr_ == 0 ? "clean" : "forced", vbfc, vrfc);
    cz_tty_printf(tty, "CPU while it ran: idle %.1f%%, %llu IRQs (%llu timer), %llu thread switches\n",
                  100.0 * (double)idle / (double)(t1 - t0),
                  (unsigned long long)(s1.irqs - s0.irqs),
                  (unsigned long long)(s1.timer_irqs - s0.timer_irqs),
                  (unsigned long long)(s1.ctx_switches - s0.ctx_switches));
    /* the last frame: drawn, and swapped right? */
    if (swap) {
        u32 bad = 0;
        for (u32 i = 0; i < npx; i++)
            if (stg[2 * i] != (u8)(src16[i] >> 8) || stg[2 * i + 1] != (u8)src16[i])
                bad++;
        cz_tty_printf(tty, "last frame: %u of %u pixels are the cube, %u swapped bytes wrong%s\n",
                      cz_v3d_count_pixels(out, (int)W, (int)H, 0x0861u), npx, bad, dry ? " (dry run)" : "");
    } else {
        cz_tty_printf(tty, "last frame: %u of %u pixels are the cube%s\n",
                      cz_v3d_count_pixels(out, (int)W, (int)H, 0x6108u), npx, dry ? " (dry run)" : "");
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
    rc = 0;

done:
    if (pacer)
        v3d_pwm_pacer_off();
    if (lease)
        cz_spi_lease_end();
    if (raw)
        cz_st7789_raw_end();
    if (tch >= 0) cz_dma_channel_free(tch);
    if (rch >= 0) cz_dma_channel_free(rch);
    if (sch >= 0) cz_dma_channel_free(sch);
    if (sch2 >= 0) cz_dma_channel_free(sch2);
    if (bars_buf) cz_dma_free(bars_buf);
    if (out) cz_dma_free(out);
    if (stg) cz_dma_free(stg);
    if (utab) cz_dma_free(utab);
    if (inc) cz_dma_free(inc);
    if (R.cb) cz_dma_free(R.cb);
    if (R.k) cz_dma_free(R.k);
    if (R.tab) cz_dma_free(R.tab);
    if (rx_sink) cz_dma_free(rx_sink);
    return rc;
}
