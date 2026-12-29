/* Host unit test of drivers/display/st7789.c through the real display HAL
 * (kernel/hal/hal.c) with mock SPI/GPIO/DMA/PWM (mock_hw.c) and a mock
 * cooperative kernel (mock_kernel.c).
 *
 * The recorded SPI byte stream is replayed into a small ST7789 model (RAM,
 * window, sleep/display state, 120 ms rules), so the checks are about what
 * the panel would really show, plus exact command sequences/timing.     */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/soc.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <cz/display_lcd.h>
#include "display_priv.h"
#include "mock.h"

#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT
#define YOFF CZ_LCD_Y_OFFSET
#define ST7789_WAKE_MS_EXPECTED 120   /* SLPOUT -> DISPON on wake */

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- vendor command blob (copy of cardputerzero,st7789v_lcd.bin) ---------- */
static const u8 vendor_blob_copy[] = {
    'M','I','P','I',' ','D','B','I',0,0,0,0,0,0,0,1,
    0x11,0x00, 0x00,0x01,0x78, 0x3a,0x01,0x55, 0x36,0x01,0xa0,
    0xb2,0x05,0x05,0x05,0x00,0x33,0x33, 0xb7,0x01,0x75, 0xc2,0x02,0x01,0xff,
    0xc3,0x01,0x13, 0xc4,0x01,0x20, 0xbb,0x01,0x22, 0xc5,0x01,0x20, 0xd0,0x02,0xa4,0xa1,
    0xe0,0x0e,0xd0,0x05,0x0a,0x09,0x08,0x05,0x2e,0x44,0x45,0x0f,0x17,0x16,0x2b,0x33,
    0xe1,0x0e,0xd0,0x05,0x0a,0x09,0x08,0x05,0x2e,0x43,0x45,0x0f,0x16,0x16,0x2b,0x33,
    0x21,0x00, 0x29,0x00,
};
#define VENDOR_BLOB "tools/cache/ref/m5stack-linux-dtoverlays/modules/st7789v-1.0/cardputerzero,st7789v_lcd.bin"

typedef struct { u8 cmd; u8 n; u8 p[16]; } rec_t;
static rec_t vendor_cfg[32];   /* blob records minus SLPOUT / delay / DISPON */
static int nvendor_cfg;

static void load_vendor_blob(void)
{
    static u8 buf[512];
    const u8 *b = vendor_blob_copy;
    size_t len = sizeof(vendor_blob_copy);
    FILE *f = fopen(VENDOR_BLOB, "rb");
    if (f) {
        len = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        b = buf;
        CHECK(len == sizeof(vendor_blob_copy) && !memcmp(buf, vendor_blob_copy, len), "vendor blob changed");
    } else {
        printf("  (vendor blob not found, using the embedded copy)\n");
    }
    CHECK(!memcmp(b, "MIPI DBI\0\0\0\0\0\0\0", 15) && b[15] == 1, "blob magic/version");
    for (size_t i = 16; i + 1 < len; i += 2 + b[i + 1]) {
        u8 c = b[i], n = b[i + 1];
        if (c == 0x11 || c == 0x29 || (c == 0x00 && n == 1))
            continue;
        rec_t *r = &vendor_cfg[nvendor_cfg++];
        r->cmd = c;
        r->n = n;
        memcpy(r->p, &b[i + 2], n);
    }
}

/* ---- decoded command stream ------------------------------------------------- */
typedef struct {
    u8 cmd;
    size_t n;         /* parameter/data bytes                     */
    u8 p[16];         /* first parameter bytes                    */
    double t;         /* when the command byte was sent           */
    int first_xfer;   /* index of the command's transfer          */
    int dma_chunks;   /* data transfers done by DMA               */
    int polled_data;  /* data transfers done polled               */
} cmd_t;
static cmd_t cmds[8192];

static int decode(int from, int to)
{
    int n = 0;
    for (int i = from; i < to; i++) {
        xfer_t *x = &mock_xfers[i];
        if (x->dc == 0) {
            for (size_t k = 0; k < x->len && n < 8192; k++)
                cmds[n++] = (cmd_t){ .cmd = x->data[k], .t = x->t_ms, .first_xfer = i };
        } else if (n > 0) {
            cmd_t *c = &cmds[n - 1];
            for (size_t k = 0; k < x->len && c->n + k < sizeof(c->p); k++)
                c->p[c->n + k] = x->data[k];
            c->n += x->len;
            if (x->dma) c->dma_chunks++; else c->polled_data++;
        }
    }
    return n;
}

/* concatenated data bytes of the command whose command byte is in xfer `ci` */
static size_t cmd_data(int ci, u8 *out, size_t max)
{
    size_t n = 0;
    for (int i = ci + 1; i < mock_nxfers && mock_xfers[i].dc == 1; i++) {
        size_t k = CZ_MIN(mock_xfers[i].len, max - n);
        memcpy(out + n, mock_xfers[i].data, k);
        n += k;
    }
    return n;
}

/* ---- ST7789 model ---------------------------------------------------------------- */
static struct {
    u16 ram[240][320];          /* MV space: [RASET row][CASET column] */
    int colmod, madctl, little, inv, sleeping, disp_on;
    int xs, xe, ys, ye, cx, cy, writing, have_hi;
    u8 hi, cur, par[16];
    int npar;
    int processed;
    long ramwr_asleep, overflow, bad_window;
    double t_slpout, t_slpin;
    int gap_violations, dispon_count;
    u16 at_dispon[H][W];
} P;

static void model_reset(void)
{
    memset(&P, 0, sizeof(P));
    P.colmod = 0x66;
    P.sleeping = 1;
    P.t_slpout = P.t_slpin = -1e9;
}

