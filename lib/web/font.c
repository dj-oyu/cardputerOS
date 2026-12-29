/* The kernel's bitmap fonts as TrueType files for the page renderer: every glyph is the outline of its
 * pixels.  A text of 16 px shows the pixels of the bitmap; other sizes are scaled, with smoothed edges.
 * Portable: tests/host/web builds it too. */
#include <cz/away.h>
#include <cz/gfx.h>
#include <cz/mem.h>
#include <string.h>
#include "web.h"

#define U     16                 /* font units a pixel */
#define EM    (16 * U)
#define SPLIT 0x2E80u            /* below: letters and signs; from here on: Japanese */
#define TABLES 10
#define SIDE  18                 /* a glyph and an empty pixel around it */

typedef struct { u8 *p; size_t n, cap; bool bad; } buf_t;

static u8 *room(buf_t *b, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = CZ_MAX(b->cap * 2, b->n + n + 4096);
        u8 *p = b->bad ? NULL : cz_realloc(b->p, cap);
        if (!p) {
            b->bad = true;
            return NULL;
        }
        b->p = p;
        b->cap = cap;
    }
    b->n += n;
    return b->p + b->n - n;
}

static void put(buf_t *b, u32 v, int bytes)
{
    u8 *p = room(b, (size_t)bytes);
    while (p && bytes--)
        *p++ = (u8)(v >> (8 * bytes));
}

static void put16s(buf_t *b, const i16 *v, int n)
{
    for (int i = 0; i < n; i++)
        put(b, (u16)v[i], 2);
}

/* ---- outlines ---- */

typedef struct { i16 x, y; } pt_t;
typedef struct {
    u8  px[SIDE + 1][SIDE + 1];  /* [y + 1][x + 1] */
    int w, h;
    pt_t pt[2 * SIDE * SIDE];
    u16 end[SIDE * SIDE];
    int npt, nend;
} shape_t;

static bool at(const shape_t *s, int x, int y) { return s->px[y + 1][x + 1]; }

/* Is there an edge from the corner (x, y) in direction d (right, down, left, up) with ink on its right? */
static bool edge(const shape_t *s, int x, int y, int d)
{
    switch (d) {
    case 0: return x < s->w && at(s, x, y) && !at(s, x, y - 1);
    case 1: return y < s->h && at(s, x - 1, y) && !at(s, x, y);
    case 2: return x > 0 && at(s, x - 1, y - 1) && !at(s, x - 1, y);
    default: return y > 0 && at(s, x, y - 1) && !at(s, x - 1, y - 1);
    }
}

/* The closed lines around the ink: right-hand ones outside, left-hand ones around holes. */
static void trace(shape_t *s)
{
    static const i8 dx[] = { 1, 0, -1, 0 }, dy[] = { 0, 1, 0, -1 };
    bool seen[SIDE + 1][SIDE + 1] = { { false } };    /* the edges to the right; every line has one */
    s->npt = s->nend = 0;
    for (int y0 = 0; y0 <= s->h; y0++)
        for (int x0 = 0; x0 < s->w; x0++) {
            if (seen[y0][x0] || !edge(s, x0, y0, 0) || (x0 && edge(s, x0 - 1, y0, 0)))
                continue;        /* in the middle of a line: its beginning comes first */
            int x = x0, y = y0, d = 0;
            do {
                s->pt[s->npt++] = (pt_t){ (i16)x, (i16)y };
                do {
                    if (d == 0)
                        seen[y][x] = true;
                    x += dx[d];
                    y += dy[d];
                } while (!edge(s, x, y, (d + 1) & 3) && edge(s, x, y, d));
                d = edge(s, x, y, (d + 1) & 3) ? (d + 1) & 3 : (d + 3) & 3;
            } while (x != x0 || y != y0 || d);
            s->end[s->nend++] = (u16)(s->npt - 1);
        }
}

/* ---- the file ---- */

typedef struct {
    buf_t glyf, loca, hmtx, cmap;
    u32 n, groups, last;         /* glyphs; runs in the cmap, the last character in it */
    int smear;                   /* 1: every pixel also inks the one after it */
    int max_pt, max_end, x_height, cap_height;
} font_t;

