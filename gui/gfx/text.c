/* UTF-8 text rendering: decoding, canonical composition of common combining
 * sequences (NFD file names from macOS), glyph lookup with fallback fonts,
 * ellipsis fitting and word wrapping (owner: gui/gfx). */
#include <cz/gfx.h>
#include <string.h>
#include "gfx_priv.h"

#define tgt cz__gfx_tgt

/* ======================================================================
 * combining sequences
 * ====================================================================== */
static bool is_zero_width(u32 cp)
{
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
           (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x200B && cp <= 0x200F) ||
           (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x2064) ||
           (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE00 && cp <= 0xFE0F) ||
           (cp >= 0xFE20 && cp <= 0xFE2F) || cp == 0xFEFF || cp == 0x3099 || cp == 0x309A ||
           cp == 0x00AD;
}

/* base letter, combining mark - 0x300, precomposed (Latin-1 + Latin Extended-A) */
static const struct { u8 base, mark; u16 cp; } latin_compose[] = {
    {0x41, 0x00, 0x0c0}, {0x41, 0x01, 0x0c1}, {0x41, 0x02, 0x0c2}, {0x41, 0x03, 0x0c3}, {0x41, 0x04, 0x100}, {0x41, 0x06, 0x102},
    {0x41, 0x08, 0x0c4}, {0x41, 0x0a, 0x0c5}, {0x41, 0x28, 0x104}, {0x43, 0x01, 0x106}, {0x43, 0x02, 0x108}, {0x43, 0x07, 0x10a},
    {0x43, 0x0c, 0x10c}, {0x43, 0x27, 0x0c7}, {0x44, 0x0c, 0x10e}, {0x45, 0x00, 0x0c8}, {0x45, 0x01, 0x0c9}, {0x45, 0x02, 0x0ca},
    {0x45, 0x04, 0x112}, {0x45, 0x06, 0x114}, {0x45, 0x07, 0x116}, {0x45, 0x08, 0x0cb}, {0x45, 0x0c, 0x11a}, {0x45, 0x28, 0x118},
    {0x47, 0x02, 0x11c}, {0x47, 0x06, 0x11e}, {0x47, 0x07, 0x120}, {0x47, 0x27, 0x122}, {0x48, 0x02, 0x124}, {0x49, 0x00, 0x0cc},
    {0x49, 0x01, 0x0cd}, {0x49, 0x02, 0x0ce}, {0x49, 0x03, 0x128}, {0x49, 0x04, 0x12a}, {0x49, 0x06, 0x12c}, {0x49, 0x07, 0x130},
    {0x49, 0x08, 0x0cf}, {0x49, 0x28, 0x12e}, {0x4a, 0x02, 0x134}, {0x4b, 0x27, 0x136}, {0x4c, 0x01, 0x139}, {0x4c, 0x0c, 0x13d},
    {0x4c, 0x27, 0x13b}, {0x4e, 0x01, 0x143}, {0x4e, 0x03, 0x0d1}, {0x4e, 0x0c, 0x147}, {0x4e, 0x27, 0x145}, {0x4f, 0x00, 0x0d2},
    {0x4f, 0x01, 0x0d3}, {0x4f, 0x02, 0x0d4}, {0x4f, 0x03, 0x0d5}, {0x4f, 0x04, 0x14c}, {0x4f, 0x06, 0x14e}, {0x4f, 0x08, 0x0d6},
    {0x4f, 0x0b, 0x150}, {0x52, 0x01, 0x154}, {0x52, 0x0c, 0x158}, {0x52, 0x27, 0x156}, {0x53, 0x01, 0x15a}, {0x53, 0x02, 0x15c},
    {0x53, 0x0c, 0x160}, {0x53, 0x27, 0x15e}, {0x54, 0x0c, 0x164}, {0x54, 0x27, 0x162}, {0x55, 0x00, 0x0d9}, {0x55, 0x01, 0x0da},
    {0x55, 0x02, 0x0db}, {0x55, 0x03, 0x168}, {0x55, 0x04, 0x16a}, {0x55, 0x06, 0x16c}, {0x55, 0x08, 0x0dc}, {0x55, 0x0a, 0x16e},
    {0x55, 0x0b, 0x170}, {0x55, 0x28, 0x172}, {0x57, 0x02, 0x174}, {0x59, 0x01, 0x0dd}, {0x59, 0x02, 0x176}, {0x59, 0x08, 0x178},
    {0x5a, 0x01, 0x179}, {0x5a, 0x07, 0x17b}, {0x5a, 0x0c, 0x17d}, {0x61, 0x00, 0x0e0}, {0x61, 0x01, 0x0e1}, {0x61, 0x02, 0x0e2},
    {0x61, 0x03, 0x0e3}, {0x61, 0x04, 0x101}, {0x61, 0x06, 0x103}, {0x61, 0x08, 0x0e4}, {0x61, 0x0a, 0x0e5}, {0x61, 0x28, 0x105},
    {0x63, 0x01, 0x107}, {0x63, 0x02, 0x109}, {0x63, 0x07, 0x10b}, {0x63, 0x0c, 0x10d}, {0x63, 0x27, 0x0e7}, {0x64, 0x0c, 0x10f},
    {0x65, 0x00, 0x0e8}, {0x65, 0x01, 0x0e9}, {0x65, 0x02, 0x0ea}, {0x65, 0x04, 0x113}, {0x65, 0x06, 0x115}, {0x65, 0x07, 0x117},
    {0x65, 0x08, 0x0eb}, {0x65, 0x0c, 0x11b}, {0x65, 0x28, 0x119}, {0x67, 0x02, 0x11d}, {0x67, 0x06, 0x11f}, {0x67, 0x07, 0x121},
    {0x67, 0x27, 0x123}, {0x68, 0x02, 0x125}, {0x69, 0x00, 0x0ec}, {0x69, 0x01, 0x0ed}, {0x69, 0x02, 0x0ee}, {0x69, 0x03, 0x129},
    {0x69, 0x04, 0x12b}, {0x69, 0x06, 0x12d}, {0x69, 0x08, 0x0ef}, {0x69, 0x28, 0x12f}, {0x6a, 0x02, 0x135}, {0x6b, 0x27, 0x137},
    {0x6c, 0x01, 0x13a}, {0x6c, 0x0c, 0x13e}, {0x6c, 0x27, 0x13c}, {0x6e, 0x01, 0x144}, {0x6e, 0x03, 0x0f1}, {0x6e, 0x0c, 0x148},
    {0x6e, 0x27, 0x146}, {0x6f, 0x00, 0x0f2}, {0x6f, 0x01, 0x0f3}, {0x6f, 0x02, 0x0f4}, {0x6f, 0x03, 0x0f5}, {0x6f, 0x04, 0x14d},
    {0x6f, 0x06, 0x14f}, {0x6f, 0x08, 0x0f6}, {0x6f, 0x0b, 0x151}, {0x72, 0x01, 0x155}, {0x72, 0x0c, 0x159}, {0x72, 0x27, 0x157},
    {0x73, 0x01, 0x15b}, {0x73, 0x02, 0x15d}, {0x73, 0x0c, 0x161}, {0x73, 0x27, 0x15f}, {0x74, 0x0c, 0x165}, {0x74, 0x27, 0x163},
    {0x75, 0x00, 0x0f9}, {0x75, 0x01, 0x0fa}, {0x75, 0x02, 0x0fb}, {0x75, 0x03, 0x169}, {0x75, 0x04, 0x16b}, {0x75, 0x06, 0x16d},
    {0x75, 0x08, 0x0fc}, {0x75, 0x0a, 0x16f}, {0x75, 0x0b, 0x171}, {0x75, 0x28, 0x173}, {0x77, 0x02, 0x175}, {0x79, 0x01, 0x0fd},
    {0x79, 0x02, 0x177}, {0x79, 0x08, 0x0ff}, {0x7a, 0x01, 0x17a}, {0x7a, 0x07, 0x17c}, {0x7a, 0x0c, 0x17e}, 
};

