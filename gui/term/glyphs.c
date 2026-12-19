/* Procedural glyphs: box drawing, block elements, braille, powerline, plus
 * ASCII fallbacks for characters the 6x8 font does not have.  Drawing these
 * ourselves keeps htop/mc/tmux/dialog borders crisp whatever the font covers. */
#include <cz/gfx.h>
#include "term_glyphs.h"

/* arms: up bits 0-1, right 2-3, down 4-5, left 6-7; 0 none 1 light 2 heavy 3 double */
#define B(u, r, d, l) ((u8)((u) | ((r) << 2) | ((d) << 4) | ((l) << 6)))
static const u8 box[128] = {
    /* 2500 */ B(0,1,0,1), B(0,2,0,2), B(1,0,1,0), B(2,0,2,0), B(0,1,0,1), B(0,2,0,2), B(1,0,1,0), B(2,0,2,0),
    /* 2508 */ B(0,1,0,1), B(0,2,0,2), B(1,0,1,0), B(2,0,2,0), B(0,1,1,0), B(0,2,1,0), B(0,1,2,0), B(0,2,2,0),
    /* 2510 */ B(0,0,1,1), B(0,0,1,2), B(0,0,2,1), B(0,0,2,2), B(1,1,0,0), B(1,2,0,0), B(2,1,0,0), B(2,2,0,0),
    /* 2518 */ B(1,0,0,1), B(1,0,0,2), B(2,0,0,1), B(2,0,0,2), B(1,1,1,0), B(1,2,1,0), B(2,1,1,0), B(1,1,2,0),
    /* 2520 */ B(2,1,2,0), B(2,2,1,0), B(1,2,2,0), B(2,2,2,0), B(1,0,1,1), B(1,0,1,2), B(2,0,1,1), B(1,0,2,1),
    /* 2528 */ B(2,0,2,1), B(2,0,1,2), B(1,0,2,2), B(2,0,2,2), B(0,1,1,1), B(0,1,1,2), B(0,2,1,1), B(0,2,1,2),
    /* 2530 */ B(0,1,2,1), B(0,1,2,2), B(0,2,2,1), B(0,2,2,2), B(1,1,0,1), B(1,1,0,2), B(1,2,0,1), B(1,2,0,2),
    /* 2538 */ B(2,1,0,1), B(2,1,0,2), B(2,2,0,1), B(2,2,0,2), B(1,1,1,1), B(1,1,1,2), B(1,2,1,1), B(1,2,1,2),
    /* 2540 */ B(2,1,1,1), B(1,1,2,1), B(2,1,2,1), B(2,1,1,2), B(2,2,1,1), B(1,1,2,2), B(1,2,2,1), B(2,2,1,2),
    /* 2548 */ B(1,2,2,2), B(2,1,2,2), B(2,2,2,1), B(2,2,2,2), B(0,1,0,1), B(0,2,0,2), B(1,0,1,0), B(2,0,2,0),
    /* 2550 */ B(0,3,0,3), B(3,0,3,0), B(0,3,1,0), B(0,1,3,0), B(0,3,3,0), B(0,0,1,3), B(0,0,3,1), B(0,0,3,3),
    /* 2558 */ B(1,3,0,0), B(3,1,0,0), B(3,3,0,0), B(1,0,0,3), B(3,0,0,1), B(3,0,0,3), B(1,3,1,0), B(3,1,3,0),
    /* 2560 */ B(3,3,3,0), B(1,0,1,3), B(3,0,3,1), B(3,0,3,3), B(0,3,1,3), B(0,1,3,1), B(0,3,3,3), B(1,3,0,3),
    /* 2568 */ B(3,1,0,1), B(3,3,0,3), B(1,3,1,3), B(3,1,3,1), B(3,3,3,3), B(0,1,1,0), B(0,0,1,1), B(1,0,0,1),
    /* 2570 */ B(1,1,0,0), 0,          0,          0,          B(0,0,0,1), B(1,0,0,0), B(0,1,0,0), B(0,0,1,0),
    /* 2578 */ B(0,0,0,2), B(2,0,0,0), B(0,2,0,0), B(0,0,2,0), B(0,2,0,1), B(1,0,2,0), B(0,1,0,2), B(2,0,1,0),
};

