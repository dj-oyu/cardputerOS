/* `v3d dmaprobe`: what the DMA engine can do for a CPU-free V3D -> LCD loop.
 * A bring-up experiment (hardware only); see docs/modules/v3d-tinygl.md.
 *   1. the V3D frame counters (BFC/RFC): do they clear when written?
 *   2. can a DMA control block write a V3D register?
 *   3. a wait paced by the PWM FIFO (DREQ 5): how long do n words take?
 *   4. a branch: the DMA reads a byte, uses it to pick the next control
 *      block from a table (RP2040 "DMA machine" style); the CPU flips the
 *      byte after a while and the chain must leave its loop.
 *   5. byte swap with 2D transfers of one byte (RGB565 LE -> panel BE).
 *   6. one small 2D transfer into a guarded buffer (YLENGTH semantics). */
#include <cz/display_lcd.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/tty.h>
#include <cz/v3d.h>
#include <cz/mmio.h>
#include <string.h>

#define V3D_BUS_OFF   0x00C00000u
#define R_BFC         0x134u
#define R_RFC         0x138u
#define R_PCTRS15     0x6FCu
#define PWM_OFF       0x0020C000u
#define PWM_CTL       0x00u
#define PWM_STA       0x04u
#define PWM_DMAC      0x08u
#define PWM_RNG1      0x10u
#define PWM_FIF1      0x18u

static void pwm_wr(u32 off, u32 v) { mmio_write32(CZ_PERIPH_BASE + PWM_OFF + off, v); }
static u32  pwm_rd(u32 off) { return mmio_read32(CZ_PERIPH_BASE + PWM_OFF + off); }

/* PWM channel 1 eating words from its FIFO at `hz` (clock 1 MHz / range):
 * nothing drives a pin (GPIO 12/18 stay in their own function). */
static int pwm_pacer(u32 hz)
{
    u32 got = 0;
    if (cz_clk_set(CZ_CM_PWM, 1000000u, &got) < 0)
        return -1;
    /* the PWM block flags a bus error (and does not start) when its
     * registers are written back to back: pause between writes (pigpio) */
    pwm_wr(PWM_CTL, 0);
    cz_delay_us(10);
    pwm_wr(PWM_STA, ~0u);
    cz_delay_us(10);
    pwm_wr(PWM_RNG1, got / hz);
    cz_delay_us(10);
    pwm_wr(PWM_DMAC, (1u << 31) | (7u << 8) | 1u);   /* DREQ below 1 word */
    cz_delay_us(10);
    pwm_wr(PWM_CTL, (1u << 6));                      /* clear the FIFO    */
    cz_delay_us(10);
    pwm_wr(PWM_CTL, (1u << 5) | (1u << 0));          /* use FIFO, enable  */
    cz_delay_us(10);
    return got ? (int)(got / (got / hz)) : -1;
}

static void pwm_off(void)
{
    pwm_wr(PWM_CTL, 0);
    pwm_wr(PWM_DMAC, 0);
    cz_clk_stop(CZ_CM_PWM);
}

static u32 bus(const void *p) { return CZ_PHYS_TO_BUS(p); }

static int run(int ch, cz_dma_cb_t *cb, int timeout_ms, u64 *us)
{
    const u64 t0 = cz_time_us();
    cz_dma_start(ch, cb);
    const int r = cz_dma_wait(ch, timeout_ms);
    *us = cz_time_us() - t0;
    if (r < 0)
        cz_dma_stop(ch);
    return r;
}

/* Step 7: when does the SPI say a transfer is over?  The DMA sends NOPs to the
 * panel as the chain does and then reads CS and the time over and over. */