/* top: of the bitmap, in pixels above the baseline; unit: font units a pixel. */
static void add_glyph(font_t *f, shape_t *s, const cz_glyph_t *g, int top, int unit, u32 cp)
{
    put(&f->loca, (u32)f->glyf.n, 4);
    put(&f->hmtx, (u32)(g->adv * unit), 2);
    memset(s->px, 0, sizeof s->px);
    s->w = CZ_MIN(g->w + f->smear, SIDE - 1);
    s->h = CZ_MIN(g->h, SIDE - 1);
    int x1 = s->w, x2 = 0, y1 = s->h, y2 = 0;
    for (int y = 0; y < s->h; y++)
        for (int x = 0; x < s->w; x++) {
            const u8 *row = g->bits + y * ((g->w + 7) / 8);
            if ((x < g->w && row[x / 8] & (0x80 >> (x & 7))) || (f->smear && x && row[(x - 1) / 8] & (0x80 >> ((x - 1) & 7)))) {
                s->px[y + 1][x + 1] = 1;
                x1 = CZ_MIN(x1, x), x2 = CZ_MAX(x2, x + 1);
                y1 = CZ_MIN(y1, y), y2 = CZ_MAX(y2, y + 1);
            }
        }
    put(&f->hmtx, x2 ? (u32)(x1 * unit) : 0, 2);
    if (cp == 'x')
        f->x_height = (top - y1) * unit;
    if (cp == 'H')
        f->cap_height = (top - y1) * unit;
    if (x2) {
        trace(s);
        f->max_pt = CZ_MAX(f->max_pt, s->npt);
        f->max_end = CZ_MAX(f->max_end, s->nend);
        put16s(&f->glyf, (const i16[]){ (i16)s->nend, (i16)(x1 * unit), (i16)((top - y2) * unit), (i16)(x2 * unit),
                                        (i16)((top - y1) * unit) }, 5);
        for (int i = 0; i < s->nend; i++)
            put(&f->glyf, s->end[i], 2);
        put(&f->glyf, 0, 2);     /* no instructions */
        /* On the line; 2, 4: a byte for x, y; 16, 32: it is positive, or without a byte: no change. */
        for (int pass = 0; pass < 3; pass++) {
            int px = 0, py = 0;
            for (int i = 0; i < s->npt; i++) {
                int x = s->pt[i].x * unit, y = (top - s->pt[i].y) * unit, dx = x - px, dy = y - py;
                if (pass == 0)
                    put(&f->glyf, 1u | (dx ? 2 : 0) | (dx >= 0 ? 16 : 0) | (dy ? 4 : 0) | (dy >= 0 ? 32 : 0), 1);
                else if (pass == 1 ? dx : dy)
                    put(&f->glyf, (u32)CZ_MAX(pass == 1 ? dx : dy, pass == 1 ? -dx : -dy), 1);
                px = x;
                py = y;
            }
        }
        while (f->glyf.n & 3)
            put(&f->glyf, 0, 1);
    }
    if (cp) {
        if (f->groups && cp == f->last + 1) {
            u8 *p = f->cmap.p + f->cmap.n - 8;
            for (int i = 0; i < 4 && !f->cmap.bad; i++)
                p[i] = (u8)(cp >> (24 - 8 * i));
        } else {
            put(&f->cmap, cp, 4);
            put(&f->cmap, cp, 4);
            put(&f->cmap, f->n, 4);
            f->groups++;
        }
        f->last = cp;
    }
    f->n++;
}

static void put_names(buf_t *b, const char *family, const char *ps)
{
    size_t a = strlen(family), c = strlen(ps);
    put16s(b, (const i16[]){ 0, 2, 6 + 2 * 12, 3, 1, 0x409, 1, (i16)(2 * a), 0, 3, 1, 0x409, 6, (i16)(2 * c), (i16)(2 * a) }, 15);
    for (size_t i = 0; i < a; i++)
        put(b, (u8)family[i], 2);
    for (size_t i = 0; i < c; i++)
        put(b, (u8)ps[i], 2);
}