static u32 compose_kana(u32 b, u32 m)
{
    u32 off = 0;
    if (b >= 0x30A0 && b <= 0x30FF) {      /* katakana: same layout as hiragana + 0x60 */
        if (m == 0x3099) {
            if (b == 0x30A6) return 0x30F4;
            if (b >= 0x30EF && b <= 0x30F2) return b + 8;
            if (b == 0x30FD) return 0x30FE;
        }
        off = 0x60;
        b -= 0x60;
    } else if (b == 0x3046 && m == 0x3099) {
        return 0x3094;
    } else if (b == 0x309D && m == 0x3099) {
        return 0x309E;
    }
    if (b < 0x3040 || b > 0x309F)
        return 0;
    if (m == 0x3099) {
        if ((b >= 0x304B && b <= 0x3061 && (b & 1)) || b == 0x3064 || b == 0x3066 || b == 0x3068)
            return b + 1 + off;
        if (b >= 0x306F && b <= 0x307B && (b - 0x306F) % 3 == 0)
            return b + 1 + off;
    } else if (m == 0x309A) {
        if (b >= 0x306F && b <= 0x307B && (b - 0x306F) % 3 == 0)
            return b + 2 + off;
    }
    return 0;
}

static u32 compose(u32 b, u32 m)
{
    if (m == 0x3099 || m == 0x309A)
        return compose_kana(b, m);
    if (b >= 0x80 || m < 0x300 || m > 0x36F)
        return 0;
    int lo = 0, hi = (int)CZ_ARRAY_SIZE(latin_compose) - 1;
    u32 key = (b << 8) | (m - 0x300);
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        u32 k = ((u32)latin_compose[mid].base << 8) | latin_compose[mid].mark;
        if (k == key)
            return latin_compose[mid].cp;
        if (k < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return 0;
}

/* next displayable code point (with composition); 0 at end or at end pointer */
static u32 next_cp(const char **s, const char *end)
{
    if ((end && *s >= end) || !**s)
        return 0;
    u32 cp = cz_utf8_next(s);
    if (cp >= 0x41) {
        const char *q = *s;
        if (!end || q < end) {
            u32 m = cz_utf8_next(&q);
            if ((m >= 0x300 && m <= 0x36F) || m == 0x3099 || m == 0x309A) {
                u32 c = compose(cp, m);
                if (c) {
                    *s = q;
                    return c;
                }
            }
        }
    }
    return cp;
}

/* ======================================================================
 * glyph lookup
 * ====================================================================== */
static inline int glyph_bytes(const cz_font_t *f) { return ((f->width + 7) / 8) * f->height; }

static const u8 *find_in(const cz_font_t *f, u32 cp, u8 *w)
{
    *w = f->width;
    if (f->glyph) {
        const u8 *b = f->glyph(f, cp, w);
        if (b)
            return b;
        *w = f->width;
    }
    if (f->bitmap && cp >= f->first && cp <= f->last)
        return f->bitmap + (size_t)(cp - f->first) * glyph_bytes(f);
    if (f->ext_cp && f->ext_count && cp <= 0xFFFF) {
        int lo = 0, hi = (int)f->ext_count - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            u32 k = f->ext_cp[mid];
            if (k == cp)
                return f->ext_bitmap + (size_t)mid * glyph_bytes(f);
            if (k < cp) lo = mid + 1;
            else hi = mid - 1;
        }
    }
    return NULL;
}