static int spi_done_probe(cz_tty_t *tty, int bytes)
{
    enum { READS = 700 };
    const u32 spi = CZ_PERIPH_BUS(0x00204000u), len = CZ_CLAMP(bytes, 4, 256) & ~3u;
    cz_spi_cfg_t scfg;
    cz_spi_lease_t ls;
    u32 cmd_hz = 0;
    cz_st7789_raw_spi(&scfg, &cmd_hz);
    if (cz_st7789_raw_begin() < 0) {
        cz_tty_printf(tty, "dmaprobe: the panel is off\n");
        return 1;
    }
    if (cz_spi_lease(&scfg, cmd_hz, &ls) < 0) {
        cz_st7789_raw_end();
        return 1;
    }
    const int ch = cz_dma_channel_alloc();
    cz_dma_cb_t *cb = cz_dma_alloc((READS * 2 + 8) * sizeof(*cb), 32);
    u32 *w = cz_dma_alloc((READS * 2 + 80) * 4u, 32);
    if (ch >= 0 && cb && w) {
        memset(w, 0, (READS * 2 + 80) * 4u);
        u32 *v = w + READS * 2, n = 0;
        v[0] = ls.cs_base | (3u << 4);
        v[1] = ls.cdiv_cmd;
        v[2] = 1u << CZ_LCD_GPIO_DC;
        v[3] = len;
        v[4] = v[0] | (1u << 7) | (1u << 8) | (1u << 11);
        const u32 to[5] = { spi, spi + 8u, CZ_PERIPH_BUS(0x00200028u), spi + 12u, spi };
        for (; n < 5; n++)
            cz_dma_cb_setup(&cb[n], CZ_DMA_TI_WAIT_RESP, CZ_PHYS_TO_BUS(&v[n]), to[n], 4, &cb[n + 1]);
        cz_dma_cb_setup(&cb[n], CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_TX),
                        CZ_PHYS_TO_BUS(&v[8]), spi + 4u, len, &cb[n + 1]);
        n++;
        for (u32 i = 0; i < READS * 2u; i++, n++)
            cz_dma_cb_setup(&cb[n], CZ_DMA_TI_WAIT_RESP, i & 1u ? CZ_PERIPH_BUS(0x3004u) : spi, CZ_PHYS_TO_BUS(&w[i]), 4,
                            i + 1u < READS * 2u ? &cb[n + 1] : NULL);
        cz_dma_start(ch, cb);
        cz_sleep_ms(5);
        cz_tty_printf(tty, "7 spi: %u NOPs at divider %u; CS after the FIFO write (DONE is bit 16, TA bit 7):\n", len, ls.cdiv_cmd);
        for (u32 i = 0; i < READS; i++)
            if (!i || w[i * 2] != w[i * 2 - 2] || i + 1u == READS)
                cz_tty_printf(tty, "  read %2u  %4u us  CS %08x\n", i, w[i * 2 + 1] - w[1], w[i * 2]);
    }
    if (ch >= 0)
        cz_dma_channel_free(ch);
    cz_dma_free(cb);
    cz_dma_free(w);
    cz_spi_lease_end();
    cz_st7789_raw_end();
    return 0;
}