static void model_cmd(u8 c, double t)
{
    P.cur = c;
    P.npar = 0;
    P.writing = 0;
    switch (c) {
    case 0x01: P.little = 0; P.colmod = 0x66; P.madctl = 0; P.inv = 0; P.sleeping = 1; P.disp_on = 0;
               P.xs = 0; P.xe = 239; P.ys = 0; P.ye = 319; break;
    case 0x10: if (t - P.t_slpout < 120) P.gap_violations++;
               P.sleeping = 1; P.t_slpin = t; break;
    case 0x11: if (P.sleeping && t - P.t_slpin < 120) P.gap_violations++;
               P.sleeping = 0; P.t_slpout = t; break;
    case 0x20: P.inv = 0; break;
    case 0x21: P.inv = 1; break;
    case 0x28: P.disp_on = 0; break;
    case 0x29:
        P.disp_on = 1;
        P.dispon_count++;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                P.at_dispon[y][x] = P.ram[y + YOFF][x];
        break;
    case 0x2C:
        P.writing = 1;
        P.cx = P.xs;
        P.cy = P.ys;
        P.have_hi = 0;
        break;
    }
}

static void model_data(u8 b)
{
    if (P.cur == 0x2C && P.writing) {
        if (!P.have_hi) { P.hi = b; P.have_hi = 1; return; }
        P.have_hi = 0;
        if (P.cy > P.ye) { P.overflow++; return; }
        if (P.sleeping) P.ramwr_asleep++;
        if (P.cy < 240 && P.cx < 320)
            P.ram[P.cy][P.cx] = P.little ? (u16)(b << 8 | P.hi) : (u16)(P.hi << 8 | b);
        if (++P.cx > P.xe) { P.cx = P.xs; P.cy++; }
        return;
    }
    if (P.npar < 16)
        P.par[P.npar] = b;
    P.npar++;
    if (P.cur == 0x2A && P.npar == 4) {
        P.xs = P.par[0] << 8 | P.par[1]; P.xe = P.par[2] << 8 | P.par[3];
        if (P.xs > P.xe || P.xe >= W) P.bad_window++;
    } else if (P.cur == 0x2B && P.npar == 4) {
        P.ys = P.par[0] << 8 | P.par[1]; P.ye = P.par[2] << 8 | P.par[3];
        if (P.ys > P.ye || P.ys < YOFF || P.ye >= YOFF + H) P.bad_window++;
    } else if (P.cur == 0xB0 && P.npar == 2) {
        CHECK(P.par[0] == 0x00 && (b & 0xF7) == 0xF0, "RAMCTRL %02x %02x", P.par[0], b);
        P.little = b >> 3 & 1;
    } else if (P.cur == 0x36 && P.npar == 1) {
        P.madctl = b;
    } else if (P.cur == 0x3A && P.npar == 1) {
        P.colmod = b;
    }
}

static void model_sync(void)
{
    for (; P.processed < mock_nxfers; P.processed++) {
        xfer_t *x = &mock_xfers[P.processed];
        if (!x->data)
            break;   /* DMA still running */
        for (size_t k = 0; k < x->len; k++) {
            if (x->dc == 0)
                model_cmd(x->data[k], x->t_ms);
            else
                model_data(x->data[k]);
        }
    }
}

static int visible_mismatch(const u16 *fb, const char *what)
{
    int bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (P.ram[y + YOFF][x] != fb[y * W + x]) {
                if (!bad)
                    printf("  %s: first mismatch at (%d,%d): panel %04x, expected %04x\n", what, x, y,
                           P.ram[y + YOFF][x], fb[y * W + x]);
                bad++;
            }
    return bad;
}

/* windows (logical rects) opened since xfer index `from` */
static int windows_since(int from, cz_rect_t *out, int max)
{
    int n = decode(from, mock_nxfers), k = 0;
    cz_rect_t cur = { 0 };
    for (int i = 0; i < n; i++) {
        if (cmds[i].cmd == 0x2A && cmds[i].n >= 4) {
            cur.x0 = cmds[i].p[0] << 8 | cmds[i].p[1];
            cur.x1 = (cmds[i].p[2] << 8 | cmds[i].p[3]) + 1;
        } else if (cmds[i].cmd == 0x2B && cmds[i].n >= 4) {
            cur.y0 = (cmds[i].p[0] << 8 | cmds[i].p[1]) - YOFF;
            cur.y1 = (cmds[i].p[2] << 8 | cmds[i].p[3]) + 1 - YOFF;
        } else if (cmds[i].cmd == 0x2C && k < max) {
            out[k++] = cur;
        }
    }
    return k;
}

static u32 rng = 12345;
static u16 rnd16(void) { rng = rng * 1103515245u + 12345u; return (u16)(rng >> 8); }
static void fill_random(u16 *fb) { for (int i = 0; i < W * H; i++) fb[i] = rnd16(); }

static int count_cmd(int n, u8 c) { int k = 0; for (int i = 0; i < n; i++) k += cmds[i].cmd == c; return k; }
static int find_cmd(int n, u8 c, int start) { for (int i = start; i < n; i++) if (cmds[i].cmd == c) return i; return -1; }
static int last_pwm(void) { return mock_npwm ? mock_pwm[mock_npwm - 1].permille : -1; }

static u16 fb[W * H], fb2[W * H], splash[W * H];

