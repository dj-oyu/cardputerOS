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
 *  - changed pixels are packed into a DMA-safe `staging` buffer, byte-swapped
 *    to the panel's big-endian RGB565 on the way (the RAMCTRL little-endian
 *    mode is documented for the 8/9-bit parallel bus only; build with
 *    -DST7789_RAM_LITTLE_ENDIAN=1 to try it on the serial bus).
 *  - the "lcd" worker thread sends CASET/RASET/RAMWR (polled, 11 bytes at
 *    <= 10 MHz like every command) and then the pixels with SPI DMA at full
 *    speed, sleeping on a semaphore meanwhile so the CPU can WFI.  A DMA that
 *    fails is detected and the band resent polled (see DMA_LATE_MS).
 *    flush() returns once the pixels are staged; the next flush waits for
 *    the previous transfer only after packing into the alternate buffer.
 *  - show() sends a whole picture from the caller's memory instead: no shadow,
 *    no staging, no byte swap.  The panel swaps (RAMCTRL ENDIAN), switched for
 *    each job, so commands, flushes and DMA chains find the order they expect.
 *    The shadow is then not what the panel shows: the next flush sends all.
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
#ifndef ST7789_RAM_LITTLE_ENDIAN
#define ST7789_RAM_LITTLE_ENDIAN 0
#endif
/* Settle time after SLPOUT before DISPON on wake (datasheet: 5 ms before the
 * next command, 120 ms before SLPIN; the vendor driver waits 120 ms). */
#ifndef ST7789_WAKE_MS
#define ST7789_WAKE_MS 120
#endif
#define ST7789_SLEEP_GAP_MS 120   /* min. SLPIN <-> SLPOUT distance (datasheet) */
/* One cz_spi_write_dma per band: the soc driver splits long transfers into
 * DLEN-sized DMA chunks itself and keeps CS low across them, so a single
 * call means a single completion wakeup.  The cap only bounds a call. */
#define DMA_CHUNK       (W * H * 2u)
#define MAX_BANDS       8
#define SPLIT_GAP_BYTES 384       /* split a band when the unchanged rows in    */
                                  /* between would cost more than this to resend */
#define STAGING_BYTES   (W * H * 2 + MAX_BANDS * 64)
#define DMA_TIMEOUT_MS  500
/* SPI DMA has never run on the real board.  A transfer that does not complete
 * (no callback within DMA_TIMEOUT_MS -> cz_spi_abort) or completes far too
 * late (the soc's own watchdog aborts at ~2x wire time + 200 ms and still
 * calls done(), which carries no result) is resent polled, so the panel shows
 * the right pixels; after DMA_MAX_FAILS failures in a row DMA is given up for
 * good ("lcd" shows errors, the log says why).  Polled = CPU-bound but works. */
#define DMA_LATE_MS     150       /* > this beyond the wire time = failed     */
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
#if ST7789_RAM_LITTLE_ENDIAN
    ST_RAMCTRL,   2, 0x00, 0xF8,                    /* ENDIAN = 1 (LSB first) */
#endif
    ST_INVON,     0,                                /* IPS panel: inverted */
};

enum { ST_INIT = 0, ST_ON = 1, ST_OFF = 2 };

typedef struct {
    i16 x0, y0, x1, y1;   /* [x0,x1) x [y0,y1) */
    u32 off;              /* byte offset in staging */
} band_t;

/* SPI mode 0 (the overlay sets neither spi-cpol nor spi-cpha), CE0 = GPIO8. */
static cz_spi_cfg_t spi_cfg = { .hz = ST7789_SPI_HZ, .mode = 0, .cs = CZ_LCD_SPI_CS };
static const cz_spi_cfg_t spi_cmd_cfg = {
    .hz = ST7789_CMD_HZ < ST7789_SPI_HZ ? ST7789_CMD_HZ : ST7789_SPI_HZ, .mode = 0, .cs = CZ_LCD_SPI_CS };

static u16 *shadow;                 /* what the panel RAM shows (native u16) */
static u8  *staging;                /* DMA-safe, panel byte order            */
static u8 *spare;                   /* lazy second slot for overlapping flushes */
static bool packing;                /* a producer owns spare until DMA retires */
static volatile int state = ST_INIT;
static bool want_on = true;
static bool panel_lit;              /* DISPON done and not going to sleep    */
static volatile bool busy;          /* staging owned by a queued/running job */
static band_t job[MAX_BANDS];
static int job_n;
static const u8 *job_px;            /* show(): the picture, not in staging   */
static bool little = ST7789_RAM_LITTLE_ENDIAN;  /* the panel's RAMCTRL now   */
static u32 shows;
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

