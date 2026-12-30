/* Frames drawn by the V3D and shown on the LCD by DMA alone (cz/v3d_chain.h).
 * One channel runs a ring of control blocks that does, per frame:
 *
 *   clear BFC/RFC, flush the V3D caches, hand over the overflow pool,
 *   start binning, wait for BFC, start rendering, wait for RFC,
 *   copy the next frame's uniforms from the table and count (loop),
 *   send RAMWR (DC low) and the frame (DC high) through SPI, waiting for SPI
 *   DONE after each part, then go round again unless told to stop.
 *
 * A stream begins the round instead by waiting until the CPU has marked the
 * table's row ready, takes the uniforms and gives the row back; that block
 * raises the interrupt a waiting cz_v3d_chain_push() sleeps on.
 *
 * The V3D writes the frame in the panel's byte order (frame.panel_order),
 * so it goes to SPI as it is.  The `swap` test mode renders ordinary RGB565
 * and has a third channel swap the bytes (2D DMA, one byte per row) into a
 * staging buffer, overlapped with SPI in NPARTS parts.  A second channel drains
 * the SPI RX FIFO for ever (SPI stops clocking when it is full). */
#include <cz/kernel.h>
#include <cz/display_lcd.h>
#include <cz/mmio.h>
#include "v3d_chain_priv.h"
#ifdef CZ_V3D_HOST_TEST             /* tests/host/v3d/test_chain.c plays the hardware */
void test_pwm_wr(u32 off, u32 v);
#define chain_dsb()      __sync_synchronize()
#define pwm_reg(off, v)  test_pwm_wr(off, v)
#define chain_hw()       true
#else
#define chain_dsb()      CZ_DSB()
#define pwm_reg(off, v)  mmio_write32(CZ_PERIPH_BASE + PWM_OFF + (off), (v))
#define chain_hw()       (cz_platform() == CZ_PLATFORM_HW)
#endif
#include "v3d_chain_ring.h"

/* ---- the PWM FIFO as a DMA pacer --------------------------------------------- */
static void pwm_wr(u32 off, u32 v) { pwm_reg(off, v); cz_delay_us(10); }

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

/* ---- a chain ---------------------------------------------------------------- */
#define ROW        256u             /* the table goes in steps of 256 bytes    */
#define TABLE      65536u
#define STOP_MS    500

/* Bytes the ring reads and writes (uncached). */
enum { CTL_ROW, CTL_STOP, CTL_PROGRESS, CTL_PROGRESS2, CTL_FRAMES };

struct cz_v3d_chain {
    ring_t  ring;
    bool    stream, swap, two, full_table, overlap;
    u32    *now;                    /* time: this frame's V3D_T_*, or NULL     */
    u8     *log;                    /* 256 rows of them, by CTL_ROW           */
    u32     num_draws, last_words;  /* uniform words of the last draw          */
    u32     stride;                 /* bytes between two draws' uniforms       */
    u32     step, span;             /* a row's and the table's ROWs            */
    u16    *out;
    u8     *stg, *utab, *inc, *inc1, *ready;
    u32    *rx_sink;
    volatile u8 *ctl;
    int     tch, rch, sch, sch2;
    bool    raw, lease, lent, pacer, running, clean;
    cz_dma_cb_t *first, *rxcb;
    u32     bin_wait, render_wait, cmd_wait, px_wait;     /* branch numbers     */
    u32     head;                   /* stream: the next row to write           */
    u8      seen;                   /* CTL_FRAMES or CTL_ROW at the last look  */
    u32     frames, checked_frames;
    u64     checked;
    cz_waitq_t wq;
};

static bool g_open;                 /* one panel, one V3D: one chain           */

static u32 row_steps(u32 num_draws, u32 stride) { return (num_draws * stride + ROW - 1u) / ROW; }

u32 cz_v3d_chain_max_rows(u32 num_draws)
{
    const u32 k = row_steps(num_draws, CZ_V3D_GL_UNIF_BYTES);
    return !num_draws || k > 256u ? 0u : 256u / k;
}