/* ======================================================================== */
static void test_boot(void)
{
    printf("boot: init sequence, splash, backlight\n");
    double t0 = mock_now_ms();
    CHECK(cz_st7789_init() == 0, "init failed");
    CHECK(mock_dc_fsel == CZ_GPIO_OUT, "GPIO25 not an output");
    CHECK(mock_nxfers == 0, "SPI traffic inside the init call (should run in the worker)");
    CHECK(mock_npwm >= 1 && mock_pwm[0].permille == 0, "backlight must be forced off before the panel is up");
    double t_init = mock_now_ms() - t0;
    CHECK(t_init < 20, "init call took %.1f ms", t_init);

    /* a flush while the panel is still initialising is queued (pending) */
    memcpy(fb, splash, sizeof(fb));
    for (int y = 140; y < 150; y++)
        for (int x = 0; x < 50; x++)
            fb[y * W + x] = 0x07E0;
    cz_rect_t early = { 0, 140, 50, 150 };
    CHECK(cz_display_flush(fb, &early) == 0, "early flush");

    cz_display_wait_idle();
    model_sync();
    int n = decode(0, mock_nxfers);
    int i = 0;
    CHECK(n > 3 && cmds[0].cmd == 0x01 && cmds[0].n == 0, "first command must be SWRESET");
    CHECK(cmds[1].cmd == 0x11 && cmds[1].n == 0, "then SLPOUT");
    CHECK(cmds[1].t - cmds[0].t >= 4.9, "SLPOUT %.1f ms after SWRESET (need >= 5)", cmds[1].t - cmds[0].t);
    CHECK(cmds[2].t - cmds[1].t >= 4.9, "config %.1f ms after SLPOUT (need >= 5)", cmds[2].t - cmds[1].t);
    i = 2;
    for (int r = 0; r < nvendor_cfg; r++, i++) {
        CHECK(cmds[i].cmd == vendor_cfg[r].cmd && cmds[i].n == vendor_cfg[r].n &&
              !memcmp(cmds[i].p, vendor_cfg[r].p, vendor_cfg[r].n),
              "config record %d: got cmd %02x n=%zu, vendor %02x n=%u", r, cmds[i].cmd, cmds[i].n,
              vendor_cfg[r].cmd, vendor_cfg[r].n);
    }
    CHECK(P.madctl == 0xA0 && P.colmod == 0x55 && P.inv == 1, "madctl %02x colmod %02x inv %d", P.madctl, P.colmod, P.inv);
    CHECK(cmds[i].cmd == 0xB0 && cmds[i].n == 2 && cmds[i].p[1] == 0xF8, "little-endian pixels: sent from memory as it is");
    i++;
    /* splash window: whole screen at RAM rows 35..204 */
    CHECK(cmds[i].cmd == 0x2A && cmds[i].n == 4 && !memcmp(cmds[i].p, "\x00\x00\x01\x3f", 4), "CASET 0..319");
    CHECK(cmds[i + 1].cmd == 0x2B && cmds[i + 1].n == 4 && !memcmp(cmds[i + 1].p, "\x00\x23\x00\xcc", 4), "RASET 35..204");
    CHECK(cmds[i + 2].cmd == 0x2C && cmds[i + 2].n == W * H * 2, "RAMWR with %zu bytes", cmds[i + 2].n);
    CHECK(cmds[i + 2].dma_chunks == 1 && cmds[i + 2].polled_data == 0, "splash sent by one DMA (%d chunks, %d polled)",
          cmds[i + 2].dma_chunks, cmds[i + 2].polled_data);
    static u8 data[W * H * 2];
    size_t dn = cmd_data(cmds[i + 2].first_xfer, data, sizeof(data));
    int bad = 0;
    for (int k = 0; k < W * H && 2 * k + 1 < (int)dn; k++)
        bad += data[2 * k + 1] != (fb[k] >> 8) || data[2 * k] != (fb[k] & 0xFF);   /* with the early flush: newer is fine */
    CHECK(dn == sizeof(data) && bad == 0, "splash pixels: %d wrong (little-endian RGB565 expected)", bad);
    CHECK(cmds[i + 3].cmd == 0x29, "DISPON after the splash");
    double t_dispon = cmds[i + 3].t;
    int on_idx = -1;
    for (int k = 0; k < mock_npwm; k++)
        if (mock_pwm[k].permille > 0) { on_idx = k; break; }
    CHECK(on_idx >= 0 && mock_pwm[on_idx].t_ms >= t_dispon, "backlight on only after DISPON");
    CHECK(on_idx >= 0 && mock_pwm[on_idx].permille == cz_display_bl_permille(60), "default 60%% -> %d",
          on_idx >= 0 ? mock_pwm[on_idx].permille : -1);
    double t_lit = on_idx >= 0 ? mock_pwm[on_idx].t_ms - t0 : 1e9;
    printf("  splash lit %.1f ms after cz_st7789_init (SPI 60 MHz)\n", t_lit);
    CHECK(t_lit < 60, "splash visible after %.1f ms", t_lit);

    /* settle pass: SLPOUT again >= 120 ms after SWRESET, config again, DISPON */
    int s2 = find_cmd(n, 0x11, i + 4);
    CHECK(s2 > 0 && cmds[s2].t - cmds[0].t >= 120, "second SLPOUT %.1f ms after SWRESET", s2 > 0 ? cmds[s2].t - cmds[0].t : -1);
    CHECK(s2 > 0 && cmds[s2 + 1].cmd == vendor_cfg[0].cmd && cmds[s2 + 1].t - cmds[s2].t >= 4.9, "config after 2nd SLPOUT");
    CHECK(count_cmd(n, 0x29) == 2 && count_cmd(n, 0x01) == 1, "DISPON x2, SWRESET x1");
    /* the early flush was applied after init: exactly its rect */
    cz_rect_t win[16];
    int nw = windows_since(cmds[s2].first_xfer, win, 16);
    CHECK(nw == 1 && win[0].x0 == 0 && win[0].y0 == 140 && win[0].x1 == 50 && win[0].y1 == 150,
          "early flush window (%d windows)", nw);
    CHECK(visible_mismatch(fb, "after boot") == 0, "panel content after boot");
    CHECK(P.gap_violations == 0 && P.overflow == 0 && P.bad_window == 0, "protocol");
    /* SPI rates as in Linux' mipi_dbi: commands + parameters <= 10 MHz, pixels (DMA) at full speed */
    int slow_bad = 0, fast_bad = 0;
    for (int k = 0; k < mock_nxfers; k++) {
        if (mock_xfers[k].dma)
            fast_bad += mock_xfers[k].hz != CZ_LCD_SPI_HZ;
        else
            slow_bad += mock_xfers[k].hz > 10000000;
    }
    CHECK(slow_bad == 0 && fast_bad == 0, "SPI rates: %d command transfers > 10 MHz, %d pixel DMAs not at %u Hz",
          slow_bad, fast_bad, (unsigned)CZ_LCD_SPI_HZ);
    cz_display_stats_t st;
    cz_display_get_stats(&st);
    CHECK(st.backend && !strcmp(st.backend, "st7789") && st.state == 1, "stats backend/state");
}