static bool clip(const cz_rect_t *r, cz_rect_t *c)
{
    c->x0 = CZ_CLAMP(r->x0, 0, W); c->x1 = CZ_CLAMP(r->x1, 0, W);
    c->y0 = CZ_CLAMP(r->y0, 0, H); c->y1 = CZ_CLAMP(r->y1, 0, H);
    return c->x0 < c->x1 && c->y0 < c->y1;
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

static void dma_done(void *arg) { cz_sem_post(&dma_sem); }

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
static bool send_pixels(const u8 *p, size_t len)
{
    dc(true);
    while (len) {
        size_t n = CZ_MIN(len, (size_t)DMA_CHUNK);
        int r = -CZ_ENOSYS;
        if (dma_ok) {
            while (cz_sem_wait(&dma_sem, 0) == 0)   /* drop a stale completion */
                ;
            r = cz_spi_write_dma(&spi_cfg, p, n, dma_done, NULL);
        }
        if (r == 0) {
            stats.dma_chunks++;
            u64 t0 = cz_time_us();
            u64 wire_us = (u64)n * 8 * 1000000u / CZ_MAX(cz_spi_actual_hz(spi_cfg.hz), 1u);
            if (cz_sem_wait(&dma_sem, DMA_TIMEOUT_MS + (int)(wire_us / 1000)) < 0) {
                cz_spi_abort();                     /* stop it, free the bus */
                dma_failed("timeout", n);
                return false;
            }
            if (cz_time_us() - t0 > wire_us + DMA_LATE_MS * 1000u) {
                dma_failed("completed too late (aborted by the soc watchdog?)", n);
                return false;
            }
            dma_fails = 0;
        } else {
            if (dma_ok && r == -CZ_ENOSYS) {
                dma_ok = false;
                CZ_LOGW(TAG, "no SPI DMA, using polled transfers");
            } else if (dma_ok) {
                dma_failed("start failed", n);
            }
            spi_tx(p, n);
        }
        p += n;
        len -= n;
    }
    return true;
}

/* ---- pixel staging ---------------------------------------------------------- */
static void stage_row(u8 *dst, const u16 *src, int n)
{
#if ST7789_RAM_LITTLE_ENDIAN
    memcpy(dst, src, (size_t)n * 2);
#else
    int i = 0;
    for (; i + 4 <= n; i += 4, dst += 8) {   /* 4 pixels at a time (rev16) */
        u64 v;
        memcpy(&v, src + i, 8);
        v = ((v & 0x00FF00FF00FF00FFull) << 8) | ((v >> 8) & 0x00FF00FF00FF00FFull);
        memcpy(dst, &v, 8);
    }
    for (; i < n; i++, dst += 2) {
        u16 v = (u16)((src[i] << 8) | (src[i] >> 8));
        memcpy(dst, &v, 2);
    }
#endif
}

static size_t band_bytes(const band_t *b) { return (size_t)(b->x1 - b->x0) * (b->y1 - b->y0) * 2; }

/* Pack the bands' pixels from the shadow into staging (caller owns staging). */
static int pack_bands(u8 *dst, band_t *out, const band_t *b, int n)
{
    size_t total = 0;
    for (int i = 0; i < n; i++)
        total += CZ_ALIGN_UP(band_bytes(&b[i]), 64);
    band_t merged;
    if (total > STAGING_BYTES) {   /* overlapping pending rects: send the union */
        merged = b[0];
        for (int i = 1; i < n; i++) {
            merged.x0 = CZ_MIN(merged.x0, b[i].x0); merged.y0 = CZ_MIN(merged.y0, b[i].y0);
            merged.x1 = CZ_MAX(merged.x1, b[i].x1); merged.y1 = CZ_MAX(merged.y1, b[i].y1);
        }
        b = &merged;
        n = 1;
    }
    u32 off = 0;
    for (int i = 0; i < n; i++) {
        out[i] = b[i];
        out[i].off = off;
        int w = b[i].x1 - b[i].x0;
        u8 *d = dst + off;
        for (int y = b[i].y0; y < b[i].y1; y++, d += w * 2)
            stage_row(d, shadow + y * W + b[i].x0, w);
        off += (u32)CZ_ALIGN_UP(band_bytes(&b[i]), 64);
    }
    return n;
}

static void stage_job(const band_t *b, int n)
{
    job_n = pack_bands(staging, job, b, n);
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
        out[n++] = (band_t){ (i16)l, (i16)y, (i16)(r + 1), (i16)(y + 1), 0 };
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
        out[i] = (band_t){ (i16)pending[i].x0, (i16)pending[i].y0, (i16)pending[i].x1, (i16)pending[i].y1, 0 };
    npending = 0;
    return n;
}

/* ---- jobs -------------------------------------------------------------------- */
static void run_job(void)
{
    u64 t0 = cz_time_us();
    cz_mutex_lock(&bus_lock);
    set_little(job_px || ST7789_RAM_LITTLE_ENDIAN);
    for (int i = 0; i < job_n; i++) {
        const band_t *b = &job[i];
        const u8 *px = job_px ? job_px : staging + b->off;
        set_window(b->x0, b->y0, b->x1, b->y1);
        if (!send_pixels(px, band_bytes(b))) {
            set_window(b->x0, b->y0, b->x1, b->y1);   /* DMA failed: again, polled */
            dc(true);
            spi_tx(px, band_bytes(b));
        }
        stats.rects_sent++;
        stats.pixels_sent += (u64)(b->x1 - b->x0) * (b->y1 - b->y0);
    }
    cz_mutex_unlock(&bus_lock);
    job_n = 0;
    job_px = NULL;
    stats.busy_us += cz_time_us() - t0;
}

static void wait_not_busy(void)
{
    cz_wait_event(&idle_wq, !busy, -1);
}

/* Stage bands and hand them to the worker.  Waits for the previous job. */
static void submit(const band_t *b, int n, bool force)
{
    /* Keep the live descriptors and pixels immutable while the worker
     * sleeps on SPI. Reserve at most one spare, only for contention.
     * Another producer can update shadow while this one waits. In that
     * case repack from the latest shadow instead of replaying stale pixels. */
    band_t next[MAX_BANDS];
    int ready = 0;
    u32 generation = stats.flushes;
    if (busy && !force && !job_px && !packing) {
        packing = true;
        if (!spare) spare = cz_dma_alloc(STAGING_BYTES, 64);
        if (spare) ready = pack_bands(spare, next, b, n);
        else packing = false;
    }
    wait_not_busy();
    if (ready) packing = false;
    if (state != ST_ON && !force) {   /* panel went to sleep while we waited */
        for (int i = 0; i < n; i++)
            pending_add(&b[i]);
        return;
    }
    if (ready && generation == stats.flushes) {
        u8 *old = staging;
        staging = spare;
        spare = old;
        memcpy(job, next, ready * sizeof(*job));
        job_n = ready;
    } else {
        stage_job(b, n);
    }
    busy = true;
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
        little = !ST7789_RAM_LITTLE_ENDIAN;  /* force RAMCTRL over the wire */
        set_little(ST7789_RAM_LITTLE_ENDIAN);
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
    run_job();                   /* the splash, staged by cz_st7789_init */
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
        stage_job(b, n);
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
    set_little(ST7789_RAM_LITTLE_ENDIAN);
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
    band_t b = { 0, 0, W, H, 0 };   /* the panel shows the chain's frame:  */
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

void cz_st7789_raw_spi(cz_spi_cfg_t *data, u32 *cmd_hz)
{
    *data = spi_cfg;
    *cmd_hz = spi_cmd_cfg.hz;
}

static void send_rect_polled(const band_t *b)
{
    u8 buf[512];
    set_little(ST7789_RAM_LITTLE_ENDIAN);
    set_window(b->x0, b->y0, b->x1, b->y1);
    dc(true);
    for (int y = b->y0; y < b->y1; y++)
        for (int x = b->x0; x < b->x1; x += 256) {
            int n = CZ_MIN(256, b->x1 - x);
            stage_row(buf, shadow + y * W + x, n);
            spi_tx(buf, (size_t)n * 2);
        }
}

static int st_flush(const u16 *fb, const cz_rect_t *r)
{
    cz_rect_t c;
    band_t b[MAX_BANDS];
    if (!clip(r, &c))
        return 0;
    stats.flushes++;
    int n = diff_update(fb, &c, b, MAX_BANDS);
    if (shown && !raw_on) {       /* the panel has something else everywhere */
        shown = false;
        b[0] = (band_t){ 0, 0, W, H, 0 };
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
    job[0] = (band_t){ 0, 0, W, H, 0 };
    job_n = 1;
    job_px = (const u8 *)px;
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
    staging = cz_dma_alloc(STAGING_BYTES, 64);
    if (!shadow || !staging) {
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

    /* splash: rendered into the shadow (= what the panel will show) and staged
     * now, so the worker can push it right after the panel init sequence. */
    cz_display_splash_render(shadow, NULL);
    band_t full = { 0, 0, W, H, 0 };
    stage_job(&full, 1);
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