static void hseg(int x0, int x1, int y, int wt, int cy, u16 c)
{
    if (x1 < x0)
        return;
    int len = x1 - x0 + 1;
    if (wt == 1)
        cz_gfx_hline(x0, y + cy, len, c);
    else if (wt == 2)
        cz_gfx_fill_rect(x0, y + cy, len, 2, c);
    else if (wt == 3) {
        cz_gfx_hline(x0, y + cy - 1, len, c);
        cz_gfx_hline(x0, y + cy + 1, len, c);
    }
}

static void vseg(int y0, int y1, int x, int wt, int cx, u16 c)
{
    if (y1 < y0)
        return;
    int len = y1 - y0 + 1;
    if (wt == 1)
        cz_gfx_vline(x + cx, y0, len, c);
    else if (wt == 2)
        cz_gfx_fill_rect(x + cx, y0, 2, len, c);
    else if (wt == 3) {
        cz_gfx_vline(x + cx - 1, y0, len, c);
        cz_gfx_vline(x + cx + 1, y0, len, c);
    }
}

static void draw_box(int x, int y, int w, int h, u8 a, u16 fg)
{
    int cx = (w - 1) / 2, cy = (h - 1) / 2;
    int up = a & 3, rt = (a >> 2) & 3, dn = (a >> 4) & 3, lf = (a >> 6) & 3;
    int vmax = CZ_MAX(up, dn), hmax = CZ_MAX(lf, rt);
    /* horizontal arms reach across the vertical stroke(s) and vice versa */
    int hx_end = x + cx + (vmax == 3 ? 1 : vmax == 2 ? 1 : 0);
    int hx_beg = x + cx - (vmax == 3 ? 1 : 0);
    int vy_end = y + cy + (hmax == 3 ? 1 : hmax == 2 ? 1 : 0);
    int vy_beg = y + cy - (hmax == 3 ? 1 : 0);
    if (lf)
        hseg(x, hx_end, y, lf, cy, fg);
    if (rt)
        hseg(hx_beg, x + w - 1, y, rt, cy, fg);
    if (up)
        vseg(y, vy_end, x, up, cx, fg);
    if (dn)
        vseg(vy_beg, y + h - 1, x, dn, cx, fg);
}

static void diag(int x, int y, int w, int h, bool down, u16 fg)
{
    for (int j = 0; j < h; j++) {
        int i = j * (w - 1) / (h - 1);
        cz_gfx_pixel(down ? x + i : x + w - 1 - i, y + j, fg);
    }
}

static void shade(int x, int y, int w, int h, int level, u16 fg)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            bool on;
            if (level == 1)
                on = (i % 2 == 0) && (j % 2 == 0);
            else if (level == 2)
                on = ((i + j) % 2) == 0;
            else
                on = !((i % 2 == 1) && (j % 2 == 1));
            if (on)
                cz_gfx_pixel(x + i, y + j, fg);
        }
}