static void test_byte_order_and_rects(void)
{
    printf("partial updates: windows, offsets, byte order, clipping\n");
    static const cz_rect_t rects[] = {
        { 10, 20, 50, 60 }, { 0, 0, 1, 1 }, { 319, 169, 320, 170 }, { 300, 160, 320, 170 },
        { 0, 0, 320, 1 }, { 5, 100, 6, 170 }, { 0, 0, 320, 170 }, { 123, 7, 124, 140 },
    };
    for (size_t r = 0; r < CZ_ARRAY_SIZE(rects); r++) {
        const cz_rect_t *rc = &rects[r];
        for (int y = rc->y0; y < rc->y1; y++)
            for (int x = rc->x0; x < rc->x1; x++)
                fb[y * W + x] = (u16)(0x1234 + r * 0x1111 + (x ^ y));   /* differs from before */
        int mark = mock_nxfers;
        cz_display_flush(fb, rc);
        cz_display_wait_idle();
        model_sync();
        cz_rect_t win[16];
        int nw = windows_since(mark, win, 16);
        /* even columns: DMA moves two pixels at a time */
        CHECK(nw == 1 && win[0].x0 == (rc->x0 & ~1) && win[0].y0 == rc->y0 && win[0].x1 == ((rc->x1 + 1) & ~1) && win[0].y1 == rc->y1,
              "rect %zu: %d windows, first (%d,%d)-(%d,%d)", r, nw, win[0].x0, win[0].y0, win[0].x1, win[0].y1);
        CHECK(visible_mismatch(fb, "rect") == 0, "rect %zu content", r);
    }
    /* raw byte order: pixel 0x1234 at (8,3) -> 0x34 0x12 on the wire, the panel swaps */
    fb[3 * W + 8] = 0x1234;
    fb[3 * W + 9] = 0xABCD;
    int mark = mock_nxfers;
    cz_rect_t r2 = { 8, 3, 10, 4 };
    cz_display_flush(fb, &r2);
    cz_display_wait_idle();
    int n = decode(mark, mock_nxfers);
    int k = find_cmd(n, 0x2C, 0);
    CHECK(k >= 0 && cmds[k].n == 4 && !memcmp(cmds[k].p, "\x34\x12\xcd\xab", 4) && P.little, "byte order %02x %02x %02x %02x",
          cmds[k].p[0], cmds[k].p[1], cmds[k].p[2], cmds[k].p[3]);
    model_sync();
    /* clipping: out-of-range rect, two changed corners -> two small windows */
    fb[0] ^= 0xFFFF;
    fb[W * H - 1] ^= 0xFFFF;
    mark = mock_nxfers;
    cz_rect_t big = { -10, -10, 400, 400 };
    cz_display_flush(fb, &big);
    cz_display_wait_idle();
    model_sync();
    cz_rect_t win[16];
    int nw = windows_since(mark, win, 16);
    CHECK(nw == 2 && win[0].x0 == 0 && win[0].y0 == 0 && win[0].x1 == 2 && win[0].y1 == 1 &&
          win[1].x0 == 318 && win[1].y0 == 169 && win[1].x1 == 320 && win[1].y1 == 170, "corner windows (%d)", nw);
    CHECK(visible_mismatch(fb, "corners") == 0, "corner content");
    /* empty / inverted rects send nothing */
    mark = mock_nxfers;
    cz_rect_t e1 = { 50, 50, 50, 60 }, e2 = { 60, 60, 10, 10 }, e3 = { 400, 0, 500, 10 };
    cz_display_flush(fb, &e1);
    cz_display_flush(fb, &e2);
    cz_display_flush(fb, &e3);
    cz_display_wait_idle();
    CHECK(mock_nxfers == mark, "empty rects caused SPI traffic");
}

static void test_diff(void)
{
    printf("diff: unchanged areas are never resent\n");
    cz_display_stats_t s0, s1;
    cz_display_get_stats(&s0);
    int mark = mock_nxfers;
    cz_display_flush(fb, NULL);   /* nothing changed */
    cz_display_wait_idle();
    cz_display_get_stats(&s1);
    CHECK(mock_nxfers == mark, "unchanged full flush sent %d transfers", mock_nxfers - mark);
    CHECK(s1.flushes_skipped == s0.flushes_skipped + 1, "skip counted");

    fb[45 * W + 123] ^= 0x0F0F;   /* one pixel */
    mark = mock_nxfers;
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    cz_rect_t win[16];
    int nw = windows_since(mark, win, 16);
    CHECK(nw == 1 && win[0].x0 == 122 && win[0].x1 == 124 && win[0].y0 == 45 && win[0].y1 == 46, "1-pixel window");
    int n = decode(mark, mock_nxfers);
    int k = find_cmd(n, 0x2C, 0);
    CHECK(k >= 0 && cmds[k].n == 4, "1 pixel = its pair, 4 bytes (got %zu)", k >= 0 ? cmds[k].n : 0);

    /* two distant changes -> two bands; two close narrow ones -> one band */
    for (int x = 10; x < 20; x++) fb[5 * W + x] ^= 0x1111;
    for (int x = 200; x < 210; x++) fb[150 * W + x] ^= 0x2222;
    mark = mock_nxfers;
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    nw = windows_since(mark, win, 16);
    CHECK(nw == 2 && win[0].y0 == 5 && win[0].y1 == 6 && win[0].x0 == 10 && win[0].x1 == 20 &&
          win[1].y0 == 150 && win[1].x0 == 200 && win[1].x1 == 210, "two bands (%d)", nw);
    for (int x = 10; x < 20; x++) { fb[5 * W + x] ^= 0x3333; fb[7 * W + x] ^= 0x3333; }
    mark = mock_nxfers;
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    nw = windows_since(mark, win, 16);
    CHECK(nw == 1 && win[0].y0 == 5 && win[0].y1 == 8 && win[0].x0 == 10 && win[0].x1 == 20, "merged band (%d)", nw);
    /* many scattered changes: never more than 8 windows, content still right */
    for (int y = 0; y < H; y += 9) fb[y * W + (y * 7) % W] ^= 0x5555;
    mark = mock_nxfers;
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    nw = windows_since(mark, win, 16);
    CHECK(nw >= 1 && nw <= 8, "scattered: %d windows", nw);
    CHECK(visible_mismatch(fb, "scattered") == 0, "scattered content");
}