static void fill_row(cz_v3d_chain_t *c, u32 step, const cz_v3d_gl_draw_t *draws)
{
    u32 u[64];
    for (u32 i = 0; i < c->num_draws; i++) {
        const u32 n = cz_v3d_gl_build_uniforms(&draws[i], u);
        memcpy(c->utab + step * ROW + i * c->stride, u, n * 4u);
    }
}

/* T runs the ring, S swaps bytes (2D: a full channel), R drains RX.  Lite
 * channels for T and R when there are any: the full ones are rare. */
static int take_channels(cz_v3d_chain_t *c)
{
    int lite[8], nl = 0;
    for (;;) {
        const int ch = cz_dma_channel_alloc();
        if (ch < 0 || !cz_dma_is_lite(ch) || nl == 8) {
            c->sch = ch;
            break;
        }
        lite[nl++] = ch;
    }
    c->sch2 = cz_dma_channel_alloc();           /* a second swap channel if full */
    if (c->sch2 >= 0 && cz_dma_is_lite(c->sch2)) {
        if (nl < 8) lite[nl++] = c->sch2; else cz_dma_channel_free(c->sch2);
        c->sch2 = -1;
    }
    int used = 0;
    c->tch = used < nl ? lite[used++] : cz_dma_channel_alloc();
    c->rch = used < nl ? lite[used++] : cz_dma_channel_alloc();
    if (c->overlap && c->sch < 0)
        c->sch = used < nl ? lite[used++] : cz_dma_channel_alloc();
    while (used < nl)
        cz_dma_channel_free(lite[used++]);
    if (!c->swap) {                             /* no swap: S (then S2) can serve */
        int *spare[2] = { &c->sch, &c->sch2 };
        for (int i = c->overlap ? 1 : 0; i < 2; i++) {
            if (*spare[i] < 0) continue;
            if (c->tch < 0) c->tch = *spare[i];
            else if (c->rch < 0) c->rch = *spare[i];
            else cz_dma_channel_free(*spare[i]);
            *spare[i] = -1;
        }
    }
    return c->tch < 0 || c->rch < 0 || (c->overlap && c->sch < 0) ||
           (c->swap && (c->sch < 0 || cz_dma_is_lite(c->sch))) ? -CZ_EBUSY : 0;
}

/* counter = table[counter], both single bytes */
static void count(ring_t *r, const volatile u8 *counter, const u8 *table)
{
    const u16 sel = cb_add(r, 0, bus((const void *)counter), 0, 1);
    const u16 ic = cb_add(r, 0, bus(table), bus((const void *)counter), 1);
    r->cb[sel].dest_ad = bus(&r->cb[ic].source_ad);
}

/* utab[row] -> the uniforms the shader records point to */
static void copy_row(cz_v3d_chain_t *c, const cz_v3d_replay_t *rp)
{
    ring_t *r = &c->ring;
    const u16 sel = cb_add(r, 0, bus((const void *)&c->ctl[CTL_ROW]), 0, 1);
    const u16 cp = cb_add(r, CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_INC, bus(c->utab), bus(rp->unif),
                          (c->num_draws - 1u) * c->stride + c->last_words * 4u);
    r->cb[sel].dest_ad = bus(&r->cb[cp].source_ad) + 1u;
}

static void stamp(cz_v3d_chain_t *c, u32 which)
{
    if (c->now)
        cb_add(&c->ring, 0, CZ_PERIPH_BUS(0x3004u), bus(&c->now[which]), 4);     /* CLO */
}

