/* ST7789V driver: Cardputer Zero 1.9" 320x170 IPS LCD on SPI0 CE0, DC = GPIO25.
 * Only active on real hardware (cz_platform() == CZ_PLATFORM_HW).
 *
 * Panel setup is from the vendor Linux stack: panel-mipi-dbi-m.c with the
 * command blob modules/st7789v-1.0/cardputerzero,st7789v_lcd.bin and the v5
 * overlay (320x170, vback-porch = 35, 60 MHz).  The blob is "MIPI DBI" + 7 zero
 * bytes + version 1, then records (cmd, nparams, params...), where cmd 0x00
 * with one parameter = delay in ms.  Decoded:
 *     11 | delay 120 | 3A 55 | 36 A0 | B2 05 05 00 33 33 | B7 75 | C2 01 FF
 *     C3 13 | C4 20 | BB 22 | C5 20 | D0 A4 A1 | E0 (14) | E1 (14) | 21 | 29
 * The Linux core sends SWRESET + 120 ms before it (write-only panel, no reset
 * GPIO).  MADCTL 0xA0 = MY|MV gives the landscape orientation; the 170 visible
 * rows sit at RAM rows 35..204 of the 240-row controller (centred, so the
 * offset is the same whichever way MY mirrors), columns 0..319.
 *
 * Data path (battery first):
 *  - `shadow` is a cacheable copy of what the panel RAM holds.  flush() diffs
 *    the caller's rectangle against it and only sends what really changed
 *    (up to MAX_BANDS row bands, narrowed to the changed columns); a flush
 *    that changes nothing sends nothing.
 *  - 2D DMA reads the changed rectangles where they are, in the shadow.  The
 *    pixels stay little-endian in memory and the panel swaps them (RAMCTRL
 *    ENDIAN: documented for the 8/9-bit parallel bus only, works on the
 *    serial one).  DMA moves 4 bytes at a time, so windows start and end on
 *    even columns.
 *  - the "lcd" worker thread sends CASET/RASET/RAMWR (polled, 11 bytes at
 *    <= 10 MHz like every command) and then the pixels with SPI DMA at full
 *    speed, sleeping on a semaphore meanwhile so the CPU can WFI.  A DMA that
 *    fails is detected and the band resent polled (see DMA_GRACE_MS).
 *    flush() returns once the shadow is up to date; the next flush waits for
 *    the previous transfer before it writes the shadow.
 *  - a tall band goes out in upright strips, from the right edge to the left:
 *    the panel refreshes column by column that way (its 320 gate lines are our
 *    columns).  Row by row, the refresh crossed a new picture as a slanted
 *    line; strips keep ahead of it most of the time (there is no TE signal).
 *    The IRQ at the end of a strip sends the next window, so a thread that
 *    computes cannot hold the picture up.
 *  - show() sends a whole picture from the caller's memory in the same way.
 *    The shadow is then not what the panel shows: the next flush sends all.
 *  - DMA chains (raw mode) send big-endian pixels: raw_begin switches the
 *    panel, the next job switches it back.
 *  - while the panel sleeps, flushes only update the shadow and remember the
 *    dirty rectangles; they are written after SLPOUT and before DISPON, so a
 *    wake never shows stale or garbage content.
 */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/soc.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <cz/services.h>
#include <cz/display_lcd.h>
#include <string.h>
#include "display_priv.h"

#define TAG "st7789"
#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT
#define X_OFF 0
#define Y_OFF CZ_LCD_Y_OFFSET

/* SCLK = core clock / even divider, never above this. The panel's limit
 * gives 62.5 MHz (/4) at core_freq 250 MHz.  -DST7789_SPI_HZ=60000000 or
 * `lcd hz 417`: 41.7 MHz (/6). */
#ifndef ST7789_SPI_HZ
#define ST7789_SPI_HZ CZ_LCD_SPI_HZ
#endif
/* Commands and their parameters go out at <= 10 MHz, only pixel data at full
 * speed.  This is what the vendor's Linux path does: drm_mipi_dbi.c
 * mipi_dbi_spi_cmd_max_speed() sends every transfer of <= 64 bytes at
 * min(10 MHz, spi-max-frequency) "to prevent transfer glitches from messing
 * up the init settings".  Costs ~10 us per window (11 bytes). */
#ifndef ST7789_CMD_HZ
#define ST7789_CMD_HZ 10000000
#endif
/* Settle time after SLPOUT before DISPON on wake (datasheet: 5 ms before the
 * next command, 120 ms before SLPIN; the vendor driver waits 120 ms). */
#ifndef ST7789_WAKE_MS
#define ST7789_WAKE_MS 120
#endif
#define ST7789_SLEEP_GAP_MS 120   /* min. SLPIN <-> SLPOUT distance (datasheet) */
#define MAX_BANDS       8
#define SPLIT_GAP_BYTES 384       /* split a band when the unchanged rows in    */
                                  /* between would cost more than this to resend */