static void test_async(void)
{
    printf("async: flush returns early, next flush waits, the shadow not touched during DMA\n");
    fill_random(fb);
    int mark = mock_nxfers;
    double t0 = mock_now_ms();
    cz_display_flush(fb, NULL);
    double t1 = mock_now_ms();
    CHECK(t1 - t0 < 5, "first flush took %.2f ms", t1 - t0);
    int done_dma = 0;
    for (int i = mark; i < mock_nxfers; i++)
        done_dma += mock_xfers[i].dma && mock_xfers[i].data;
    CHECK(done_dma == 0, "flush must return before the pixels are on the wire");
    memcpy(fb2, fb, sizeof(fb));
    fill_random(fb);   /* the caller may reuse its buffer at once */
    double t2 = mock_now_ms();
    cz_display_flush(fb, NULL);
    double t3 = mock_now_ms();
    double wire = W * H * 2 * 8 / 60e3;   /* ms at 60 MHz */
    printf("  flush #1 %.2f ms, flush #2 waited %.2f ms (one frame on the wire = %.1f ms)\n", t1 - t0, t3 - t2, wire);
    CHECK(t3 - t2 >= wire * 0.75, "second flush must wait for the first transfer");
    /* the first job must have shown fb2 completely before the second started */
    model_sync();
    CHECK(visible_mismatch(fb2, "frame 1") == 0, "frame 1 content");
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(fb, "frame 2") == 0, "frame 2 content");
    int n = decode(mark, mock_nxfers);
    int dma = 0;
    size_t total = 0;
    for (int i = mark; i < mock_nxfers; i++)
        if (mock_xfers[i].dma) { dma++; total += mock_xfers[i].len; }
    CHECK(dma == 2 && total == 2u * W * H * 2, "one DMA per frame: %d DMAs, total %zu", dma, total);
    CHECK(count_cmd(n, 0x2C) == 2, "two RAMWR");
}

static void test_backlight(void)
{
    printf("backlight: perceptual curve, 0%% = off\n");
    CHECK(cz_display_bl_permille(0) == 0 && cz_display_bl_permille(-5) == 0, "0 -> off");
    CHECK(cz_display_bl_permille(100) == 1000 && cz_display_bl_permille(150) == 1000, "100 -> 1000");
    CHECK(cz_display_bl_permille(1) >= 4, "1%% visible");
    int prev = 0, mono = 1;
    for (int p = 0; p <= 100; p++) {
        int v = cz_display_bl_permille(p);
        if (v < prev) mono = 0;
        prev = v;
    }
    CHECK(mono, "monotonic");
    CHECK(cz_display_bl_permille(50) == 184, "CIE L*=50 -> 18.4%% (got %d)", cz_display_bl_permille(50));
    printf("  1%%=%d 10%%=%d 25%%=%d 50%%=%d 60%%=%d 75%%=%d 100%%=%d permille\n", cz_display_bl_permille(1),
           cz_display_bl_permille(10), cz_display_bl_permille(25), cz_display_bl_permille(50),
           cz_display_bl_permille(60), cz_display_bl_permille(75), cz_display_bl_permille(100));
    cz_display_set_backlight(30);
    CHECK(last_pwm() == cz_display_bl_permille(30), "30%% -> %d", last_pwm());
    cz_display_set_backlight(0);
    CHECK(last_pwm() == 0, "0%% -> off");
    int npwm = mock_npwm;
    cz_display_set_backlight(0);
    CHECK(mock_npwm == npwm, "unchanged level must not rewrite the PWM");
    cz_display_set_backlight(50);
    CHECK(last_pwm() == 184, "50%%");
}

static void late_flusher(void *arg)
{
    /* The wake first waits out the 120 ms SLPIN->SLPOUT gap, sends what is
     * pending, then waits for the 120 ms settle time: land in the latter. */
    cz_sleep_ms(180);
    cz_display_flush(fb2, NULL);
}