/* One picture to the panel. */
static void send(cz_v3d_chain_t *c, const cz_spi_lease_t *ls)
{
    ring_t *r = &c->ring;
    stamp(c, V3D_T_SEND);
    /* RAMWR with DC low, while S swaps */
    wr(r, SPI_R(SPI_CS_), ls->cs_base | SPI_CLEAR);
    wr(r, SPI_R(SPI_CLK_), ls->cdiv_cmd);
    wr(r, GPCLR0, 1u << CZ_LCD_GPIO_DC);
    wr(r, SPI_R(SPI_DLEN_), 4u);
    wr(r, SPI_R(SPI_CS_), ls->cs_base | SPI_CLEAR | SPI_DMAEN | SPI_ADCS | SPI_TA);
    cb_add(r, CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_TX), konst(r, CMD_RAMWR),
           SPI_R(SPI_FIFO_), 4);
    /* Over when TA goes down (ADCS).  Not CS.DONE: in DMA mode that is up from the
     * first byte on, and DC then rose in the middle of RAMWR: a black panel. */
    branch(r, SPI_R(SPI_CS_), 0, COND_BIT7_CLEAR, true, 0, 0);
    c->cmd_wait = r->nbr - 1u;
    wr(r, GPSET0, 1u << CZ_LCD_GPIO_DC);
    wr(r, SPI_R(SPI_CLK_), ls->cdiv_data);
    /* the pixels, one SPI transfer per part (DLEN is 16 bits: at least 2) */
    const u32 nparts = c->swap ? NPARTS : 2u, part_bytes = CZ_LCD_WIDTH * CZ_LCD_HEIGHT * 2u / nparts;
    const u8 *spi_src = c->stg ? c->stg : (const u8 *)c->out;
    stamp(c, V3D_T_PIXELS);
    for (u32 h = 0; h < nparts; h++) {
        if (c->swap)
            branch(r, bus((const void *)c->ctl), CTL_PROGRESS, COND_GE(h + 1u), true, 0, 0);
        if (c->two)
            branch(r, bus((const void *)c->ctl), CTL_PROGRESS2, COND_GE(h + 1u), true, 0, 0);
        wr(r, SPI_R(SPI_CS_), ls->cs_base | SPI_CLEAR);
        wr(r, SPI_R(SPI_DLEN_), part_bytes);
        wr(r, SPI_R(SPI_CS_), ls->cs_base | SPI_CLEAR | SPI_DMAEN | SPI_ADCS | SPI_TA);
        cb_add(r, CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_TX),
               bus(spi_src + h * part_bytes), SPI_R(SPI_FIFO_), part_bytes);
        branch(r, SPI_R(SPI_CS_), 0, COND_BIT7_CLEAR, true, 0, 0);
    }
    c->px_wait = r->nbr - 1u;
    stamp(c, V3D_T_SENT);
}