#define STRIP_MIN_H     48        /* lower bands are out too fast to matter     */
#define DMA_TIMEOUT_MS  500
/* A transfer that fails (the soc's own watchdog aborts it at ~2x wire time +
 * 200 ms) or whose end nobody tells within DMA_TIMEOUT_MS (-> cz_spi_abort) is
 * resent polled, so the panel shows the right pixels; after DMA_MAX_FAILS
 * failures in a row DMA is given up for good ("lcd" shows errors, the log says
 * why).  Polled = CPU-bound but works.  How long this thread waited says
 * nothing: another one may have kept the CPU (a TLS signature takes hundreds
 * of ms at the idle clock) while the transfer ended in time. */
#define DMA_GRACE_MS    100       /* for the "spi" thread, when both were kept waiting */
#define DMA_MAX_FAILS   2

enum {   /* MIPI DCS / ST7789V commands */
    ST_SWRESET = 0x01, ST_SLPIN = 0x10, ST_SLPOUT = 0x11, ST_INVON = 0x21,
    ST_DISPOFF = 0x28, ST_DISPON = 0x29, ST_CASET = 0x2A, ST_RASET = 0x2B,
    ST_RAMWR = 0x2C, ST_MADCTL = 0x36, ST_COLMOD = 0x3A, ST_RAMCTRL = 0xB0,
    ST_PORCTRL = 0xB2, ST_GCTRL = 0xB7, ST_VCOMS = 0xBB, ST_VDVVRHEN = 0xC2,
    ST_VRHS = 0xC3, ST_VDVS = 0xC4, ST_VCMOFSET = 0xC5, ST_PWCTRL1 = 0xD0,
    ST_PVGAMCTRL = 0xE0, ST_NVGAMCTRL = 0xE1,
};
#define MADCTL_MY 0x80
#define MADCTL_MV 0x20

/* Panel configuration (sent after SLPOUT), panel-mipi-dbi record format. */
static const u8 panel_config[] = {
    ST_COLMOD,    1, 0x55,                          /* 16 bit/pixel        */
    ST_MADCTL,    1, MADCTL_MY | MADCTL_MV,         /* landscape (0xA0)    */
    ST_PORCTRL,   5, 0x05, 0x05, 0x00, 0x33, 0x33,
    ST_GCTRL,     1, 0x75,                          /* gate voltages (vendor) */
    ST_VDVVRHEN,  2, 0x01, 0xFF,
    ST_VRHS,      1, 0x13,
    ST_VDVS,      1, 0x20,
    ST_VCOMS,     1, 0x22,
    ST_VCMOFSET,  1, 0x20,
    ST_PWCTRL1,   2, 0xA4, 0xA1,
    ST_PVGAMCTRL, 14, 0xD0, 0x05, 0x0A, 0x09, 0x08, 0x05, 0x2E, 0x44, 0x45, 0x0F, 0x17, 0x16, 0x2B, 0x33,
    ST_NVGAMCTRL, 14, 0xD0, 0x05, 0x0A, 0x09, 0x08, 0x05, 0x2E, 0x43, 0x45, 0x0F, 0x16, 0x16, 0x2B, 0x33,
    ST_INVON,     0,                                /* IPS panel: inverted */
};

enum { ST_INIT = 0, ST_ON = 1, ST_OFF = 2 };

typedef struct {
    i16 x0, y0, x1, y1;   /* [x0,x1) x [y0,y1) */
    i16 strip;            /* 0: row by row; else in strips this wide, < 0: from the left */
} band_t;

/* SPI mode 0 (the overlay sets neither spi-cpol nor spi-cpha), CE0 = GPIO8. */
static cz_spi_cfg_t spi_cfg = { .hz = ST7789_SPI_HZ, .mode = 0, .cs = CZ_LCD_SPI_CS };
static const cz_spi_cfg_t spi_cmd_cfg = {
    .hz = ST7789_CMD_HZ < ST7789_SPI_HZ ? ST7789_CMD_HZ : ST7789_SPI_HZ, .mode = 0, .cs = CZ_LCD_SPI_CS };