static void test_sleep_wake(void)
{
    printf("power: sleep-in / wake sequences, no garbage on wake\n");
    model_sync();
    int mark = mock_nxfers, pwm_mark = mock_npwm;
    cz_display_set_power(false);
    int n = decode(mark, mock_nxfers);
    CHECK(n == 2 && cmds[0].cmd == 0x28 && cmds[1].cmd == 0x10, "sleep = DISPOFF, SLPIN (got %d cmds)", n);
    CHECK(mock_npwm == pwm_mark + 1 && last_pwm() == 0 && mock_pwm[pwm_mark].t_ms <= cmds[0].t,
          "backlight off before DISPOFF");
    CHECK(!cz_display_is_on(), "HAL state");
    cz_display_stats_t st;
    cz_display_get_stats(&st);
    CHECK(st.state == 2 && st.sleeps == 1, "stats state %d sleeps %u", st.state, st.sleeps);

    /* flushes while asleep: no SPI traffic at all, only remembered */
    mark = mock_nxfers;
    for (int y = 30; y < 40; y++) for (int x = 30; x < 60; x++) fb[y * W + x] = 0xF800;
    cz_display_flush(fb, NULL);
    for (int y = 100; y < 110; y++) for (int x = 250; x < 300; x++) fb[y * W + x] = 0x001F;
    cz_display_flush(fb, NULL);
    cz_display_set_backlight(80);   /* stored, not applied while off */
    cz_display_wait_idle();
    CHECK(mock_nxfers == mark, "SPI traffic while the panel sleeps");
    CHECK(last_pwm() == 0, "backlight stays off while asleep");

    model_sync();
    mark = mock_nxfers;
    pwm_mark = mock_npwm;
    cz_display_set_power(true);
    model_sync();
    n = decode(mark, mock_nxfers);
    int so = find_cmd(n, 0x11, 0), on = find_cmd(n, 0x29, 0);
    CHECK(so == 0 && on == n - 1, "wake = SLPOUT ... DISPON");
    CHECK(count_cmd(n, 0x2C) == 2, "both pending rects written before DISPON (%d RAMWR)", count_cmd(n, 0x2C));
    CHECK(on > 0 && cmds[on].t - cmds[so].t >= ST7789_WAKE_MS_EXPECTED - 0.1, "DISPON %.1f ms after SLPOUT",
          cmds[on].t - cmds[so].t);
    int bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            bad += P.at_dispon[y][x] != fb[y * W + x];
    CHECK(bad == 0, "panel RAM at DISPON differs from the latest frame in %d pixels", bad);
    CHECK(P.ramwr_asleep == 0, "pixels written while asleep: %ld", P.ramwr_asleep);
    CHECK(mock_npwm == pwm_mark + 1 && last_pwm() == cz_display_bl_permille(80) &&
          mock_pwm[mock_npwm - 1].t_ms >= cmds[on].t, "backlight restored (80%%) after DISPON");
    CHECK(cz_display_is_on(), "on again");

    /* immediate sleep again: SLPIN must respect 120 ms after SLPOUT */
    cz_display_set_power(false);
    model_sync();
    /* wake with a flush arriving during the settle time */
    memcpy(fb2, fb, sizeof(fb));
    for (int y = 0; y < 20; y++) for (int x = 0; x < W; x++) fb2[y * W + x] = 0xFFE0;
    cz_thread_create("late", late_flusher, NULL, 0, CZ_PRIO_NORMAL);
    mark = mock_nxfers;
    cz_display_set_power(true);
    cz_display_wait_idle();
    model_sync();
    bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            bad += P.at_dispon[y][x] != fb2[y * W + x];
    CHECK(bad == 0, "flush during the wake settle time shown at DISPON (%d px differ)", bad);
    CHECK(P.gap_violations == 0, "120 ms SLPIN/SLPOUT rule violated %d times", P.gap_violations);
    memcpy(fb, fb2, sizeof(fb));
    /* redundant calls are no-ops */
    mark = mock_nxfers;
    cz_display_set_power(true);
    CHECK(mock_nxfers == mark, "set_power(true) while on sends nothing");
    cz_display_get_stats(&st);
    CHECK(st.wakes == 2 && st.sleeps == 2, "wakes %u sleeps %u", st.wakes, st.sleeps);
}

static void test_panic_path(void)
{
    printf("panic path: IRQs masked -> synchronous polled flush\n");
    for (int x = 0; x < 40; x++) fb[80 * W + 100 + x] = 0x7777;
    int mark = mock_nxfers;
    mock_irq_masked = 1;
    cz_display_flush(fb, NULL);
    mock_irq_masked = 0;
    CHECK(mock_nxfers > mark, "nothing sent synchronously");
    for (int i = mark; i < mock_nxfers; i++)
        CHECK(!mock_xfers[i].dma, "DMA used with IRQs masked");
    model_sync();
    CHECK(visible_mismatch(fb, "panic flush") == 0, "panic flush content");
}

void st7789_test_reenable_dma(void);

/* Real-board insurance: a DMA that hangs or is aborted late must not leave
 * wrong pixels on the panel, and repeated failures switch to polled mode. */
static void test_dma_failure_fallback(void)
{
    printf("fallback: SPI DMA hangs / completes late -> band resent polled, then polled only\n");
    cz_display_stats_t s0, s1;
    cz_display_get_stats(&s0);
    for (int mode = 1; mode <= 2; mode++) {
        mock_dma_fail = mode;
        int aborts = mock_spi_aborts;
        fill_random(fb);
        cz_display_flush(fb, NULL);
        cz_display_wait_idle();
        model_sync();
        CHECK(visible_mismatch(fb, mode == 1 ? "dma hang" : "dma late") == 0, "content after DMA failure mode %d",
              mode);
        CHECK(mock_spi_aborts == aborts + (mode == 1), "mode %d: %d aborts", mode, mock_spi_aborts - aborts);
    }
    mock_dma_fail = 0;
    cz_display_get_stats(&s1);
    CHECK(s1.errors == s0.errors + 2, "2 DMA errors counted (%u)", s1.errors - s0.errors);
    int mark = mock_nxfers;
    fill_random(fb);
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    int dma = 0;
    for (int i = mark; i < mock_nxfers; i++)
        dma += mock_xfers[i].dma;
    CHECK(dma == 0, "DMA given up after 2 failures in a row (%d DMAs)", dma);
    CHECK(visible_mismatch(fb, "after giving up DMA") == 0, "polled content");
    st7789_test_reenable_dma();
}

/* A thread that keeps the CPU delays the news that a transfer has ended: no failure, nothing is sent twice. */
static void test_dma_told_late(void)
{
    printf("a busy CPU: the end of a DMA is told late -> no error, nothing resent\n");
    cz_display_stats_t s0, s1;
    cz_display_get_stats(&s0);
    int mark = mock_nxfers, polled = 0;
    mock_dma_fail = 3;
    fill_random(fb);
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    mock_dma_fail = 0;
    model_sync();
    cz_display_get_stats(&s1);
    for (int i = mark; i < mock_nxfers; i++)
        polled += !mock_xfers[i].dma && mock_xfers[i].len > 100;
    CHECK(s1.errors == s0.errors, "told late: %u errors", s1.errors - s0.errors);
    CHECK(polled == 0, "told late: %d resent", polled);
    CHECK(visible_mismatch(fb, "told late") == 0, "content");
}

static void test_sleep_wake_content(void)
{
    cz_display_set_power(false);
    fill_random(fb);
    cz_display_flush(fb, NULL);
    cz_display_set_power(true);
    fill_random(fb);
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(fb, "after a wake") == 0, "strips after a wake");
}

static void test_no_dma_fallback(void)
{
    printf("fallback: SPI DMA unavailable -> polled transfers\n");
    mock_dma_enosys = 1;
    fill_random(fb);
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(fb, "polled") == 0, "polled content");
    mock_dma_enosys = 0;
}