static void block(int x, int y, int w, int h, u32 cp, u16 fg)
{
    int hw = w / 2, hh = h / 2;
    switch (cp) {
    case 0x2580: cz_gfx_fill_rect(x, y, w, hh, fg); return;
    case 0x2588: cz_gfx_fill_rect(x, y, w, h, fg); return;
    case 0x2590: cz_gfx_fill_rect(x + hw, y, w - hw, h, fg); return;
    case 0x2591: shade(x, y, w, h, 1, fg); return;
    case 0x2592: shade(x, y, w, h, 2, fg); return;
    case 0x2593: shade(x, y, w, h, 3, fg); return;
    case 0x2594: cz_gfx_fill_rect(x, y, w, CZ_MAX(1, h / 8), fg); return;
    case 0x2595: cz_gfx_fill_rect(x + w - CZ_MAX(1, w / 8), y, CZ_MAX(1, w / 8), h, fg); return;
    default: break;
    }
    if (cp >= 0x2581 && cp <= 0x2587) {          /* lower n/8 */
        int n = (int)(cp - 0x2580);
        int bh = (h * n + 4) / 8;
        cz_gfx_fill_rect(x, y + h - bh, w, bh, fg);
        return;
    }
    if (cp >= 0x2589 && cp <= 0x258F) {          /* left n/8 */
        int n = 8 - (int)(cp - 0x2588);
        int bw = CZ_MAX(1, (w * n + 4) / 8);
        cz_gfx_fill_rect(x, y, bw, h, fg);
        return;
    }
    /* quadrants 2596-259F: bits UL=1 UR=2 LL=4 LR=8 */
    static const u8 q[10] = { 4, 8, 1, 1 | 4 | 8, 1 | 8, 1 | 2 | 4, 1 | 2 | 8, 2, 2 | 4, 2 | 4 | 8 };
    if (cp >= 0x2596 && cp <= 0x259F) {
        u8 m = q[cp - 0x2596];
        if (m & 1) cz_gfx_fill_rect(x, y, hw, hh, fg);
        if (m & 2) cz_gfx_fill_rect(x + hw, y, w - hw, hh, fg);
        if (m & 4) cz_gfx_fill_rect(x, y + hh, hw, h - hh, fg);
        if (m & 8) cz_gfx_fill_rect(x + hw, y + hh, w - hw, h - hh, fg);
    }
}

static void braille(int x, int y, int w, int h, u32 cp, u16 fg)
{
    static const u8 bit_col[8] = { 0, 0, 0, 1, 1, 1, 0, 1 };
    static const u8 bit_row[8] = { 0, 1, 2, 0, 1, 2, 3, 3 };
    u8 m = (u8)(cp - 0x2800);
    int dw = CZ_MAX(1, w / 3), dh = CZ_MAX(1, h / 8);
    for (int b = 0; b < 8; b++) {
        if (!(m & (1 << b)))
            continue;
        int px = x + (bit_col[b] ? w / 2 : 0);
        int py = y + bit_row[b] * (h / 4);
        cz_gfx_fill_rect(px, py, dw, dh, fg);
    }
}

static void powerline(int x, int y, int w, int h, u32 cp, u16 fg)
{
    int half = h / 2;
    for (int j = 0; j < h; j++) {
        int d = j < half ? j : h - 1 - j;           /* distance from the edge row */
        int len = CZ_MAX(1, (d + 1) * w / half);
        len = CZ_MIN(len, w);
        switch (cp) {
        case 0xE0B0: cz_gfx_hline(x, y + j, len, fg); break;
        case 0xE0B1: cz_gfx_pixel(x + len - 1, y + j, fg); break;
        case 0xE0B2: cz_gfx_hline(x + w - len, y + j, len, fg); break;
        case 0xE0B3: cz_gfx_pixel(x + w - len, y + j, fg); break;
        }
    }
}