static u16 *shadow;                 /* what the panel RAM shows (native u16) */
static volatile int state = ST_INIT;
static bool want_on = true;
static bool panel_lit;              /* DISPON done and not going to sleep    */
static volatile bool busy;          /* a job is queued or running            */
static band_t job[MAX_BANDS];
static int job_n;
static const u16 *job_px;           /* show(): the picture; NULL: the shadow */
static bool little;                 /* the panel's RAMCTRL now               */
static u32 shows;
static int strip_px = 16;           /* `lcd strips` */
static volatile bool sending;       /* DMA reads the shadow: do not write it */
static bool shown;                  /* the panel has a show()'s picture      */
static cz_rect_t pending[MAX_BANDS];/* changed while the panel slept         */
static int npending;
static cz_sem_t job_sem, dma_sem;
static cz_waitq_t idle_wq;
static cz_mutex_t bus_lock, pwr_lock, bl_lock;
static int bl_percent = 60, bl_applied = -1;
static bool bl_warned, dma_ok = true, active;
static int dma_fails;               /* consecutive failed DMA transfers      */
static u64 t_slpout, t_slpin;       /* ms, for the 120 ms rules              */
static cz_display_stats_t stats;

/* ---- helpers ------------------------------------------------------------- */
static bool atomic_ctx(void)
{
    cz_irqflags_t f = cz_irq_save();
    cz_irq_restore(f);
    return cz_in_irq() || (f & 0x80);   /* DAIF.I set: IRQs masked (panic path) */
}

static void sleep_until(u64 t_ms)
{
    u64 now = cz_time_ms();
    if (now <= t_ms)
        cz_sleep_ms((u32)(t_ms - now + 1));
}

static size_t band_bytes(const band_t *b) { return (size_t)(b->x1 - b->x0) * (b->y1 - b->y0) * 2; }

static bool clip(const cz_rect_t *r, cz_rect_t *c)
{
    c->x0 = CZ_CLAMP(r->x0, 0, W); c->x1 = CZ_CLAMP(r->x1, 0, W);
    c->y0 = CZ_CLAMP(r->y0, 0, H); c->y1 = CZ_CLAMP(r->y1, 0, H);
    return c->x0 < c->x1 && c->y0 < c->y1;
}

/* ---- strips ---- */
static int iabs(int v) { return v < 0 ? -v : v; }

static int strip_count(const band_t *b)
{
    int w = iabs(b->strip);
    return w ? (b->x1 - b->x0 + w - 1) / w : 1;
}

/* Strip i of a band, in the order of sending. */
static band_t strip_of(const band_t *b, int i)
{
    band_t s = *b;
    if (b->strip > 0) {
        s.x1 = (i16)(b->x1 - i * b->strip);
        s.x0 = (i16)CZ_MAX(b->x0, s.x1 - b->strip);
    } else if (b->strip < 0) {
        s.x0 = (i16)(b->x0 - i * b->strip);
        s.x1 = (i16)CZ_MIN(b->x1, s.x0 - b->strip);
    }
    return s;
}

/* ---- bus ------------------------------------------------------------------- */
static void dc(bool data) { cz_gpio_write(CZ_LCD_GPIO_DC, data); }

/* Polled transfer.  cz_spi_transfer() returns only after SPI CS.DONE (every
 * bit shifted out), so DC may change right after it. */
static void spi_tx_cfg(const cz_spi_cfg_t *cfg, const void *p, size_t n)
{
    if (cz_spi_transfer(cfg, p, NULL, n) < 0)
        stats.errors++;
}

static void spi_tx(const void *p, size_t n) { spi_tx_cfg(&spi_cfg, p, n); }

/* Command byte with DC low, parameters with DC high.  CS is released between
 * the two transfers, exactly like Linux' mipi_dbi_typec3_command(). */
static void lcd_cmd(u8 cmd, const u8 *params, size_t n)
{
    dc(false);
    spi_tx_cfg(&spi_cmd_cfg, &cmd, 1);
    if (n) {
        dc(true);
        spi_tx_cfg(&spi_cmd_cfg, params, n);
    }
}

static void delay_ms(u32 ms)
{
    if (atomic_ctx())
        cz_delay_ms(ms);
    else
        cz_sleep_ms(ms);
}

static void run_seq(const u8 *seq, size_t len)
{
    for (size_t i = 0; i + 1 < len; i += 2 + seq[i + 1]) {
        if (seq[i] == 0x00 && seq[i + 1] == 1)
            delay_ms(seq[i + 2]);
        else
            lcd_cmd(seq[i], &seq[i + 2], seq[i + 1]);
    }
}

static void set_window(int x0, int y0, int x1, int y1)
{
    unsigned xs = x0 + X_OFF, xe = x1 - 1 + X_OFF, ys = y0 + Y_OFF, ye = y1 - 1 + Y_OFF;
    u8 ca[4] = { (u8)(xs >> 8), (u8)xs, (u8)(xe >> 8), (u8)xe };
    u8 ra[4] = { (u8)(ys >> 8), (u8)ys, (u8)(ye >> 8), (u8)ye };
    lcd_cmd(ST_CASET, ca, 4);
    lcd_cmd(ST_RASET, ra, 4);
    lcd_cmd(ST_RAMWR, NULL, 0);
}