static u8 *make(int which, size_t *len)
{
    bool japanese = which == WEB_FONT_JAPANESE, bold = which == WEB_FONT_LATIN_BOLD;
    static const u8 box[] = { 0xFC, 0x84, 0x84, 0x84, 0x84, 0x84, 0x84, 0x84, 0xFC };    /* for what no font has */
    font_t f = { .smear = bold };
    shape_t *s = cz_malloc(sizeof *s);
    buf_t out = { 0 }, t[TABLES] = { { 0 } };
    if (!s)
        return NULL;
    add_glyph(&f, s, &(cz_glyph_t){ .bits = box, .w = 7, .h = 9, .adv = 7 }, 9, U, 0);
    for (u32 cp = japanese ? SPLIT : 0x20; cp < (japanese ? 0x10000 : SPLIT); cp++) {
        cz_glyph_t g;
        if (cp % 64 == 0)
            cz_breathe();
        if (cz_font_lookup(&cz_font_8x16, cp, &g)) {
            if (g.bits)
                add_glyph(&f, s, &g, cz_font_8x16.baseline - g.dy, U, cp);
        } else if (cz_font_lookup(&cz_font_6x8, cp, &g) && g.bits) {
            add_glyph(&f, s, &g, cz_font_6x8.baseline - g.dy, 2 * U, cp);    /* 8 rows: too small as they are */
        }
    }
    cz_free(s);
    put(&f.loca, (u32)f.glyf.n, 4);

    /* A page looks for "serif" when it finds none of its fonts.  Japanese comes in when a character is missing. */
    const int up = 13 * U, down = -4 * U, gap = U;
    static const char tags[] = "OS/2cmapglyfheadhheahmtxlocamaxpnamepost";
    put16s(&t[0], (const i16[]){ 4, 8 * U, bold ? 700 : 400, 5, 0, EM / 2, EM / 2, 0, 0, EM / 2, EM / 2, 0, EM / 2, U, 5 * U, 0 }, 16);
    put16s(&t[0], (const i16[21]){ [15] = bold ? 0x20 : 0x40, 0x20, -1, (i16)up, (i16)down, (i16)gap }, 21);
    put16s(&t[0], (const i16[]){ (i16)up, (i16)-down, 0, 0, 0, 0, (i16)f.x_height, (i16)f.cap_height, 0, 0x20, 1 }, 11);
    put16s(&t[1], (const i16[]){ 0, 1, 3, 10, 0, 12, 12, 0 }, 8);
    put(&t[1], 16 + 12 * f.groups, 4);
    put(&t[1], 0, 4);
    put(&t[1], f.groups, 4);
    u8 *p = f.cmap.bad ? NULL : room(&t[1], f.cmap.n);
    if (p)
        memcpy(p, f.cmap.p, f.cmap.n);
    t[2] = f.glyf;
    put16s(&t[3], (const i16[]){ 1, 0, 1, 0, 0, 0, 0x5F0F, 0x3CF5, 3, EM, 0, 0, 0, 0, 0, 0, 0, 0, 0, (i16)down, SIDE * U, (i16)up,
                                 bold, 8, 2, 1, 0 }, 27);
    put16s(&t[4], (const i16[18]){ 1, 0, (i16)up, (i16)down, (i16)gap, SIDE * U, [9] = 1, [17] = (i16)f.n }, 18);
    t[5] = f.hmtx;
    t[6] = f.loca;
    put16s(&t[7], (const i16[16]){ 1, 0, (i16)f.n, (i16)f.max_pt, (i16)f.max_end, [7] = 2 }, 16);
    if (japanese)
        put_names(&t[8], "Built-in Japanese", "z-Japanese");
    else
        put_names(&t[8], "serif", bold ? "z-LatinBold" : "z-Latin");

    put16s(&t[9], (const i16[16]){ 3, 0, 0, 0, -2 * U, U }, 16);

    size_t place = 12 + 16 * TABLES;
    bool bad = f.cmap.bad;
    put(&out, 0x00010000, 4);
    put16s(&out, (const i16[]){ TABLES, 128, 3, 16 * TABLES - 128 }, 4);
    for (int i = 0; i < TABLES; i++) {
        p = room(&out, 4);
        if (p)
            memcpy(p, tags + 4 * i, 4);
        put(&out, 0, 4);         /* a checksum, which the renderer does not look at */
        put(&out, (u32)place, 4);
        put(&out, (u32)t[i].n, 4);
        place += (t[i].n + 3) & ~(size_t)3;
        bad |= t[i].bad;
    }
    for (int i = 0; i < 9 && !bad; i++) {
        size_t n = (t[i].n + 3) & ~(size_t)3;
        p = room(&out, n);
        if (p) {
            memset(p + n - 4, 0, 4);
            memcpy(p, t[i].p, t[i].n);
        }
    }
    for (int i = 0; i < TABLES; i++)
        cz_free(t[i].p);
    cz_free(f.cmap.p);
    if (bad || out.bad) {
        cz_free(out.p);
        return NULL;
    }
    *len = out.n;
    return out.p;
}

/* A third of a second of work: not on core 0, where sound would stop. */
typedef struct { int which; size_t *len; u8 *font; } job_t;
static int make_job(void *arg)
{
    job_t *j = arg;
    j->font = make(j->which, j->len);
    return 0;
}

u8 *web_font(int which, size_t *len)
{
    job_t j = { which, len, NULL };
    cz_away(make_job, &j, 16384);
    return j.font;
}
