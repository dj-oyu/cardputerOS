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

typedef struct { i8 x, y; } pt_t;
typedef struct {
    u32 row[SIDE + 2];           /* row y of the ink is row[y + 1], pixel x its bit x + 1 */
    u32 seen[SIDE + 1];          /* edges to the right that trace() has walked */
    int w, h;
    pt_t pt[2 * SIDE * SIDE];
    u16 end[SIDE * SIDE];
    int npt, nend;
} shape_t;

/* The closed lines around the ink: right-hand ones outside, left-hand ones around holes. */
static void trace(shape_t *s)
{
    /* Bit x of go[y][d]: an edge from the corner (x, y) in direction d (right, down, left, up) with ink on its right. */
    u32 go[SIDE + 1][4];
    for (int y = 0; y <= s->h; y++) {
        const u32 below = s->row[y + 1], above = s->row[y];
        go[y][0] = (below & ~above) >> 1;
        go[y][1] = below & ~(below >> 1);
        go[y][2] = above & ~below;
        go[y][3] = (above >> 1) & ~above;
    }
    s->npt = s->nend = 0;
    for (int y0 = 0; y0 <= s->h; y0++) {
        /* Every line has an edge to the right; in the middle of one its beginning comes first. */
        for (u32 first; (first = go[y0][0] & ~(go[y0][0] << 1) & ~s->seen[y0]) != 0; ) {
            const int x0 = __builtin_ctz(first);
            int x = x0, y = y0;
            do {                 /* along a row at once, down or up by steps; at a corner to the right if there is a way */
                s->pt[s->npt++] = (pt_t){ (i8)x, (i8)y };
                int to = x + 1 + __builtin_ctz((go[y][1] | ~go[y][0]) >> (x + 1));
                s->seen[y] |= (1u << to) - (1u << x);
                x = to;
                int d = go[y][1] >> x & 1 ? 1 : 3;
                for (;;) {
                    s->pt[s->npt++] = (pt_t){ (i8)x, (i8)y };
                    const int turn = (d + 1) & 3, step = d == 1 ? 1 : -1;
                    do
                        y += step;
                    while (!(go[y][turn] >> x & 1) && (go[y][d] >> x & 1));
                    if (go[y][0] >> x & 1 && (d == 3 || !(go[y][2] >> x & 1)))
                        break;   /* to the right again */
                    s->pt[s->npt++] = (pt_t){ (i8)x, (i8)y };
                    /* to the left: until there is a way up, or no way on */
                    const u32 stop = (go[y][3] | ~go[y][2]) & ((1u << x) - 1);
                    x = 31 - __builtin_clz(stop | 1);
                    d = go[y][3] >> x & 1 ? 3 : 1;
                }
            } while (x != x0 || y != y0);
            s->end[s->nend++] = (u16)(s->npt - 1);
        }
    }
}

/* ---- the file ---- */

typedef struct {
    buf_t glyf, loca, hmtx, cmap;
    u32 n, groups, last;         /* glyphs; runs in the cmap, the last character in it */
    int smear;                   /* 1: every pixel also inks the one after it */
    int max_pt, max_end, x_height, cap_height;
} font_t;

static u8 *be(u8 *p, u32 v, int bytes)
{
    while (bytes--)
        *p++ = (u8)(v >> (8 * bytes));
    return p;
}