/* Byte order of the pixels that follow (bus_lock held). */
static void set_little(bool on)
{
    static const u8 order[2][2] = { { 0x00, 0xF0 }, { 0x00, 0xF8 } };
    if (on == little)
        return;
    lcd_cmd(ST_RAMCTRL, order[on], 2);
    little = on;
}

/* The strips of the running transfer; cz_spi_write_dma_parts asks for them in the IRQ. */
static struct { const band_t *b; int i, n; } strips;

/* Where the pixels of a strip are. */
static cz_spi_part_t part_of(const band_t *s)
{
    const u16 *px = job_px ? job_px : shadow;
    return (cz_spi_part_t){ px + s->y0 * W + s->x0, (u32)(s->x1 - s->x0) * 2, (u32)(s->y1 - s->y0), W * 2 };
}

static bool next_strip(void *arg, cz_spi_part_t *part)
{
    if (++strips.i >= strips.n)
        return false;
    const band_t s = strip_of(strips.b, strips.i);
    unsigned xs = s.x0 + X_OFF, xe = s.x1 - 1 + X_OFF;
    const u8 caset = ST_CASET, ramwr = ST_RAMWR, ca[4] = { (u8)(xs >> 8), (u8)xs, (u8)(xe >> 8), (u8)xe };
    dc(false);
    cz_spi_part_cmd(spi_cmd_cfg.hz, &caset, 1);
    dc(true);
    cz_spi_part_cmd(spi_cmd_cfg.hz, ca, 4);
    dc(false);
    cz_spi_part_cmd(spi_cmd_cfg.hz, &ramwr, 1);
    dc(true);
    *part = part_of(&s);
    return true;
}

static int dma_result;
static void dma_done(void *arg)
{
    dma_result = cz_spi_last_dma_result();
    cz_sem_post(&dma_sem);
}

static void dma_failed(const char *why, size_t n)
{
    stats.errors++;
    CZ_LOGE(TAG, "SPI DMA %s (%u bytes), resending polled", why, (unsigned)n);
    if (++dma_fails >= DMA_MAX_FAILS && dma_ok) {
        dma_ok = false;
        CZ_LOGW(TAG, "SPI DMA failed %d times in a row: polled transfers from now on", dma_fails);
    }
}

/* Send pixel bytes after RAMWR by SPI DMA; the thread sleeps meanwhile (WFI).
 * Should CS toggle between calls, the ST7789 keeps writing until the next
 * command.  Returns false if a DMA transfer failed: the panel got an unknown
 * part of the band, the caller must send the window again. */
static bool wait_dma(size_t n)
{
    stats.dma_chunks++;
    u64 wire_us = (u64)n * 8 * 1000000u / CZ_MAX(cz_spi_actual_hz(spi_cfg.hz), 1u);
    if (cz_sem_wait(&dma_sem, DMA_TIMEOUT_MS + (int)(wire_us / 1000)) < 0 && cz_sem_wait(&dma_sem, DMA_GRACE_MS) < 0) {
        cz_spi_abort();                     /* stop it, free the bus */
        dma_failed("timeout", n);
        return false;
    }
    if (dma_result < 0) {
        dma_failed("aborted by the soc watchdog", n);
        return false;
    }
    dma_fails = 0;
    return true;
}

/* ---- changes ---------------------------------------------------------------- */
static void set_strips(band_t *b)
{
    bool tall = panel_lit && b->y1 - b->y0 >= STRIP_MIN_H && b->x1 - b->x0 > 2 * iabs(strip_px);
    b->strip = (i16)(tall ? strip_px : 0);
}

/* Make a job of the bands. */
static void set_job(const band_t *b, int n)
{
    for (int i = 0; i < n; i++) {
        job[i] = b[i];
        job[i].x0 &= ~1;               /* DMA reads 4 bytes at a time */
        job[i].x1 = (i16)((job[i].x1 + 1) & ~1);
        set_strips(&job[i]);
    }
    job_n = n;
}

/* Diff fb against the shadow inside c, copy changes into the shadow and return
 * the changed area as up to `max` row bands (0 = nothing changed). */
static int diff_update(const u16 *fb, const cz_rect_t *c, band_t *out, int max)
{
    int n = 0, gap = 0;
    for (int y = c->y0; y < c->y1; y++) {
        const u16 *a = fb + y * W;
        u16 *s = shadow + y * W;
        int l = c->x0, r = c->x1 - 1;
        if (memcmp(a + l, s + l, (size_t)(r - l + 1) * 2) == 0) {
            gap++;
            continue;
        }
        while (a[l] == s[l]) l++;
        while (a[r] == s[r]) r--;
        memcpy(s + l, a + l, (size_t)(r - l + 1) * 2);
        if (n > 0) {
            band_t *b = &out[n - 1];
            int nx0 = CZ_MIN(b->x0, l), nx1 = CZ_MAX(b->x1, r + 1);
            if (n == max || gap * (nx1 - nx0) * 2 <= SPLIT_GAP_BYTES) {
                b->x0 = (i16)nx0; b->x1 = (i16)nx1; b->y1 = (i16)(y + 1);
                gap = 0;
                continue;
            }
        }
        out[n++] = (band_t){ (i16)l, (i16)y, (i16)(r + 1), (i16)(y + 1) };
        gap = 0;
    }
    return n;
}