static void build(cz_v3d_chain_t *c, const cz_v3d_replay_t *rp, const cz_spi_lease_t *ls,
                  const v3d_chain_test_t *test)
{
    ring_t *r = &c->ring;
    const u32 part_px = CZ_LCD_WIDTH * CZ_LCD_HEIGHT / NPARTS, part_bytes = part_px * 2u;
    const bool swap = c->swap, two = c->two;
    const u32 s_cs = swap ? CZ_PERIPH_BUS(0x7000u + (u32)c->sch * 0x100u) : 0u;
    const u32 s2_cs = two ? CZ_PERIPH_BUS(0x7000u + (u32)c->sch2 * 0x100u) : 0u;
    const u32 frame0 = r->n;
    u32 ready_br = 0;
    if (c->stream) {
        /* ready[row]: 0 wait, 1 take it, more: the end */
        const u16 sel = cb_add(r, 0, bus((const void *)&c->ctl[CTL_ROW]), 0, 1);
        ready_br = r->nbr;
        const u16 look = branch(r, bus(c->ready), 0, COND_READY, true, 0, 0);
        r->cb[look].txfr_len = 1u;
        r->cb[sel].dest_ad = bus(&r->cb[look].source_ad);
        copy_row(c, rp);
        const u16 sel2 = cb_add(r, 0, bus((const void *)&c->ctl[CTL_ROW]), 0, 1);
        const u16 give = cb_add(r, 0, konst(r, 0), bus(c->ready), 1);
        r->cb[sel2].dest_ad = bus(&r->cb[give].dest_ad);
        count(r, &c->ctl[CTL_ROW], c->inc);
        count(r, &c->ctl[CTL_FRAMES], c->inc1);
    }
    stamp(c, V3D_T_START);
    u32 p_first_k = 0;
    if (c->overlap) {                              /* channel P sends meanwhile */
        const u32 p_cs = CZ_PERIPH_BUS(0x7000u + (u32)c->sch * 0x100u);
        cb_add(r, 0, konst(r, 0), bus((const void *)&c->ctl[CTL_PROGRESS]), 1);
        wr(r, p_cs, 6u);
        p_first_k = r->nk;
        wr(r, p_cs + 4u, 0u);                      /* CONBLK_AD, set below     */
        wr(r, p_cs, 1u | (8u << 16) | (15u << 20) | (1u << 28) | (1u << 29));   /* ACTIVE */
    }
    wr(r, V3D_R(V3D_BFC), 1u);
    wr(r, V3D_R(V3D_RFC), 1u);
    wr(r, V3D_R(V3D_L2CACTL), 5u);                 /* L2CCLR | L2CENA */
    wr(r, V3D_R(V3D_SLCACTL), 0x0f0f0f0fu);
    wr(r, V3D_R(V3D_BPOA), rp->binpool);
    wr(r, V3D_R(V3D_BPOS), rp->binpool_bytes);
    wr(r, V3D_R(V3D_CT0CA), rp->bcl);
    wr(r, V3D_R(V3D_CT0EA), rp->bcl_end);
    if (c->stream) {
        /* The interrupt that says a row is free.  The line follows INTEN of the
         * block at work, so a quick block without it takes the interrupt away
         * before the CPU has seen it (on the device nearly every one was
         * lost).  Hence paced blocks, while the V3D bins anyway. */
        for (int i = 0; i < 2; i++)
            cb_add(r, CZ_DMA_TI_INTEN | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_PWM), konst(r, 0), PWM_FIF1_BUS, 4);
    }
    stamp(c, V3D_T_BIN);
    branch(r, V3D_R(V3D_BFC), 0, COND_GE1, true, 0, 0);
    c->bin_wait = r->nbr - 1u;
    stamp(c, V3D_T_BINNED);
    wr(r, V3D_R(V3D_L2CACTL), 5u);
    wr(r, V3D_R(V3D_SLCACTL), 0x0f0f0f0fu);
    wr(r, V3D_R(V3D_CT1CA), rp->rcl);
    wr(r, V3D_R(V3D_CT1EA), rp->rcl_end);
    stamp(c, V3D_T_RENDER);
    branch(r, V3D_R(V3D_RFC), 0, COND_GE1, true, 0, 0);
    c->render_wait = r->nbr - 1u;
    stamp(c, V3D_T_RENDERED);
    if (!c->stream) {
        copy_row(c, rp);
        count(r, &c->ctl[CTL_ROW], c->inc);
        if (!c->full_table)                        /* else the row is the count */
            count(r, &c->ctl[CTL_FRAMES], c->inc1);
    }
    /* byte swap out -> stg on channel S, NPARTS parts of (low, high) one-byte
     * 2D rows, each part then writing its number to ctl[2]; T sends part p
     * as soon as ctl[2] >= p + 1, so the swap and the SPI transfer overlap. */
    u32 s_first_k = 0, s2_first_k = 0;
    if (swap) {
        cb_add(r, 0, konst(r, 0), bus((const void *)&c->ctl[CTL_PROGRESS]), 2);   /* both */
        wr(r, s_cs, 6u);                                      /* clear END / INT */
        s_first_k = r->nk;
        wr(r, s_cs + 4u, 0u);                                 /* CONBLK_AD, set below */
        wr(r, s_cs, 1u | (8u << 16) | (15u << 20) | (1u << 28) | (1u << 29));   /* ACTIVE */
    }
    if (two) {
        wr(r, s2_cs, 6u);
        s2_first_k = r->nk;
        wr(r, s2_cs + 4u, 0u);
        wr(r, s2_cs, 1u | (8u << 16) | (15u << 20) | (1u << 28) | (1u << 29));
    }
    if (c->overlap)
        branch(r, bus((const void *)c->ctl), CTL_PROGRESS, COND_GE1, true, 0, 0);     /* P has sent */
    else
        send(c, ls);
    if (c->now) {
        stamp(c, V3D_T_END);
        const u16 sel = cb_add(r, 0, bus((const void *)&c->ctl[CTL_ROW]), 0, 1);
        const u16 cp = cb_add(r, CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_INC, bus(c->now), bus(c->log), V3D_T_COUNT * 4u);
        r->cb[sel].dest_ad = bus(&r->cb[cp].dest_ad) + 1u;
    }
    const u32 to = konst(r, 0), from = konst(r, 0x600DF00Du);
    const u16 end = cb_side(r, CZ_DMA_TI_INTEN, from, to, 4, NULL);
    if (c->stream) {
        r->br[ready_br].end = end;
        r->br[c->px_wait].yes = (u16)frame0;       /* round again              */
    } else {
        branch(r, bus((const void *)c->ctl), CTL_STOP, COND_EQ1, false, end, (u16)frame0);
    }
    if (c->overlap) {
        r->k[p_first_k] = bus(&r->cb[r->n]);
        send(c, ls);
        cb_add(r, 0, konst(r, 1u), bus((const void *)&c->ctl[CTL_PROGRESS]), 1);
        r->link[r->n - 1u] = false;                /* P stops here */
    }
    /* channel S: the swap, ending after the last part */
    u32 s_first = 0, s2_first = 0;
    const u16 *src16 = test && test->swap_src ? test->swap_src : c->out;
    for (u32 ch2 = 0; ch2 < (!swap ? 0u : two ? 2u : 1u); ch2++) {
        if (ch2 == 0) s_first = r->n; else s2_first = r->n;
        for (u32 part = 0; part < NPARTS; part++) {
            for (u32 half = two ? ch2 : 0u; half < (two ? ch2 + 1u : 2u); half++) {
                const u16 i = cb_add(r, CZ_DMA_TI_TDMODE | CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_INC,
                                     bus((const u8 *)src16 + part * part_bytes + half),
                                     bus(c->stg + part * part_bytes + (1u - half)),
                                     ((part_px - 1u) << 16) | 1u);   /* YLENGTH n = n + 1 rows */
                r->cb[i].stride = (1u << 16) | 1u;
            }
            cb_add(r, 0, konst(r, part + 1u), bus((const void *)&c->ctl[ch2 ? CTL_PROGRESS2 : CTL_PROGRESS]), 1);
        }
        r->link[r->n - 1u] = false;                /* S stops here */
    }
    if (swap)
        r->k[s_first_k] = bus(&r->cb[s_first]);
    if (two)
        r->k[s2_first_k] = bus(&r->cb[s2_first]);
    /* RX drain, its own channel, for ever */
    c->rxcb = &r->cb[cb_side(r, CZ_DMA_TI_SRC_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_RX) |
                                CZ_DMA_TI_DEST_IGNORE, SPI_R(SPI_FIFO_), bus(c->rx_sink), 65532u, NULL)];
    c->rxcb->nextconbk = bus(c->rxcb);
    c->first = &r->cb[frame0];
    ring_finish(r);
}