bool cz_term_draw_special(int x, int y, int w, int h, u32 cp, u16 fg, u16 bg)
{
    if (cp >= 0x2500 && cp <= 0x257F) {
        cz_gfx_fill_rect(x, y, w, h, bg);
        u8 a = box[cp - 0x2500];
        if (a)
            draw_box(x, y, w, h, a, fg);
        else {
            if (cp == 0x2571 || cp == 0x2573)
                diag(x, y, w, h, false, fg);
            if (cp == 0x2572 || cp == 0x2573)
                diag(x, y, w, h, true, fg);
        }
        return true;
    }
    if (cp >= 0x2580 && cp <= 0x259F) {
        cz_gfx_fill_rect(x, y, w, h, bg);
        block(x, y, w, h, cp, fg);
        return true;
    }
    if (cp >= 0x2800 && cp <= 0x28FF) {
        cz_gfx_fill_rect(x, y, w, h, bg);
        braille(x, y, w, h, cp, fg);
        return true;
    }
    if (cp >= 0xE0B0 && cp <= 0xE0B3) {
        cz_gfx_fill_rect(x, y, w, h, bg);
        powerline(x, y, w, h, cp, fg);
        return true;
    }
    if (cp >= 0x23BA && cp <= 0x23BD) {           /* DEC scan lines 1/3/7/9 */
        static const u8 pos[4] = { 0, 2, 5, 7 };
        cz_gfx_fill_rect(x, y, w, h, bg);
        cz_gfx_hline(x, y + pos[cp - 0x23BA] * (h - 1) / 7, w, fg);
        return true;
    }
    if (cp == 0x25C6 || cp == 0x2666) {           /* diamond (DEC '`') */
        cz_gfx_fill_rect(x, y, w, h, bg);
        int cx = (w - 1) / 2, cy = (h - 1) / 2;
        for (int j = -2; j <= 2; j++) {
            int len = 2 - (j < 0 ? -j : j);
            cz_gfx_hline(x + cx - len, y + cy + j, 2 * len + 1, fg);
        }
        return true;
    }
    return false;
}

u32 cz_term_fallback_char(u32 cp)
{
    static const char latin1[] =
        "AAAAAAACEEEEIIII" "DNOOOOOxOUUUUYPs"
        "aaaaaaaceeeeiiii" "dnooooo/ouuuuypy";
    if (cp >= 0xC0 && cp <= 0xFF)
        return (u8)latin1[cp - 0xC0];
    if (cp >= 0xFF01 && cp <= 0xFF5E)             /* fullwidth ASCII */
        return cp - 0xFEE0;
    switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0x2032: case 0x00B4: return '\'';
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: case 0x00AB: case 0x00BB: return '"';
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015:
    case 0x2212: case 0x00AD: case 0x2043: return '-';
    case 0x2022: case 0x2219: case 0x25CF: case 0x25E6: case 0x2023: return '*';
    case 0x2044: case 0x2215: return '/';
    case 0x00B7: case 0x2026: case 0x22C5: return '.';
    case 0x2190: case 0x25C0: case 0x25C2: case 0x2264: case 0x2039: return '<';
    case 0x2192: case 0x25B6: case 0x25B8: case 0x2265: case 0x203A: case 0x279C: return '>';
    case 0x2191: case 0x25B2: case 0x25B4: return '^';
    case 0x2193: case 0x25BC: case 0x25BE: case 0x2713: case 0x2714: return 'v';
    case 0x00D7: case 0x2717: case 0x2718: case 0x2715: case 0x2716: return 'x';
    case 0x2194: return '-';
    case 0x2195: return '|';
    case 0x21B5: case 0x23CE: return '<';
    case 0x25A0: case 0x25A1: case 0x25AA: case 0x25AB: case 0x2260: return '#';
    case 0x00B0: case 0x25CB: case 0x25EF: return 'o';
    case 0x00B1: return '+';
    case 0x00A3: return 'L';
    case 0x00A9: return 'c';
    case 0x00AE: return 'r';
    case 0x00A1: return '!';
    case 0x00BF: case 0xFFFD: return '?';
    case 0x03C0: return 'p';
    case 0x00A6: return '|';
    case 0x00A7: return 'S';
    case 0x00B5: return 'u';
    case 0x00A2: return 'c';
    case 0x00A5: return 'Y';
    case 0x20AC: return 'E';
    case 0x00B2: return '2';
    case 0x00B3: return '3';
    case 0x00B9: return '1';
    default: return 0;
    }
}