static void pending_add(const band_t *b)
{
    cz_rect_t r = { b->x0, b->y0, b->x1, b->y1 };
    for (int i = 0; i < npending; i++) {
        cz_rect_t *p = &pending[i];
        if (r.x0 <= p->x1 && p->x0 <= r.x1 && r.y0 <= p->y1 && p->y0 <= r.y1) {  /* overlap/touch */
            p->x0 = CZ_MIN(p->x0, r.x0); p->y0 = CZ_MIN(p->y0, r.y0);
            p->x1 = CZ_MAX(p->x1, r.x1); p->y1 = CZ_MAX(p->y1, r.y1);
            return;
        }
    }
    if (npending < MAX_BANDS) {
        pending[npending++] = r;
        return;
    }
    int best = 0;
    long best_growth = -1;
    for (int i = 0; i < npending; i++) {
        cz_rect_t *p = &pending[i];
        long ua = (long)(CZ_MAX(p->x1, r.x1) - CZ_MIN(p->x0, r.x0)) * (CZ_MAX(p->y1, r.y1) - CZ_MIN(p->y0, r.y0));
        long g = ua - (long)(p->x1 - p->x0) * (p->y1 - p->y0);
        if (best_growth < 0 || g < best_growth) { best_growth = g; best = i; }
    }
    cz_rect_t *p = &pending[best];
    p->x0 = CZ_MIN(p->x0, r.x0); p->y0 = CZ_MIN(p->y0, r.y0);
    p->x1 = CZ_MAX(p->x1, r.x1); p->y1 = CZ_MAX(p->y1, r.y1);
}

static int take_pending(band_t *out)
{
    int n = npending;
    for (int i = 0; i < n; i++)
        out[i] = (band_t){ (i16)pending[i].x0, (i16)pending[i].y0, (i16)pending[i].x1, (i16)pending[i].y1 };
    npending = 0;
    return n;
}

/* ---- jobs -------------------------------------------------------------------- */
static bool send_strips(const band_t *b)
{
    const band_t s = strip_of(b, 0);
    if (!dma_ok)
        return false;
    set_window(s.x0, s.y0, s.x1, s.y1);
    dc(true);
    strips.b = b;
    strips.i = 0;
    strips.n = strip_count(b);
    while (cz_sem_wait(&dma_sem, 0) == 0)   /* drop a stale completion */
        ;
    const cz_spi_part_t first = part_of(&s);
    int r = cz_spi_write_dma_parts(&spi_cfg, &first, band_bytes(b), next_strip, dma_done, NULL);
    if (r == 0)
        return wait_dma(band_bytes(b));
    if (r == -CZ_ENOSYS) {
        dma_ok = false;
        CZ_LOGW(TAG, "no SPI DMA, using polled transfers");
    } else {
        dma_failed("start failed", band_bytes(b));
    }
    return false;
}

static void run_job(void)
{
    u64 t0 = cz_time_us();
    cz_mutex_lock(&bus_lock);
    set_little(true);
    sending = !job_px;
    for (int i = 0; i < job_n; i++) {
        const band_t *b = &job[i];
        cz_dcache_clean((job_px ? job_px : shadow) + b->y0 * W, (size_t)(b->y1 - b->y0) * W * 2);
        if (!send_strips(b)) {         /* DMA failed: again, polled */
            for (int k = 0; k < strip_count(b); k++) {
                const band_t s = strip_of(b, k);
                set_window(s.x0, s.y0, s.x1, s.y1);
                dc(true);
                const cz_spi_part_t p = part_of(&s);
                for (u32 y = 0; y < p.rows; y++)
                    spi_tx((const u8 *)p.p + y * p.pitch, p.row);
            }
        }
        stats.rects_sent++;
        stats.pixels_sent += (u64)(b->x1 - b->x0) * (b->y1 - b->y0);
    }
    cz_mutex_unlock(&bus_lock);
    job_n = 0;
    job_px = NULL;
    sending = false;
    cz_waitq_wake_all(&idle_wq);
    stats.busy_us += cz_time_us() - t0;
}

static void wait_not_busy(void)
{
    cz_wait_event(&idle_wq, !busy, -1);
}