/* [IRQ] a row is free again, or the ring has ended */
static void row_free(int ch, void *arg) { cz_waitq_wake_all(&((cz_v3d_chain_t *)arg)->wq); }

int cz_v3d_chain_open(const cz_v3d_chain_cfg_t *cfg, cz_v3d_chain_t **out)
{
    return v3d_chain_open(cfg, NULL, out);
}

int v3d_chain_open(const cz_v3d_chain_cfg_t *cfg, const v3d_chain_test_t *test, cz_v3d_chain_t **out)
{
    if (!cfg || !out || !cfg->draws || cfg->rows < (cfg->stream ? 2u : 1u) ||
        cfg->rows > cz_v3d_chain_max_rows(cfg->num_draws) ||
        (test && (test->time || test->overlap) && (cfg->stream || test->swap || cfg->num_draws * CZ_V3D_GL_UNIF_BYTES > ROW)))
        return -CZ_EINVAL;
    *out = NULL;
    if (!chain_hw())
        return -CZ_ENODEV;
    if (g_open)
        return -CZ_EBUSY;
    cz_v3d_chain_t *c = cz_calloc(1, sizeof(*c));
    if (!c)
        return -CZ_ENOMEM;
    g_open = true;
    int rc = -CZ_ENOMEM;
    const u32 bytes = CZ_LCD_WIDTH * CZ_LCD_HEIGHT * 2u;
    c->tch = c->rch = c->sch = c->sch2 = -1;
    c->clean = true;
    c->stream = cfg->stream;
    c->swap = test && test->swap;
    c->overlap = test && test->overlap;
    c->num_draws = cfg->num_draws;
    c->step = row_steps(cfg->num_draws, CZ_V3D_GL_UNIF_BYTES);
    c->span = c->step * cfg->rows;
    c->full_table = !c->stream && c->step == 1u && c->span == 256u;
    cz_waitq_init(&c->wq);
    ring_t *r = &c->ring;
    r->side = MAX_CB;
    c->out = cz_dma_alloc(bytes, 64);
    c->stg = c->swap || c->overlap ? cz_dma_alloc(bytes, 64) : NULL;
    c->utab = cz_dma_alloc(c->span * ROW, TABLE);
    c->inc = cz_dma_alloc(256u, 256u);
    r->cb = cz_dma_alloc(MAX_CB * sizeof(cz_dma_cb_t), 32);
    r->k = cz_dma_alloc(MAX_K * 4u, 32);
    r->tab = cz_dma_alloc(TABLE, TABLE);
    c->rx_sink = cz_dma_alloc(64, 32);
    c->inc1 = cz_dma_alloc(256u, 256u);
    c->ready = cz_dma_alloc(256u, 256u);
    if (!c->out || ((c->swap || c->overlap) && !c->stg) || !c->utab || !c->inc || !r->cb || !r->k || !r->tab ||
        !c->rx_sink || !c->inc1 || !c->ready)
        goto fail;

    if (test && test->time) {
        c->now = cz_dma_alloc(V3D_T_COUNT * 4u, 32);
        c->log = cz_dma_alloc(TABLE, TABLE);
        if (!c->now || !c->log)
            goto fail;
    }

    /* one ordinary frame builds the control lists and records */
    cz_v3d_frame_t fr;
    memset(&fr, 0, sizeof(fr));
    fr.w = CZ_LCD_WIDTH;
    fr.h = CZ_LCD_HEIGHT;
    fr.out_rgb565 = c->out;
    fr.clear_rgb565 = cfg->clear_rgb565;
    fr.draws = cfg->draws;
    fr.num_draws = cfg->num_draws;
    fr.panel_order = !c->swap;
    cz_v3d_stats_t st;
    cz_v3d_replay_t rp;
    cz_v3d_lock();                      /* no other frame before the lists are ours */
    if ((rc = cz_v3d_submit_frame(&fr, &st)) >= 0 && (rc = cz_v3d_lend(true)) >= 0) {
        c->lent = true;
        rc = cz_v3d_replay_info(&rp);
    }
    cz_v3d_unlock();
    if (rc < 0)
        goto fail;
    if (!rp.unif || rp.unif_words * 4u != CZ_V3D_GL_UNIF_BYTES) {
        rc = -CZ_ENODEV;
        goto fail;
    }
    c->stride = rp.unif_words * 4u;
    if (c->overlap)
        memcpy(c->stg, c->out, bytes);
    u32 u[64];
    c->last_words = cz_v3d_gl_build_uniforms(&cfg->draws[cfg->num_draws - 1u], u);
    for (u32 v = 0; v < 256u; v++) {
        c->inc[v] = (u8)(v + c->step >= c->span ? 0u : v + c->step);
        c->inc1[v] = (u8)(v + 1u);
    }
    for (u32 row = 0; row < c->span; row += c->step)    /* never an unwritten row */
        fill_row(c, row, cfg->draws);
    c->ctl = (volatile u8 *)c->rx_sink + 32;

    cz_spi_cfg_t scfg;
    u32 cmd_hz = 0;
    cz_spi_lease_t ls;
    cz_st7789_raw_spi(&scfg, &cmd_hz);
    if ((rc = cz_st7789_raw_begin()) < 0)
        goto fail;
    c->raw = true;
    if ((rc = cz_spi_lease(&scfg, cmd_hz, &ls)) < 0)
        goto fail;
    c->lease = true;
    if ((rc = take_channels(c)) < 0)
        goto fail;
    c->two = c->sch2 >= 0 && !(test && test->single);
    build(c, &rp, &ls, test);
    if (r->full) {
        rc = -CZ_ENOMEM;
        goto fail;
    }
    if (c->stream)
        cz_dma_set_callback(c->tch, row_free, c);
    *out = c;
    return 0;
fail:
    cz_v3d_chain_close(c);
    return rc;
}