bool cz_font_lookup(const cz_font_t *f, u32 cp, cz_glyph_t *g)
{
    const cz_font_t *base = f;
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || is_zero_width(cp)) {
        g->bits = NULL; g->w = g->h = 0; g->adv = 0; g->dy = 0;
        return true;
    }
    for (int depth = 0; f && depth < 4; depth++, f = f->fallback) {
        u8 w;
        const u8 *b = find_in(f, cp, &w);
        if (b) {
            g->bits = b;
            g->w = w;
            g->h = f->height;
            g->adv = w;
            g->dy = (i8)(base->baseline - f->baseline);
            return true;
        }
    }
    g->bits = NULL;
    g->w = base->width;
    g->h = base->height;
    g->adv = base->width;
    g->dy = 0;
    return false;
}

bool cz_font_has(const cz_font_t *f, u32 cp)
{
    cz_glyph_t g;
    return cz_font_lookup(f, cp, &g);
}

int cz_font_advance(const cz_font_t *f, u32 cp)
{
    cz_glyph_t g;
    cz_font_lookup(f, cp, &g);
    return g.adv;
}

/* ======================================================================
 * drawing
 * ====================================================================== */
/* draw one resolved glyph at x,y (cell top-left); no dirty marking */
static void draw_glyph(int x, int y, const cz_font_t *f, const cz_glyph_t *g, bool found,
                       cz_color_t fg, cz_color_t bg)
{
    if (fg != bg)
        cz__gfx_fill(tgt, x, y, g->adv, f->height, bg);
    if (found) {
        if (g->bits)
            cz__gfx_bits(tgt, x, y + g->dy, g->w, g->h, g->bits, fg);
        return;
    }
    /* missing glyph: hollow box */
    int bw = CZ_MAX(g->adv - 1, 3), top = f->height >= 12 ? 2 : 1;
    int bh = CZ_MAX(f->baseline - top, 3);
    cz__gfx_fill(tgt, x, y + top, bw, 1, fg);
    cz__gfx_fill(tgt, x, y + top + bh - 1, bw, 1, fg);
    cz__gfx_fill(tgt, x, y + top, 1, bh, fg);
    cz__gfx_fill(tgt, x + bw - 1, y + top, 1, bh, fg);
}