/* Hand bands to the worker.  Waits for the previous job. */
static void submit(const band_t *b, int n, bool force)
{
    wait_not_busy();
    if (state != ST_ON && !force) {   /* panel went to sleep while we waited */
        for (int i = 0; i < n; i++)
            pending_add(&b[i]);
        return;
    }
    set_job(b, n);
    busy = sending = true;      /* from now on: this picture is to be seen */
    cz_sem_post(&job_sem);
    /* Cooperative scheduler: let the (high priority) worker start the DMA now;
     * it blocks on the DMA a few us later and we continue in parallel. */
    cz_yield();
}

static void wait_idle(void)
{
    if (atomic_ctx()) {
        for (int i = 0; i < 500000 && cz_spi_busy(); i++)
            cz_delay_us(1);
        return;
    }
    wait_not_busy();
}

/* Pending rects of the sleep period -> panel (before DISPON). */
static void flush_pending_and_wait(void)
{
    band_t b[MAX_BANDS];
    int n;
    while ((n = take_pending(b)) > 0) {
        submit(b, n, true);
        wait_not_busy();
    }
}

/* ---- backlight ------------------------------------------------------------- */
static void apply_backlight(void)
{
    cz_mutex_lock(&bl_lock);
    int pm = panel_lit ? cz_display_bl_permille(bl_percent) : 0;
    if (pm != bl_applied) {
        int r = cz_ioe_pwm_set(CZ_LCD_BL_IOE_PWM, pm);
        if (r < 0 && !bl_warned) {
            bl_warned = true;
            CZ_LOGW(TAG, "backlight PWM write failed: %d", r);
        }
        bl_applied = pm;   /* do not hammer a failing expander with retries */
    }
    cz_mutex_unlock(&bl_lock);
}

/* ---- power sequences (pwr_lock held) -------------------------------------- */
static void panel_sleep(void)
{
    state = ST_OFF;              /* new flushes only update the shadow */
    panel_lit = false;
    apply_backlight();           /* light off first: hides DISPOFF     */
    wait_not_busy();             /* let the running transfer finish    */
    sleep_until(t_slpout + ST7789_SLEEP_GAP_MS);
    cz_mutex_lock(&bus_lock);
    lcd_cmd(ST_DISPOFF, NULL, 0);
    lcd_cmd(ST_SLPIN, NULL, 0);
    t_slpin = cz_time_ms();
    cz_mutex_unlock(&bus_lock);
    stats.sleeps++;
    CZ_LOGD(TAG, "panel sleep");
}

static bool recover_pending;

static void panel_wake(void)
{
    sleep_until(t_slpin + ST7789_SLEEP_GAP_MS);
    if (recover_pending) {
        cz_mutex_lock(&bus_lock);
        lcd_cmd(ST_SWRESET, NULL, 0);
        cz_mutex_unlock(&bus_lock);
        /* If SLPIN was lost too, SWRESET needs the full warm-start gap. */
        cz_sleep_ms(125);
    }
    cz_mutex_lock(&bus_lock);
    lcd_cmd(ST_SLPOUT, NULL, 0);
    t_slpout = cz_time_ms();
    cz_mutex_unlock(&bus_lock);
    cz_sleep_ms(5);              /* datasheet: 5 ms before the next command */
    if (recover_pending) {
        cz_mutex_lock(&bus_lock);
        run_seq(panel_config, sizeof(panel_config));
        little = false;                      /* whatever it was: RAMCTRL goes over the wire */
        set_little(true);
        cz_mutex_unlock(&bus_lock);
        shown = false;
        pending[0] = (cz_rect_t){ 0, 0, W, H };
        npending = 1;
        recover_pending = false;
    }
    flush_pending_and_wait();    /* RAM up to date while the booster settles */
    sleep_until(t_slpout + ST7789_WAKE_MS);
    flush_pending_and_wait();    /* whatever changed during the settle time */
    state = ST_ON;               /* (no blocking since the last pending check) */
    cz_mutex_lock(&bus_lock);
    lcd_cmd(ST_DISPON, NULL, 0);
    cz_mutex_unlock(&bus_lock);
    panel_lit = true;
    apply_backlight();
    stats.wakes++;
    CZ_LOGD(TAG, "panel wake");
}