int cz_v3d_chain_set(cz_v3d_chain_t *c, u32 row, const cz_v3d_gl_draw_t *draws)
{
    if (!c || !draws || c->stream || row * c->step >= c->span)
        return -CZ_EINVAL;
    fill_row(c, row * c->step, draws);
    return 0;
}

int cz_v3d_chain_start(cz_v3d_chain_t *c)
{
    if (!c || c->running)
        return -CZ_EINVAL;
    memset((void *)c->ctl, 0, 8);
    memset(c->ready, 0, 256);
    if (c->log)
        memset(c->log, 0, TABLE);
    c->head = 0;
    c->seen = 0;
    c->frames = c->checked_frames = 0;
    c->checked = cz_time_us();
    const int rc = v3d_pwm_pacer_on(PACE_HZ);
    if (rc < 0)
        return rc;
    c->pacer = true;
    chain_dsb();                       /* the table before the first block reads it */
    cz_dma_start(c->rch, c->rxcb);
    cz_dma_start(c->tch, c->first);
    c->running = true;
    return 0;
}

/* The DMA counts frames in a byte: look at least every 255 frames. */
static void account(cz_v3d_chain_t *c)
{
    if (!c->ctl)
        return;
    const u8 now = c->ctl[c->full_table ? CTL_ROW : CTL_FRAMES];
    c->frames += (u8)(now - c->seen);
    c->seen = now;
}