/* top: of the bitmap, in pixels above the baseline; unit: font units a pixel. */
static void add_glyph(font_t *f, shape_t *s, const cz_glyph_t *g, int top, int unit, u32 cp)
{
    put(&f->loca, (u32)f->glyf.n, 4);
    memset(s->row, 0, sizeof s->row);
    memset(s->seen, 0, sizeof s->seen);
    s->w = CZ_MIN(g->w + f->smear, SIDE - 1);
    s->h = CZ_MIN(g->h, SIDE - 1);
    const int stride = (g->w + 7) / 8;
    const u32 inside = (2u << s->w) - 2;
    u32 all = 0;
    int y1 = s->h, y2 = 0;
    for (int y = 0; y < s->h; y++) {
        const u8 *bits = g->bits + y * stride;
        u32 ink = 0;
        for (int x = 0; x < g->w && x < SIDE; x++)
            ink |= (u32)(bits[x / 8] >> (7 - (x & 7)) & 1) << (x + 1);
        if (f->smear)
            ink |= ink << 1;
        ink &= inside;
        s->row[y + 1] = ink;
        all |= ink;
        if (ink) {
            y1 = CZ_MIN(y1, y);
            y2 = y + 1;
        }
    }
    const int x1 = all ? __builtin_ctz(all) - 1 : s->w, x2 = all ? 31 - __builtin_clz(all) : 0;
    put(&f->hmtx, (u32)(g->adv * unit) << 16 | (all ? (u32)(x1 * unit) : 0), 4);
    if (cp == 'x')
        f->x_height = (top - y1) * unit;
    if (cp == 'H')
        f->cap_height = (top - y1) * unit;
    if (all) {
        trace(s);
        f->max_pt = CZ_MAX(f->max_pt, s->npt);
        f->max_end = CZ_MAX(f->max_end, s->nend);
        const size_t from = f->glyf.n, most = (size_t)(12 + 2 * s->nend + 3 * s->npt + 3);
        u8 *p = room(&f->glyf, most);
        if (p) {
            u8 *const start = p, xs[2 * SIDE * SIDE], ys[2 * SIDE * SIDE];
            int nx = 0, ny = 0, px = 0, py = 0;
            p = be(p, (u32)s->nend, 2);
            p = be(p, (u32)(x1 * unit), 2);
            p = be(p, (u32)((top - y2) * unit), 2);
            p = be(p, (u32)(x2 * unit), 2);
            p = be(p, (u32)((top - y1) * unit), 2);
            for (int i = 0; i < s->nend; i++)
                p = be(p, s->end[i], 2);
            p = be(p, 0, 2);     /* no instructions */
            /* On the line; 2, 4: a byte for x, y; 16, 32: it is positive, or without a byte: no change. */
            for (int i = 0; i < s->npt; i++) {
                const int x = s->pt[i].x * unit, y = (top - s->pt[i].y) * unit, dx = x - px, dy = y - py;
                *p++ = (u8)(1 | (dx ? 2 : 0) | (dx >= 0 ? 16 : 0) | (dy ? 4 : 0) | (dy >= 0 ? 32 : 0));
                if (dx)
                    xs[nx++] = (u8)CZ_MAX(dx, -dx);
                if (dy)
                    ys[ny++] = (u8)CZ_MAX(dy, -dy);
                px = x;
                py = y;
            }
            memcpy(p, xs, (size_t)nx);
            memcpy(p += nx, ys, (size_t)ny);
            p += ny;
            while ((p - start + (ptrdiff_t)from) & 3)
                *p++ = 0;
            f->glyf.n = from + (size_t)(p - start);
        }
    }
    if (cp) {
        if (f->groups && cp == f->last + 1) {
            if (!f->cmap.bad)
                be(f->cmap.p + f->cmap.n - 8, cp, 4);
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

/* A bit for each character that f or a font behind it may have. */
static void mark(u32 *has, const cz_font_t *f)
{
    for (int depth = 0; f && depth < 4; depth++, f = f->fallback) {
        if (f->glyph)
            memset(has, 0xFF, 0x10000 / 8);          /* only it knows */
        for (u32 cp = f->first; f->bitmap && cp <= f->last && cp < 0x10000; cp++)
            has[cp / 32] |= 1u << (cp & 31);
        for (u32 i = 0; f->ext_cp && i < f->ext_count; i++)
            has[f->ext_cp[i] / 32] |= 1u << (f->ext_cp[i] & 31);
    }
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
    u32 *has = cz_malloc(0x10000 / 8);
    buf_t out = { 0 }, t[TABLES] = { { 0 } };
    if (!s || !has) {
        cz_free(s);
        cz_free(has);
        return NULL;
    }
    memset(has, 0, 0x10000 / 8);
    mark(has, &cz_font_8x16);
    mark(has, &cz_font_6x8);
    add_glyph(&f, s, &(cz_glyph_t){ .bits = box, .w = 7, .h = 9, .adv = 7 }, 9, U, 0);
    for (u32 cp = japanese ? SPLIT : 0x20; cp < (japanese ? 0x10000 : SPLIT); cp++) {
        cz_glyph_t g;
        if (cp % 64 == 0)
            cz_breathe();
        if (!has[cp / 32]) {
            cp |= 31;            /* none of these */
            continue;
        }
        if (!(has[cp / 32] >> (cp & 31) & 1))
            continue;
        if (cz_font_lookup(&cz_font_8x16, cp, &g)) {
            if (g.bits)
                add_glyph(&f, s, &g, cz_font_8x16.baseline - g.dy, U, cp);
        } else if (cz_font_lookup(&cz_font_6x8, cp, &g) && g.bits) {
            add_glyph(&f, s, &g, cz_font_6x8.baseline - g.dy, 2 * U, cp);    /* 8 rows: too small as they are */
        }
    }
    cz_free(s);
    cz_free(has);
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