/* ---- worker ------------------------------------------------------------------ */
static void panel_boot(void)
{
    u64 t0 = cz_time_ms();
    cz_mutex_lock(&bus_lock);
    lcd_cmd(ST_SWRESET, NULL, 0);
    cz_mutex_unlock(&bus_lock);
    cz_sleep_ms(5);
    cz_mutex_lock(&bus_lock);
    lcd_cmd(ST_SLPOUT, NULL, 0);
    t_slpout = cz_time_ms();
    cz_mutex_unlock(&bus_lock);
    cz_sleep_ms(5);
    cz_mutex_lock(&bus_lock);
    run_seq(panel_config, sizeof(panel_config));
    cz_mutex_unlock(&bus_lock);
    run_job();                   /* the splash, queued by cz_st7789_init */
    cz_mutex_lock(&bus_lock);
    lcd_cmd(ST_DISPON, NULL, 0);
    cz_mutex_unlock(&bus_lock);
    if (want_on) {
        panel_lit = true;
        apply_backlight();
    }
    CZ_LOGI(TAG, "splash on screen after %llu ms", (unsigned long long)(cz_time_ms() - t0));

    /* Settle pass.  After a warm reboot the controller may have been in
     * sleep-out mode when SWRESET arrived; then it needs 120 ms before it
     * accepts SLPOUT.  Repeat SLPOUT (a no-op when already awake) and the
     * configuration once that time has passed. */
    sleep_until(t0 + 125);
    cz_mutex_lock(&bus_lock);
    lcd_cmd(ST_SLPOUT, NULL, 0);
    t_slpout = cz_time_ms();
    cz_mutex_unlock(&bus_lock);
    cz_sleep_ms(5);
    cz_mutex_lock(&bus_lock);
    run_seq(panel_config, sizeof(panel_config));
    lcd_cmd(ST_DISPON, NULL, 0);
    cz_mutex_unlock(&bus_lock);

    cz_mutex_lock(&pwr_lock);
    band_t b[MAX_BANDS];
    int n;
    while ((n = take_pending(b)) > 0) {   /* flushes that arrived during init */
        set_job(b, n);
        run_job();
    }
    state = ST_ON;
    busy = false;
    cz_waitq_wake_all(&idle_wq);
    if (want_on) {
        panel_lit = true;
        apply_backlight();
    } else {
        panel_sleep();
    }
    cz_mutex_unlock(&pwr_lock);
}

static void lcd_worker(void *arg)
{
    panel_boot();
    for (;;) {
        cz_sem_wait(&job_sem, -1);
        run_job();
        busy = false;
        cz_waitq_wake_all(&idle_wq);
    }
}

/* ---- HAL ops ------------------------------------------------------------------ */
/* ---- raw mode: a DMA chain owns the panel link --------------------------------- */
static bool raw_on;

/* Do not turn a sleeping display on. In that case repair it at next wake. */
int cz_st7789_recover(void)
{
    if (!active || atomic_ctx())
        return -CZ_EAGAIN;
    cz_mutex_lock(&pwr_lock);
    if (raw_on || state == ST_INIT) {
        cz_mutex_unlock(&pwr_lock);
        return -CZ_EAGAIN;
    }
    recover_pending = true;
    if (state == ST_ON) {
        panel_sleep();
        if (want_on)
            panel_wake();
    }
    cz_mutex_unlock(&pwr_lock);
    return 0;
}

int cz_st7789_raw_begin(void)
{
    if (!active || state != ST_ON || atomic_ctx())
        return -CZ_EAGAIN;
    wait_not_busy();
    cz_mutex_lock(&bus_lock);
    if (state != ST_ON) {
        cz_mutex_unlock(&bus_lock);
        return -CZ_EAGAIN;
    }
    set_little(false);
    set_window(0, 0, W, H);       /* full screen; the chain repeats RAMWR */
    raw_on = true;
    return 0;
}

void cz_st7789_raw_end(void)
{
    if (!raw_on)
        return;
    raw_on = shown = false;
    cz_mutex_unlock(&bus_lock);
    band_t b = { 0, 0, W, H };   /* the panel shows the chain's frame:  */
    submit(&b, 1, false);           /* put back what the shadow says       */
    wait_not_busy();
}

u32 cz_st7789_set_hz(u32 hz)
{
    if (hz) {
        cz_mutex_lock(&bus_lock);
        wait_not_busy();
        spi_cfg.hz = CZ_CLAMP(hz, ST7789_CMD_HZ, 62500000u);
        cz_mutex_unlock(&bus_lock);
    }
    return cz_spi_actual_hz(spi_cfg.hz);
}

int cz_st7789_set_strips(int px)
{
    if (px != CZ_ST7789_STRIPS_ASK) {
        wait_not_busy();
        strip_px = px ? CZ_CLAMP(px, -W, W) / 2 * 2 : 0;
    }
    return strip_px;
}

void cz_st7789_raw_spi(cz_spi_cfg_t *data, u32 *cmd_hz)
{
    *data = spi_cfg;
    *cmd_hz = spi_cmd_cfg.hz;
}

static void send_rect_polled(const band_t *b)
{
    set_little(true);
    set_window(b->x0, b->y0, b->x1, b->y1);
    dc(true);
    for (int y = b->y0; y < b->y1; y++)
        spi_tx(shadow + y * W + b->x0, (size_t)(b->x1 - b->x0) * 2);
}