int cz_v3d_chain_push(cz_v3d_chain_t *c, const cz_v3d_gl_draw_t *draws, int timeout_ms)
{
    if (!c || !draws || !c->stream || !c->running)
        return -CZ_EINVAL;
    volatile u8 *mark = &c->ready[c->head];
    const int rc = cz_wait_event(&c->wq, *mark == 0u, timeout_ms);
    if (rc < 0)
        return rc;
    fill_row(c, c->head, draws);
    chain_dsb();                       /* the row before its mark                 */
    *mark = 1u;
    c->head = c->inc[c->head];
    account(c);
    return 0;
}

int cz_v3d_chain_check(cz_v3d_chain_t *c)
{
    if (!c || !c->running)
        return -CZ_EINVAL;
    account(c);
    const u64 now = cz_time_us();
    if (c->frames == c->checked_frames)
        return !c->stream && now - c->checked >= 250000u ? -CZ_EIO : 0;
    c->checked = now;
    c->checked_frames = c->frames;
    return 0;
}

const char *v3d_chain_where(cz_v3d_chain_t *c, int *block)
{
    const u32 at = cz_dma_current_cb(c->tch);
    *block = -1;
    for (u32 i = 0; i < MAX_CB; i++)
        if (bus(&c->ring.cb[i]) == (at & ~0x1Fu)) {
            *block = (int)i;
            break;
        }
    for (u32 j = 0; j < c->ring.nbr; j++) {
        const int last = c->ring.br[j].c_idx;
        if (*block < 0 || *block + 3 < last || *block > last)
            continue;
        return j == c->bin_wait ? "waiting for binning" : j == c->render_wait ? "waiting for render"
             : j == c->cmd_wait ? "waiting for SPI (RAMWR)"
             : j >= c->cmd_wait && j <= c->px_wait ? "waiting for SPI (pixels)" : "branch";
    }
    return "running";
}