int cz_v3d_dma_probe(cz_tty_t *tty, int step, int arg)
{
    if (cz_v3d_init() < 0) {
        cz_tty_printf(tty, "dmaprobe: no V3D\n");
        return 1;
    }
    if (step == 7)
        return spi_done_probe(tty, arg);
    const int ch = cz_dma_channel_alloc();
    if (ch < 0) {
        cz_tty_printf(tty, "dmaprobe: no DMA channel\n");
        return 1;
    }
    cz_tty_printf(tty, "dmaprobe: channel %d (%s)\n", ch, cz_dma_is_lite(ch) ? "lite" : "full");
    cz_dma_cb_t *cb = cz_dma_alloc(8 * sizeof(cz_dma_cb_t), 32);
    u32 *words = cz_dma_alloc(64 * sizeof(u32), 32);
    u8 *table = cz_dma_alloc(256u * 256u, 65536u)   /* byte 1 of the address starts at 0 */;
    if (!cb || !words || !table) {
        cz_tty_printf(tty, "dmaprobe: no memory\n");
        cz_dma_channel_free(ch);
        return 1;
    }
    memset(words, 0, 64 * sizeof(u32));
    u64 us = 0;
    int r;

    if (step == 1) {
    const u32 b0 = cz_v3d_hw_read(R_BFC), r0 = cz_v3d_hw_read(R_RFC);
    cz_v3d_hw_write(R_BFC, 1u);
    cz_v3d_hw_write(R_RFC, 1u);
    cz_tty_printf(tty, "1 counters: BFC 0x%x RFC 0x%x -> after writing 1: BFC 0x%x RFC 0x%x\n",
                  b0, r0, cz_v3d_hw_read(R_BFC), cz_v3d_hw_read(R_RFC));
    }

    if (step == 2) {
    const u32 old = cz_v3d_hw_read(R_PCTRS15);
    words[0] = old == 13u ? 14u : 13u;
    cz_dma_cb_setup(&cb[0], CZ_DMA_TI_WAIT_RESP, bus(&words[0]),
                    CZ_PERIPH_BUS(V3D_BUS_OFF + R_PCTRS15), 4, NULL);
    r = run(ch, &cb[0], 100, &us);
    const u32 now = cz_v3d_hw_read(R_PCTRS15);
    cz_tty_printf(tty, "2 DMA -> V3D PCTRS15: %d, 0x%x -> 0x%x (%s), %llu us\n", r, old, now,
                  now == words[0] ? "written" : "NOT written", (unsigned long long)us);
    cz_v3d_hw_write(R_PCTRS15, old);
    }

    if (step == 3) {
    const int hz = pwm_pacer(10000u);
    cz_tty_printf(tty, "3 PWM clock %u Hz, %d Hz words, ctl 0x%x sta 0x%x\n", cz_clk_get(CZ_CM_PWM), hz,
                  pwm_rd(PWM_CTL), pwm_rd(PWM_STA));
    for (u32 n = 16; n <= 64; n *= 2) {
        cz_dma_cb_setup(&cb[0], CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_PWM),
                        bus(&words[1]), CZ_PERIPH_BUS(PWM_OFF + PWM_FIF1), n * 4u, NULL);
        r = run(ch, &cb[0], 200, &us);
        cz_tty_printf(tty, "3 PWM %d Hz: %u words -> %d, %llu us (sta 0x%x)\n", hz, n, r,
                      (unsigned long long)us, pwm_rd(PWM_STA));
    }
    pwm_off();
    }

    /* 4. branch: A copies the flag byte into byte 1 of B's source address,
     * B copies table[flag * 256] (a CB address) into C's next, C is a
     * one-word copy that then goes where the table said.  Loop target D
     * waits one PWM period and goes back to A; exit target E ends. */
    if (step == 4) {
    pwm_pacer(10000u);
    volatile u8 *flag = (volatile u8 *)&words[8];
    words[8] = 0;
    cz_dma_cb_t *A = &cb[0], *B = &cb[1], *C = &cb[2], *D = &cb[3], *E = &cb[4];
    for (u32 v = 0; v < 256u; v++) {
        const u32 t = bus(v == 1u ? E : D);
        memcpy(&table[v * 256u], &t, 4);
    }
    cz_dma_cb_setup(A, CZ_DMA_TI_WAIT_RESP, bus((const void *)flag), bus(&B->source_ad) + 1u, 1, B);
    cz_dma_cb_setup(B, CZ_DMA_TI_WAIT_RESP, bus(table), bus(&C->nextconbk), 4, C);
    cz_dma_cb_setup(C, CZ_DMA_TI_WAIT_RESP, bus(&words[2]), bus(&words[3]), 4, NULL);
    cz_dma_cb_setup(D, CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_PWM),
                    bus(&words[1]), CZ_PERIPH_BUS(PWM_OFF + PWM_FIF1), 4, A);
    words[4] = 0;
    cz_dma_cb_setup(E, CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_INTEN, bus(&words[5]), bus(&words[4]), 4, NULL);
    words[5] = 0x600DF00Du;
    const u64 t0 = cz_time_us();
    cz_dma_start(ch, A);
    cz_sleep_ms(20);
    const bool looping = cz_dma_active(ch);
    const u32 at = cz_dma_current_cb(ch);
    const u64 tf = cz_time_us();
    *flag = 1;
    r = cz_dma_wait(ch, 200);
    const u64 te = cz_time_us();
    if (r < 0)
        cz_dma_stop(ch);
    cz_tty_printf(tty, "4 branch: still looping after 20 ms: %s (cb 0x%x, A..E 0x%x..0x%x); "
                  "flag set -> %d, end %llu us later, marker 0x%x (%s)\n",
                  looping ? "yes" : "no", at, bus(A), bus(E), r, (unsigned long long)(te - tf),
                  words[4], words[4] == 0x600DF00Du ? "exit taken" : "NO exit");
    (void)t0;
    pwm_off();
    }

    /* 5. byte swap of a 320x170 RGB565 frame with 1-byte 2D rows */
    if (step == 5 && !cz_dma_is_lite(ch)) {
        const u32 npx = CZ_LCD_WIDTH * CZ_LCD_HEIGHT;
        u16 *src = cz_dma_alloc(npx * 2u, 64), *dst = cz_dma_alloc(npx * 2u, 64);
        if (src && dst) {
            for (u32 i = 0; i < npx; i++)
                src[i] = (u16)(i * 2654435761u >> 7);
            memset(dst, 0, npx * 2u);
            /* 4 blocks of 13600 pixels, each two passes (low byte, high byte) */
            const u32 rows = npx / 4u;
            int k = 0;
            for (u32 part = 0; part < 4u; part++) {
                for (u32 half = 0; half < 2u; half++) {
                    cz_dma_cb_t *x = &cb[k];
                    const u8 *s8 = (const u8 *)src + part * rows * 2u + half;
                    u8 *d8 = (u8 *)dst + part * rows * 2u + (1u - half);
                    cz_dma_cb_setup(x, CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_TDMODE | CZ_DMA_TI_SRC_INC |
                                    CZ_DMA_TI_DEST_INC | (k == 7 ? CZ_DMA_TI_INTEN : 0u),
                                    bus(s8), bus(d8), ((rows - 1u) << 16) | 1u, k == 7 ? NULL : &cb[k + 1]);
                    /* YLENGTH n moves n + 1 rows (measured, step 6) */
                    x->stride = (1u << 16) | 1u;     /* +1 byte after each 1-byte row */
                    k++;
                }
            }
            r = run(ch, &cb[0], 500, &us);
            u32 bad = 0;
            for (u32 i = 0; i < npx; i++)
                if (dst[i] != (u16)((src[i] >> 8) | (src[i] << 8)))
                    bad++;
            cz_tty_printf(tty, "5 byte swap 2D: %d, %llu us, %u of %u pixels wrong\n", r,
                          (unsigned long long)us, bad, npx);
        }
        if (src) cz_dma_free(src);
        if (dst) cz_dma_free(dst);
    }
    /* 6. one small 2D transfer into a guarded buffer: XLENGTH 1 byte, `arg`
     * rows, both strides +1 (so every second byte); what lands where, and
     * whether anything lands outside. */
    if (step == 6) {
        const u32 rows = arg > 0 && arg < 1000 ? (u32)arg : 4u;
        u8 *src = cz_dma_alloc(4096, 64), *dst = cz_dma_alloc(4096, 64);
        if (src && dst) {
            for (u32 i = 0; i < 4096u; i++) {
                src[i] = (u8)i;
                dst[i] = 0xAAu;
            }
            /* source from byte 1, destination at byte 1024 */
            cz_dma_cb_setup(&cb[0], CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_TDMODE | CZ_DMA_TI_SRC_INC |
                            CZ_DMA_TI_DEST_INC | CZ_DMA_TI_INTEN,
                            bus(src + 1), bus(dst + 1024), ((rows - 1u) << 16) | 1u, NULL);   /* YLENGTH n moves n + 1 rows */
            cb[0].stride = (1u << 16) | 1u;
            r = run(ch, &cb[0], 100, &us);
            u32 written = 0, lo = 4096, hi = 0, wrong = 0;
            for (u32 i = 0; i < 4096u; i++) {
                if (dst[i] == 0xAAu)
                    continue;
                written++;
                if (i < lo) lo = i;
                if (i > hi) hi = i;
            }
            for (u32 k = 0; k < rows; k++)
                if (dst[1024 + 2 * k] != (u8)(1 + 2 * k))
                    wrong++;
            cz_tty_printf(tty, "6 2D %u rows: %d, %llu us, debug 0x%x; %u bytes written at %u..%u "
                          "(expected %u at 1024..%u), %u wrong\n", rows, r, (unsigned long long)us,
                          mmio_read32(CZ_PERIPH_BASE + 0x7000u + (u32)ch * 0x100u + 0x20u),
                          written, lo, hi, rows, 1024 + 2 * (rows - 1), wrong);
            cz_tty_printf(tty, "  dst[1020..1040]:");
            for (u32 i = 1020; i < 1040; i++)
                cz_tty_printf(tty, " %02x", dst[i]);
            cz_tty_printf(tty, "\n");
        }
        if (src) cz_dma_free(src);
        if (dst) cz_dma_free(dst);
    }
    cz_dma_free(table);
    cz_dma_free(words);
    cz_dma_free(cb);
    cz_dma_channel_free(ch);
    return 0;
}