static int st_flush(const u16 *fb, const cz_rect_t *r)
{
    cz_rect_t c;
    band_t b[MAX_BANDS];
    if (!clip(r, &c))
        return 0;
    stats.flushes++;
    if (!atomic_ctx())
        cz_wait_event(&idle_wq, !sending, -1);
    int n = diff_update(fb, &c, b, MAX_BANDS);
    if (shown && !raw_on) {       /* the panel has something else everywhere */
        shown = false;
        b[0] = (band_t){ 0, 0, W, H };
        n = 1;
    }
    if (n == 0) {
        stats.flushes_skipped++;
        return 0;
    }
    if (state != ST_ON) {
        for (int i = 0; i < n; i++)
            pending_add(&b[i]);
        return 0;
    }
    if (raw_on && !atomic_ctx())  /* a DMA chain has the panel: raw_end sends */
        return 0;                 /* the shadow; waiting here would block the */
                                  /* UI thread that has to end the chain      */
    if (atomic_ctx()) {          /* panic screen: fully polled, no sleeping */
        wait_idle();
        for (int i = 0; i < n; i++)
            send_rect_polled(&b[i]);
        return 0;
    }
    submit(b, n, false);
    return 0;
}

static int st_show(const u16 *px)
{
    if (!px)
        return -CZ_EINVAL;
    if (atomic_ctx() || raw_on || state != ST_ON)
        return -CZ_EAGAIN;
    wait_not_busy();
    if (raw_on || state != ST_ON)     /* while we waited */
        return -CZ_EAGAIN;
    job[0] = (band_t){ 0, 0, W, H };
    job_n = 1;
    job_px = px;
    set_strips(&job[0]);
    shown = true;
    shows++;
    busy = true;
    cz_sem_post(&job_sem);
    cz_yield();                       /* as in submit() */
    return 0;
}

static void st_set_backlight(int percent)
{
    bl_percent = CZ_CLAMP(percent, 0, 100);
    if (!atomic_ctx())
        apply_backlight();
}

static void st_set_power(bool on)
{
    want_on = on;
    if (atomic_ctx())
        return;
    cz_mutex_lock(&pwr_lock);
    /* act on the latest request (callers queued on the lock may be stale);
     * during INIT the worker applies want_on when the panel is up */
    if (state != ST_INIT && want_on != (state == ST_ON)) {
        if (want_on)
            panel_wake();
        else
            panel_sleep();
    }
    cz_mutex_unlock(&pwr_lock);
}

static const cz_display_ops_t st_ops = {
    .name = "st7789",
    .flush = st_flush,
    .wait_idle = wait_idle,
    .set_backlight = st_set_backlight,
    .set_power = st_set_power,
    .show = st_show,
};

bool cz_st7789_active(void) { return active; }
u32 cz_st7789_shows(void) { return shows; }

#ifdef CZ_HOST_TEST
void st7789_test_reenable_dma(void) { dma_ok = true; dma_fails = 0; }
#endif

void cz_st7789_get_stats(cz_display_stats_t *st)
{
    *st = stats;
    st->backend = "st7789";
    st->state = state;
    st->backlight_permille = bl_applied;
}

int cz_st7789_init(void)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        return 0;
    shadow = cz_malloc(W * H * 2);
    if (!shadow) {
        CZ_LOGE(TAG, "out of memory");
        return -CZ_ENOMEM;
    }
    cz_sem_init(&job_sem, 0);
    cz_sem_init(&dma_sem, 0);
    cz_waitq_init(&idle_wq);
    cz_mutex_init(&bus_lock);
    cz_mutex_init(&pwr_lock);
    cz_mutex_init(&bl_lock);
    cz_gpio_fsel(CZ_LCD_GPIO_DC, CZ_GPIO_OUT);
    cz_gpio_pull(CZ_LCD_GPIO_DC, CZ_PULL_NONE);
    dc(false);

    /* splash: rendered into the shadow (= what the panel will show) and queued
     * now, so the worker can push it right after the panel init sequence. */
    cz_display_splash_render(shadow, NULL);
    band_t full = { 0, 0, W, H };
    set_job(&full, 1);
    busy = true;
    state = ST_INIT;
    active = true;
    /* The HAL applies its stored brightness here; it stays dark until DISPON. */
    cz_display_register_backend(&st_ops);
    if (!cz_thread_create("lcd", lcd_worker, NULL, 16 * 1024, CZ_PRIO_HIGH)) {
        CZ_LOGE(TAG, "cannot start worker");
        return -CZ_ENOMEM;
    }
    return 0;
}
#ifndef CZ_HOST_TEST
CZ_INIT(cz_st7789_init, CZ_INIT_DRIVER);
#endif