int cz_v3d_chain_stop(cz_v3d_chain_t *c)
{
    if (!c)
        return -CZ_EINVAL;
    if (!c->running)
        return 0;
    if (c->stream)
        memset(c->ready, 2, 256);
    else
        c->ctl[CTL_STOP] = 1;
    chain_dsb();
    const int rc = cz_dma_wait(c->tch, STOP_MS);
    c->clean = rc == 0;
    if (!c->clean) {
        int at;
        const char *where = v3d_chain_where(c, &at);
        CZ_LOGW("v3d", "the DMA chain did not end: block %d, %s", at, where);
        cz_dma_stop(c->tch);
    }
    cz_dma_stop(c->rch);
    if (c->sch >= 0) cz_dma_stop(c->sch);
    if (c->sch2 >= 0) cz_dma_stop(c->sch2);
    v3d_pwm_pacer_off();
    c->pacer = c->running = false;
    account(c);
    if (!c->clean)
        cz_v3d_reset();             /* whatever it was doing                   */
    return rc;
}

void cz_v3d_chain_close(cz_v3d_chain_t *c)
{
    if (!c)
        return;
    cz_v3d_chain_stop(c);
    if (c->stream && c->tch >= 0)
        cz_dma_set_callback(c->tch, NULL, NULL);
    if (c->lease)
        cz_spi_lease_end();
    if (c->raw)
        cz_st7789_raw_end();
    const int ch[4] = { c->tch, c->rch, c->sch, c->sch2 };
    for (int i = 0; i < 4; i++)
        if (ch[i] >= 0) cz_dma_channel_free(ch[i]);
    if (c->lent)
        cz_v3d_lend(false);
    void *mem[] = { c->out, c->stg, c->utab, c->inc, c->ring.cb, c->ring.k, c->ring.tab,
                    c->rx_sink, c->inc1, c->ready, c->now, c->log };
    for (u32 i = 0; i < CZ_ARRAY_SIZE(mem); i++)
        if (mem[i]) cz_dma_free(mem[i]);
    cz_free(c);
    g_open = false;
}

void cz_v3d_chain_info(cz_v3d_chain_t *c, cz_v3d_chain_info_t *out)
{
    account(c);
    *out = (cz_v3d_chain_info_t){
        .frames = c->frames, .blocks = c->ring.n, .side_blocks = MAX_CB - c->ring.side,
        .branches = c->ring.nbr, .dma = c->tch, .dma_rx = c->rch, .running = c->running, .clean = c->clean,
    };
}

const u16 *cz_v3d_chain_output(cz_v3d_chain_t *c) { return c->out; }
const u8 *v3d_chain_swapped(cz_v3d_chain_t *c) { return c->stg; }

u32 v3d_chain_times(cz_v3d_chain_t *c, u32 out[][V3D_T_COUNT], u32 max)
{
    if (!c->log || c->running)
        return 0;
    account(c);
    /* a frame's row is the counter after it: the last one is CTL_ROW */
    const u32 rows = c->span, n = CZ_MIN(CZ_MIN(c->frames, rows), max);
    for (u32 i = 0; i < n; i++) {
        const u32 row = (c->ctl[CTL_ROW] + rows - (n - 1u - i)) % rows;
        memcpy(out[i], c->log + row * ROW, sizeof(out[i]));
    }
    return n;
}