/* Tall changes go out in strips from the right edge, whole, once, and by DMA; everything else as before. */
static void test_strips(void)
{
    st7789_test_reenable_dma();
    printf("strips: a tall change goes out column by column\n");
    CHECK(cz_st7789_set_strips(CZ_ST7789_STRIPS_ASK) == 0, "asking changes nothing");
    static const cz_rect_t rects[] = {
        { 0, 0, 320, 170 }, { 3, 11, 320, 170 }, { 0, 50, 101, 99 }, { 7, 0, 250, 48 },
    };
    static const int widths[] = { 16, -16, 32, 2, -6, 100 };
    cz_rect_t win[200];
    for (size_t k = 0; k < CZ_ARRAY_SIZE(widths); k++) {
        const int w = widths[k] < 0 ? -widths[k] : widths[k];
        CHECK(cz_st7789_set_strips(widths[k]) == widths[k], "strips %d", widths[k]);
        for (size_t r = 0; r < CZ_ARRAY_SIZE(rects); r++) {
            const cz_rect_t *rc = &rects[r];
            for (int y = rc->y0; y < rc->y1; y++)
                for (int x = rc->x0; x < rc->x1; x++)
                    fb[y * W + x] ^= (u16)(1 + rnd16() % 0xFFFF);
            int mark = mock_nxfers, dma = 0;
            cz_display_flush(fb, rc);
            cz_display_wait_idle();
            model_sync();
            CHECK(visible_mismatch(fb, "strips") == 0, "strips %d, rect %zu", widths[k], r);
            int width = rc->x1 - rc->x0, want = width > 2 * w ? (width + w - 1) / w : 1, nw = windows_since(mark, win, 200);
            CHECK(nw == want, "strips %d, rect %zu: %d windows, not %d", widths[k], r, nw, want);
            for (int i = 0; i < nw; i++) {
                CHECK(win[i].y0 == rc->y0 && win[i].y1 == rc->y1, "the full height");
                if (i)
                    CHECK(widths[k] > 0 ? win[i].x1 == win[i - 1].x0 : win[i].x0 == win[i - 1].x1, "side by side, strip %d", i);
            }
            for (int i = mark; i < mock_nxfers; i++)
                dma += mock_xfers[i].dma;
            CHECK(dma == want, "%d DMA transfers, not %d", dma, want);
        }
    }
    CHECK(P.overflow == 0 && P.bad_window == 0, "protocol");
    cz_st7789_set_strips(16);
    int mark = mock_nxfers;                 /* low changes stay whole */
    for (int i = 0; i < 40 * W; i++) fb[i] ^= 0x1111;
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    CHECK(windows_since(mark, win, 200) == 1, "a low band in one piece");
    test_dma_failure_fallback();
    test_dma_told_late();
    test_no_dma_fallback();
    st7789_test_reenable_dma();
    test_sleep_wake_content();
    cz_st7789_set_strips(0);
}

/* From the shadow: random rectangles one right after the other (the mock catches a shadow that changes
 * under the DMA), windows on even columns, a picture shown in strips, the panic screen. */
static void test_direct(void)
{
    printf("direct: 2D DMA from the shadow, strips %d\n", cz_st7789_set_strips(CZ_ST7789_STRIPS_ASK));
    cz_rect_t win[300];
    int mark = mock_nxfers;
    for (int k = 0; k < 60; k++) {
        cz_rect_t r = { rnd16() % W, rnd16() % H, 0, 0 };
        r.x1 = r.x0 + 1 + rnd16() % (W - r.x0);
        r.y1 = r.y0 + 1 + rnd16() % (H - r.y0);
        for (int y = r.y0; y < r.y1; y++)
            for (int x = r.x0; x < r.x1; x++)
                fb[y * W + x] = rnd16();
        cz_display_flush(fb, &r);
        if (k % 7 == 0)
            cz_display_wait_idle();
    }
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(fb, "direct") == 0, "random rectangles");
    int nw = windows_since(mark, win, 300);
    for (int i = 0; i < nw && i < 300; i++)
        CHECK(!(win[i].x0 & 1) && !(win[i].x1 & 1), "window %d on odd columns", i);

    u16 *a = cz_dma_alloc(W * H * 2, 64);
    fill_random(a);
    CHECK(cz_display_show(a) == 0, "show");
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(a, "show") == 0, "a shown picture");
    fb[5] ^= 1;
    cz_display_flush(fb, NULL);
    fb[6] ^= 1;
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(fb, "after show") == 0, "after a shown picture");
    test_panic_path();
    test_sleep_wake_content();
}

/* A DMA chain has the panel (cz/v3d_chain.h): flushes neither reach the bus
 * nor wait for it, and the end brings the panel up to date. */
static void test_raw(void)
{
    printf("raw mode: flushes while a DMA chain has the panel\n");
    CHECK(cz_st7789_raw_begin() == 0, "raw begin");
    const int mark = mock_nxfers;
    const double t = mock_now_ms();
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < W * H; i += 97) fb[i] ^= (u16)(0x1111 << k);
        cz_display_flush(fb, NULL);
        cz_display_wait_idle();
    }
    CHECK(mock_nxfers == mark, "%d transfers on a lent bus", mock_nxfers - mark);
    CHECK(mock_now_ms() - t < 100, "flushes waited for the chain");
    cz_st7789_raw_end();
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(fb, "raw end") == 0, "the panel after raw mode");
}

/* cz_display_show(): from the caller's memory, in its byte order, and every
 * other way to the panel finds things as before. */