void cz_gfx_glyph(int x, int y, u32 cp, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    cz_glyph_t g;
    bool found = cz_font_lookup(f, cp, &g);
    if (!g.adv)
        return;
    draw_glyph(x, y, f, &g, found, fg, bg);
    cz__gfx_mark(tgt, x, y, x + g.adv, y + f->height);
}

static int width_n(const char *s, const char *end, const cz_font_t *f)
{
    int w = 0;
    u32 cp;
    while ((cp = next_cp(&s, end)) != 0)
        w += cz_font_advance(f, cp);
    return w;
}

static int text_n(int x, int y, const char *s, const char *end, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    int x0 = x;
    u32 cp;
    cz_rect_t clip = tgt->clip;
    bool rows_visible = y < clip.y1 && y + f->height > clip.y0;
    while ((cp = next_cp(&s, end)) != 0) {
        cz_glyph_t g;
        bool found = cz_font_lookup(f, cp, &g);
        if (!g.adv)
            continue;
        if (rows_visible && x < clip.x1 && x + g.adv > clip.x0)
            draw_glyph(x, y, f, &g, found, fg, bg);
        x += g.adv;
    }
    if (x > x0)
        cz__gfx_mark(tgt, x0, y, x, y + f->height);
    return x;
}

int cz_gfx_text(int x, int y, const char *utf8, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    if (!utf8 || !f)
        return x;
    return text_n(x, y, utf8, NULL, f, fg, bg);
}

int cz_gfx_text_width(const char *utf8, const cz_font_t *f)
{
    if (!utf8 || !f)
        return 0;
    return width_n(utf8, NULL, f);
}

int cz_gfx_text_n(int x, int y, const char *utf8, size_t n, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    if (!utf8 || !f)
        return x;
    return text_n(x, y, utf8, utf8 + n, f, fg, bg);
}

int cz_gfx_text_width_n(const char *utf8, size_t n, const cz_font_t *f)
{
    if (!utf8 || !f)
        return 0;
    return width_n(utf8, utf8 + n, f);
}

