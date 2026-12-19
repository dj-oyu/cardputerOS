/* Instant-boot splash, backlight curve and the stats dispatcher.
 *
 * The splash is drawn by the display driver itself at CZ_INIT_DRIVER (the GUI
 * is not up yet), so it uses its own tiny drawing code and 5x8 font.  The GUI
 * overwrites it with its first frame.  Portable C: also built by the host
 * unit tests (tests/host/display).                                         */
#include <cz/types.h>
#include <cz/board.h>
#include <cz/display_lcd.h>
#include <string.h>
#include "display_priv.h"
#include "splash_font.h"

#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT
#define RGB(r, g, b) ((u16)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

static void fill(u16 *fb, int x, int y, int w, int h, u16 c)
{
    int x0 = CZ_MAX(x, 0), y0 = CZ_MAX(y, 0);
    int x1 = CZ_MIN(x + w, W), y1 = CZ_MIN(y + h, H);
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++)
            fb[yy * W + xx] = c;
}

/* filled rounded rectangle (radius r <= 4 looks fine with this cheap inset) */
static void round_fill(u16 *fb, int x, int y, int w, int h, int r, u16 c)
{
    static const u8 inset4[4] = { 3, 1, 1, 0 };   /* quarter circle, r = 4 */
    for (int i = 0; i < h; i++) {
        int in = 0;
        if (r > 0 && i < 4) in = inset4[i];
        if (r > 0 && h - 1 - i < 4) in = inset4[h - 1 - i];
        if (r <= 2 && in) in = in > 1 ? 1 : 0;
        fill(fb, x + in, y + i, w - 2 * in, 1, c);
    }
}

static int text_width(const char *s, int scale)
{
    int n = (int)strlen(s);
    return n ? n * 6 * scale - scale : 0;
}

static void text(u16 *fb, int x, int y, const char *s, int scale, u16 c)
{
    for (; *s; s++, x += 6 * scale) {
        unsigned ch = (unsigned char)*s;
        if (ch < 0x20 || ch > 0x7E)
            ch = '?';
        const unsigned char *g = splash_font5x8[ch - 0x20];
        for (int r = 0; r < 8; r++)
            for (int col = 0; col < 5; col++)
                if (g[r] & (0x10 >> col))
                    fill(fb, x + col * scale, y + r * scale, scale, scale, c);
    }
}

void cz_display_splash_render(u16 *fb, const char *status)
{
    /* background: vertical gradient, deep navy -> near black */
    for (int y = 0; y < H; y++) {
        int r = 18 - y * 14 / H, g = 26 - y * 20 / H, b = 44 - y * 32 / H;
        u16 c = RGB(r, g, b);
        for (int x = 0; x < W; x++)
            fb[y * W + x] = c;
    }

    const u16 orange = RGB(255, 153, 0), white = RGB(240, 242, 248);
    const u16 body = RGB(52, 60, 78), edge = RGB(96, 106, 128), key = RGB(150, 160, 178);
    const u16 screen = RGB(8, 12, 22);

    /* device icon: a little Cardputer (screen on top, keyboard below) */
    int ix = (W - 72) / 2, iy = 12;
    round_fill(fb, ix, iy, 72, 44, 4, edge);
    round_fill(fb, ix + 1, iy + 1, 70, 42, 4, body);
    fill(fb, ix + 8, iy + 5, 56, 15, screen);
    fill(fb, ix + 12, iy + 9, 18, 2, orange);           /* "prompt" on the screen */
    fill(fb, ix + 12, iy + 13, 30, 2, RGB(70, 80, 100));
    for (int row = 0; row < 3; row++)
        for (int k = 0; k < 8; k++)
            fill(fb, ix + 8 + k * 7, iy + 24 + row * 5, 5, 3, (row == 2 && k == 7) ? orange : key);

    /* title "CardputerOS" (scale 3) with a soft shadow, "OS" in the accent colour */
    const char *t1 = "Cardputer", *t2 = "OS";
    int scale = 3;
    int tw = text_width("CardputerOS", scale);
    int tx = (W - tw) / 2, ty = 66;
    text(fb, tx + 2, ty + 2, "CardputerOS", scale, RGB(0, 0, 0));
    text(fb, tx, ty, t1, scale, white);
    text(fb, tx + (int)strlen(t1) * 6 * scale, ty, t2, scale, orange);

    /* accent rule + subtitle */
    fill(fb, (W - 80) / 2, ty + 8 * scale + 6, 80, 2, orange);
    const char *sub = "bare-metal OS for Cardputer Zero";
    text(fb, (W - text_width(sub, 1)) / 2, ty + 8 * scale + 14, sub, 1, RGB(150, 160, 178));

    const char *st = status ? status : "booting...";
    text(fb, (W - text_width(st, 1)) / 2, H - 18, st, 1, RGB(105, 115, 135));
}

/* ---- backlight curve ------------------------------------------------------ */
int cz_display_bl_permille(int percent)
{
    if (percent <= 0)
        return 0;
    if (percent >= 100)
        return 1000;
    /* CIE 1931: Y = ((L* + 16) / 116)^3 for L* > 8, else L* / 903.3 */
    int v;
    if (percent <= 8)
        v = (percent * 10000 + 4516) / 9033;
    else {
        u32 l = (u32)percent + 16;
        v = (int)((l * l * l * 1000u + 780448u) / 1560896u);   /* 116^3 = 1560896 */
    }
    /* keep the lowest steps visible: tiny duty cycles may not light the LED */
    return CZ_MAX(v, 4);
}

/* ---- stats dispatcher ------------------------------------------------------ */
CZ_WEAK bool cz_st7789_active(void) { return false; }
CZ_WEAK bool cz_pv_display_active(void) { return false; }
CZ_WEAK void cz_st7789_get_stats(cz_display_stats_t *st) { (void)st; }
CZ_WEAK void cz_pv_display_get_stats(cz_display_stats_t *st) { (void)st; }

void cz_display_get_stats(cz_display_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    st->backlight_permille = -1;
    if (cz_st7789_active())
        cz_st7789_get_stats(st);
    else if (cz_pv_display_active())
        cz_pv_display_get_stats(st);
}