static void test_show(void)
{
    printf("show: a picture without a copy\n");
    enum { BYTES = W * H * 2 };
    u16 *a = cz_dma_alloc(BYTES, 64), *b = cz_dma_alloc(BYTES, 64);
    cz_rect_t win[16];
    fill_random(fb);
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    fill_random(a);
    fill_random(b);
    const u32 shows = cz_st7789_shows();
    int mark = mock_nxfers;
    double t = mock_now_ms();
    CHECK(cz_display_show(a) == 0, "show");
    CHECK(mock_now_ms() - t < 5, "show waited for its own transfer");
    t = mock_now_ms();
    CHECK(cz_display_show(b) == 0 && mock_now_ms() - t > 5, "the second waits for the first");
    model_sync();
    CHECK(visible_mismatch(a, "show a") == 0, "first picture");
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(b, "show b") == 0, "second picture");
    int n = decode(mark, mock_nxfers);
    CHECK(count_cmd(n, 0xB0) == 0 && count_cmd(n, 0x2C) == 2 && cz_st7789_shows() == shows + 2, "no RAMCTRL: %d", count_cmd(n, 0xB0));
    for (int i = 0; i < n; i++)
        CHECK(cmds[i].cmd != 0x2C || (cmds[i].n == W * H * 2 && cmds[i].dma_chunks == 1), "one DMA for a picture");

    /* a flush of a rectangle, or of nothing new, brings all of the frame buffer back */
    for (int k = 0; k < 2; k++) {
        cz_rect_t r = { 10, 10, 20, 20 };
        cz_display_show(a);
        if (k) fb[12 * W + 12] ^= 0x1234;
        mark = mock_nxfers;
        cz_display_flush(fb, &r);
        cz_display_wait_idle();
        model_sync();
        CHECK(visible_mismatch(fb, "flush after show") == 0 && P.little, "flush after show %d", k);
    }
    /* and then only what changes is sent again */
    mark = mock_nxfers;
    fb[0] ^= 0xFFFF;
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    CHECK(windows_since(mark, win, 16) == 1 && win[0].x1 == 2 && win[0].y1 == 1, "one pixel again");

    /* a DMA chain sends the panel's order */
    cz_display_show(a);
    CHECK(cz_st7789_raw_begin() == 0, "raw begin after show");
    model_sync();
    CHECK(!P.little && visible_mismatch(a, "before raw") == 0, "the chain's byte order");
    CHECK(cz_display_show(b) == -CZ_EAGAIN, "show while a chain has the panel");
    cz_st7789_raw_end();
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(fb, "raw end after show") == 0, "raw end after show");

    /* asleep: refused; a flush meanwhile is whole at DISPON */
    cz_display_show(a);
    cz_display_set_power(false);
    mark = mock_nxfers;
    CHECK(cz_display_show(b) == -CZ_EAGAIN && mock_nxfers == mark, "show while the panel sleeps");
    cz_rect_t r = { 0, 0, 1, 1 };
    fb[0] ^= 0x0F0F;
    cz_display_flush(fb, &r);
    cz_display_set_power(true);
    model_sync();
    int bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            bad += P.at_dispon[y][x] != fb[y * W + x];
    CHECK(bad == 0, "%d pixels at DISPON after show and sleep", bad);

    /* panic, and a DMA that fails */
    cz_display_show(a);
    cz_display_wait_idle();
    mock_irq_masked = 1;
    CHECK(cz_display_show(b) == -CZ_EAGAIN, "show with IRQs masked");
    cz_display_flush(fb, NULL);
    mock_irq_masked = 0;
    model_sync();
    CHECK(visible_mismatch(fb, "panic after show") == 0, "panic after show");
    mock_dma_fail = 1;
    cz_display_show(a);
    cz_display_wait_idle();
    mock_dma_fail = 0;
    model_sync();
    CHECK(visible_mismatch(a, "show, DMA hangs") == 0, "show with a DMA that hangs");
    CHECK(cz_display_show(NULL) == -CZ_EINVAL, "NULL");
    memcpy(fb2, fb, sizeof(fb));
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    model_sync();
    CHECK(visible_mismatch(fb, "end") == 0, "the frame buffer at the end");
    cz_dma_free(a);
    cz_dma_free(b);
}

int main(void)
{
    mock_kernel_init();
    mock_hw_init();
    model_reset();
    load_vendor_blob();
    cz_display_splash_render(splash, NULL);

    test_boot();
    CHECK(cz_st7789_set_strips(CZ_ST7789_STRIPS_ASK) == 16, "strips are the default");
    cz_st7789_set_strips(0);     /* the tests of windows, one by one */
    test_byte_order_and_rects();
    test_diff();
    test_async();
    test_raw();
    test_backlight();
    test_sleep_wake();
    test_show();
    P.inv = 0;
    P.little = 0;
    P.colmod = 0x66;
    P.madctl = 0;
    memset(P.at_dispon, 0, sizeof P.at_dispon);
    CHECK(cz_st7789_recover() == 0, "EXT panel recovery");
    model_sync();
    CHECK(P.inv && P.little && P.madctl == 0xa0 && P.colmod == 0x55, "panel registers restored");
    CHECK(!memcmp(P.at_dispon, fb, sizeof P.at_dispon), "full frame before recovery DISPON");
    cz_display_set_power(false);
    int before = mock_nxfers;
    CHECK(!cz_st7789_recover() && mock_nxfers == before, "recovery stays asleep");
    cz_display_set_power(true);
    model_sync();
    CHECK(P.inv && P.little && P.disp_on, "recovery at next wake");
    test_panic_path();
    test_dma_failure_fallback();
    test_dma_told_late();
    test_no_dma_fallback();
    test_strips();
    st7789_test_reenable_dma();
    test_direct();
    cz_st7789_set_strips(16);
    test_direct();

    model_sync();
    CHECK(P.overflow == 0 && P.bad_window == 0, "overflow %ld bad windows %ld", P.overflow, P.bad_window);
    CHECK(mock_errors == 0, "%d protocol errors reported by the mocks", mock_errors);
    cz_display_stats_t st;
    cz_display_get_stats(&st);
    printf("stats: flushes %u (unchanged %u) rects %u pixels %llu dma %u errors %u busy %.1f ms\n", st.flushes,
           st.flushes_skipped, st.rects_sent, (unsigned long long)st.pixels_sent, st.dma_chunks, st.errors,
           st.busy_us / 1000.0);
    printf("%s: %d/%d checks passed\n", fails ? "FAILED" : "PASSED", checks - fails, checks);
    return fails ? 1 : 0;
}