void cz_gfx_text_center(int y, const char *utf8, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    if (!utf8 || !f)
        return;
    cz_rect_t c = tgt->clip;
    int w = width_n(utf8, NULL, f);
    text_n(c.x0 + (c.x1 - c.x0 - w) / 2, y, utf8, NULL, f, fg, bg);
}

int cz_gfx_text_right(int x_right, int y, const char *utf8, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    if (!utf8 || !f)
        return x_right;
    int x = x_right - width_n(utf8, NULL, f);
    text_n(x, y, utf8, NULL, f, fg, bg);
    return x;
}

size_t cz_gfx_text_fit_len(const char *utf8, int max_w, const cz_font_t *f)
{
    const char *s = utf8, *last = utf8;
    int w = 0;
    u32 cp;
    while ((cp = next_cp(&s, NULL)) != 0) {
        w += cz_font_advance(f, cp);
        if (w > max_w)
            break;
        last = s;
    }
    return (size_t)(last - utf8);
}

static const char *ellipsis_for(const cz_font_t *f)
{
    return cz_font_has(f, 0x2026) ? "\xE2\x80\xA6" : "..";
}

int cz_gfx_text_fit(int x, int y, const char *utf8, int max_w, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    if (!utf8 || !f || max_w <= 0)
        return x;
    if (width_n(utf8, NULL, f) <= max_w)
        return text_n(x, y, utf8, NULL, f, fg, bg);
    const char *ell = ellipsis_for(f);
    int ew = width_n(ell, NULL, f);
    size_t n = cz_gfx_text_fit_len(utf8, max_w - ew, f);
    /* do not leave a dangling space before the ellipsis */
    while (n > 0 && utf8[n - 1] == ' ')
        n--;
    x = text_n(x, y, utf8, utf8 + n, f, fg, bg);
    return text_n(x, y, ell, NULL, f, fg, bg);
}

/* ======================================================================
 * word wrap
 * ====================================================================== */
static bool breakable_after(u32 cp) { return cp >= 0x2E80 && cp < 0xFF00; }   /* CJK: anywhere */

int cz_gfx_text_box(const cz_rect_t *box, const char *utf8, const cz_font_t *f, cz_color_t fg,
                    cz_color_t bg, int align, int line_h, bool draw)
{
    if (!box || !utf8 || !f)
        return 0;
    int maxw = box->x1 - box->x0;
    int lh = line_h > 0 ? line_h : f->height;
    int lines = 0;
    const char *p = utf8;
    while (*p) {
        const char *ls = p, *q = p, *brk_end = NULL, *brk_next = NULL, *end, *next;
        int w = 0;
        for (;;) {
            if (!*q || *q == '\n') {
                end = q;
                next = *q ? q + 1 : q;
                break;
            }
            const char *before = q;
            u32 cp = next_cp(&q, NULL);
            int a = cz_font_advance(f, cp);
            if (w + a > maxw && before != ls) {
                if (brk_end) {
                    end = brk_end;
                    next = brk_next;
                } else {
                    end = before;
                    next = before;
                }
                while (*next == ' ')     /* swallow the spaces at the wrap point */
                    next++;
                break;
            }
            w += a;
            if (cp == ' ') {
                brk_end = before;
                brk_next = q;
            } else if (breakable_after(cp)) {
                brk_end = q;
                brk_next = q;
            }
        }
        int y = box->y0 + lines * lh;
        if (draw && y + f->height <= box->y1) {
            int lw = width_n(ls, end, f), x = box->x0;
            if (align == CZ_ALIGN_CENTER)
                x += (maxw - lw) / 2;
            else if (align == CZ_ALIGN_RIGHT)
                x += maxw - lw;
            text_n(x, y + (lh - f->height) / 2, ls, end, f, fg, bg);
        }
        lines++;
        p = next;
    }
    return lines;
}
