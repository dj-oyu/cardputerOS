/* Frame buffer graphics: targets, clipping, dirty tracking, primitives and
 * presentation (owner: gui/gfx).
 *
 * The screen is a static 320x170 RGB565 buffer.  Every primitive clips to
 * the target's clip rectangle and adds its clipped bounding box to the
 * target's dirty rectangle; cz_gfx_present() sends the bounding box of
 * everything drawn since the last present with a single cz_display_flush().
 * Overlays (toasts, OSD) are composited into a second buffer at present
 * time so the app frame buffer is never damaged by them.
 */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <string.h>
#include "gfx_priv.h"

#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT

static u16 fb_main[W * H] CZ_ALIGNED(64);
static u16 fb_comp[W * H] CZ_ALIGNED(64);   /* composite (app + overlays) */

static cz_gfx_t screen = { fb_main, W, H, { 0, 0, W, H }, { 0, 0, 0, 0 } };
static cz_gfx_t comp = { fb_comp, W, H, { 0, 0, W, H }, { 0, 0, 0, 0 } };
cz_gfx_t *cz__gfx_tgt = &screen;
#define tgt cz__gfx_tgt
static cz_rect_t limit = { 0, 0, W, H };

static cz_mutex_t present_mx = CZ_MUTEX_INIT(present_mx);
static cz_gfx_overlay_fn ov_fn;
static cz_rect_t ov_bounds;
static const u16 *direct_px;        /* cz_gfx_direct(): on the panel, not in fb_main */
static u32 n_flush;
static u64 n_pixels;

/* ======================================================================
 * targets & clipping
 * ====================================================================== */
cz_gfx_t *cz_gfx(void) { return &screen; }

static cz_rect_t bounds_of(const cz_gfx_t *g)
{
    cz_rect_t b = { 0, 0, g->width, g->height };
    return b;
}

cz_gfx_t *cz_gfx_set_target(cz_gfx_t *t)
{
    cz_gfx_t *prev = tgt;
    tgt = t ? t : &screen;
    return prev;
}

void cz_gfx_surface_init(cz_gfx_t *s, u16 *pixels, int w, int h)
{
    s->fb = pixels;
    s->width = w;
    s->height = h;
    s->clip = cz_rect_xywh(0, 0, w, h);
    s->dirty = cz_rect_xywh(0, 0, 0, 0);
}

void cz_gfx_set_clip(const cz_rect_t *r)
{
    cz_rect_t b = bounds_of(tgt);
    cz_rect_t c;
    cz_rect_intersect(&c, r ? r : &b, &b);
    if (tgt == &screen)
        cz_rect_intersect(&c, &c, &limit);
    tgt->clip = c;
}

void cz_gfx_get_clip(cz_rect_t *out) { *out = tgt->clip; }

void cz_gfx_set_limit(const cz_rect_t *r)
{
    cz_rect_t b = bounds_of(&screen);
    if (r)
        cz_rect_intersect(&limit, r, &b);
    else
        limit = b;
    screen.clip = limit;
}

void cz_gfx_get_limit(cz_rect_t *out) { *out = limit; }

void cz_gfx_save(cz_gfx_state_t *s)
{
    s->target = tgt;
    s->clip = screen.clip;
    s->limit = limit;
    s->target_clip = tgt->clip;
}

void cz_gfx_restore(const cz_gfx_state_t *s)
{
    limit = s->limit;
    screen.clip = s->clip;
    tgt = s->target;
    tgt->clip = s->target_clip;
}

/* ======================================================================
 * dirty tracking
 * ====================================================================== */
void cz__gfx_mark(cz_gfx_t *g, int x0, int y0, int x1, int y1)
{
    cz_rect_t r = { x0, y0, x1, y1 };
    if (!cz_rect_intersect(&r, &r, &g->clip))
        return;
    cz_rect_union(&g->dirty, &r);
}

void cz_gfx_invalidate(const cz_rect_t *r)
{
    cz_rect_t b = bounds_of(&screen), c;
    if (cz_rect_intersect(&c, r ? r : &b, &b))
        cz_rect_union(&screen.dirty, &c);
}

bool cz_gfx_pending(void) { return !cz_rect_empty(&screen.dirty); }

/* ======================================================================
 * primitives
 * ====================================================================== */
static inline void fill16(u16 *p, u16 c, int n)
{
    /* align to 8 bytes, then 64-bit stores */
    while (n > 0 && ((uintptr_t)p & 7)) {
        *p++ = c;
        n--;
    }
    u64 v = c * 0x0001000100010001ULL;
    u64 *q = (u64 *)p;
    while (n >= 4) {
        *q++ = v;
        n -= 4;
    }
    p = (u16 *)q;
    while (n-- > 0)
        *p++ = c;
}

/* clipped fill without dirty marking */
void cz__gfx_fill(cz_gfx_t *g, int x, int y, int w, int h, cz_color_t c)
{
    cz_rect_t r = { x, y, x + w, y + h };
    if (w <= 0 || h <= 0 || !cz_rect_intersect(&r, &r, &g->clip))
        return;
    int n = r.x1 - r.x0;
    u16 *row = g->fb + r.y0 * g->width + r.x0;
    for (int yy = r.y0; yy < r.y1; yy++, row += g->width)
        fill16(row, c, n);
}

static inline void put(cz_gfx_t *g, int x, int y, cz_color_t c)
{
    if (x >= g->clip.x0 && x < g->clip.x1 && y >= g->clip.y0 && y < g->clip.y1)
        g->fb[y * g->width + x] = c;
}

void cz_gfx_clear(cz_color_t c)
{
    cz_rect_t r = tgt->clip;
    cz__gfx_fill(tgt, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, c);
    cz__gfx_mark(tgt, r.x0, r.y0, r.x1, r.y1);
}

void cz_gfx_pixel(int x, int y, cz_color_t c)
{
    if (x >= tgt->clip.x0 && x < tgt->clip.x1 && y >= tgt->clip.y0 && y < tgt->clip.y1) {
        tgt->fb[y * tgt->width + x] = c;
        cz__gfx_mark(tgt, x, y, x + 1, y + 1);
    }
}

void cz_gfx_fill_rect(int x, int y, int w, int h, cz_color_t c)
{
    if (w <= 0 || h <= 0)
        return;
    cz__gfx_fill(tgt, x, y, w, h, c);
    cz__gfx_mark(tgt, x, y, x + w, y + h);
}

void cz_gfx_hline(int x, int y, int w, cz_color_t c) { cz_gfx_fill_rect(x, y, w, 1, c); }
void cz_gfx_vline(int x, int y, int h, cz_color_t c) { cz_gfx_fill_rect(x, y, 1, h, c); }

void cz_gfx_rect(int x, int y, int w, int h, cz_color_t c)
{
    if (w <= 0 || h <= 0)
        return;
    cz__gfx_fill(tgt, x, y, w, 1, c);
    cz__gfx_fill(tgt, x, y + h - 1, w, 1, c);
    cz__gfx_fill(tgt, x, y, 1, h, c);
    cz__gfx_fill(tgt, x + w - 1, y, 1, h, c);
    cz__gfx_mark(tgt, x, y, x + w, y + h);
}

static void line_raw(cz_gfx_t *g, int x0, int y0, int x1, int y1, cz_color_t c)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    /* trivially reject lines entirely outside the clip */
    if (CZ_MAX(x0, x1) < g->clip.x0 || CZ_MIN(x0, x1) >= g->clip.x1 ||
        CZ_MAX(y0, y1) < g->clip.y0 || CZ_MIN(y0, y1) >= g->clip.y1)
        return;
    for (int guard = 0; guard < 4096; guard++) {
        put(g, x0, y0, c);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

void cz_gfx_line(int x0, int y0, int x1, int y1, cz_color_t c)
{
    if (y0 == y1) {
        cz_gfx_hline(CZ_MIN(x0, x1), y0, (x0 > x1 ? x0 - x1 : x1 - x0) + 1, c);
        return;
    }
    if (x0 == x1) {
        cz_gfx_vline(x0, CZ_MIN(y0, y1), (y0 > y1 ? y0 - y1 : y1 - y0) + 1, c);
        return;
    }
    line_raw(tgt, x0, y0, x1, y1, c);
    cz__gfx_mark(tgt, CZ_MIN(x0, x1), CZ_MIN(y0, y1), CZ_MAX(x0, x1) + 1, CZ_MAX(y0, y1) + 1);
}

void cz_gfx_line_w(int x0, int y0, int x1, int y1, int width, cz_color_t c)
{
    if (width <= 1) {
        cz_gfx_line(x0, y0, x1, y1, c);
        return;
    }
    int lo = -(width - 1) / 2, hi = width / 2;
    int adx = x1 > x0 ? x1 - x0 : x0 - x1, ady = y1 > y0 ? y1 - y0 : y0 - y1;
    for (int o = lo; o <= hi; o++) {
        if (adx >= ady)
            line_raw(tgt, x0, y0 + o, x1, y1 + o, c);   /* mostly horizontal: stack vertically */
        else
            line_raw(tgt, x0 + o, y0, x1 + o, y1, c);
    }
    cz__gfx_mark(tgt, CZ_MIN(x0, x1) + lo, CZ_MIN(y0, y1) + lo, CZ_MAX(x0, x1) + hi + 1,
                 CZ_MAX(y0, y1) + hi + 1);
}

/* ---- anti-aliased rounded shapes ------------------------------------------
 * A rounded box is the w x h rectangle at x,y (pixel edges) whose corners are
 * quarter circles of radius rad around the corners of the inner rectangle
 * [x + rad, x + w - rad] x [y + rad, y + h - rad].  A pixel's coverage is
 * estimated from the distance d of its centre to that inner rectangle:
 * 0.5 + rad - d, clamped to 0..1 (a one pixel wide ramp centred on the
 * outline).  A ring is the same shape minus the box inset by one pixel (same
 * inner rectangle, radius rad - 1): a 1 px outline along the inside edge.
 * Circles are boxes of 2r + 1 pixels with rad = r + 0.5, so both keep the
 * size and centre the old aliased versions had.
 * Partially covered pixels are blended over what the target already holds. */
static inline u8 coverage(float rad, float d, bool ring)
{
    float a = rad + 0.5f - d;
    a = a <= 0.0f ? 0.0f : a >= 1.0f ? 1.0f : a;
    if (ring) {
        float in = rad - 0.5f - d;
        a -= in <= 0.0f ? 0.0f : in >= 1.0f ? 1.0f : in;
    }
    return (u8)(a * 255.0f + 0.5f);
}

static inline void blend_px(u16 *p, cz_color_t c, u8 a)
{
    if (a == 255)
        *p = c;
    else if (a)
        *p = cz_color_blend(c, *p, a);
}

static void aa_box(cz_gfx_t *g, int x, int y, int w, int h, float rad, cz_color_t c, bool ring)
{
    cz_rect_t box = { x, y, x + w, y + h }, d;
    if (w <= 0 || h <= 0 || !cz_rect_intersect(&d, &box, &g->clip))
        return;
    /* columns that need a per-pixel coverage on each side; the columns
     * between them lie inside the inner rectangle horizontally (dx = 0) */
    int side = (int)rad;
    if ((float)side < rad)
        side++;
    side = CZ_MIN(side, w / 2);
    float ix0 = (float)x + rad, ix1 = (float)(x + w) - rad;
    float iy0 = (float)y + rad, iy1 = (float)(y + h) - rad;
    int m0 = CZ_MAX(x + side, d.x0), m1 = CZ_MIN(x + w - side, d.x1);
    for (int py = d.y0; py < d.y1; py++) {
        float fy = (float)py + 0.5f;
        float dy = fy < iy0 ? iy0 - fy : fy > iy1 ? fy - iy1 : 0.0f;
        u16 *row = g->fb + py * g->width;
        if (dy == 0.0f && !ring) {             /* straight part of a filled box */
            fill16(row + d.x0, c, d.x1 - d.x0);
            continue;
        }
        u8 am = coverage(rad, dy, ring);
        if (am == 255)
            fill16(row + m0, c, m1 - m0);
        else if (am)
            for (int px = m0; px < m1; px++)
                blend_px(row + px, c, am);
        for (int pass = 0; pass < 2; pass++) {
            int a0 = pass ? x + w - side : x, a1 = pass ? x + w : x + side;
            a0 = CZ_MAX(a0, d.x0);
            a1 = CZ_MIN(a1, d.x1);
            for (int px = a0; px < a1; px++) {
                float fx = (float)px + 0.5f;
                float dx = fx < ix0 ? ix0 - fx : fx > ix1 ? fx - ix1 : 0.0f;
                float dist = dx == 0.0f ? dy : __builtin_sqrtf(dx * dx + dy * dy);
                blend_px(row + px, c, coverage(rad, dist, ring));
            }
        }
    }
}

void cz_gfx_round_rect(int x, int y, int w, int h, int r, cz_color_t c, bool fill)
{
    if (w <= 0 || h <= 0)
        return;
    r = CZ_CLAMP(r, 0, CZ_MIN(w, h) / 2);
    if (r == 0) {
        if (fill)
            cz_gfx_fill_rect(x, y, w, h, c);
        else
            cz_gfx_rect(x, y, w, h, c);
        return;
    }
    aa_box(tgt, x, y, w, h, (float)r, c, !fill);
    cz__gfx_mark(tgt, x, y, x + w, y + h);
}

void cz_gfx_circle(int cx, int cy, int r, cz_color_t c, bool fill)
{
    if (r < 0)
        return;
    aa_box(tgt, cx - r, cy - r, 2 * r + 1, 2 * r + 1, (float)r + 0.5f, c, !fill);
    cz__gfx_mark(tgt, cx - r, cy - r, cx + r + 1, cy + r + 1);
}

/* source rectangle of a w x h image placed at x,y, clipped: returns false if invisible */
static bool clip_src(cz_gfx_t *g, int x, int y, int w, int h, cz_rect_t *dst, int *sx, int *sy)
{
    cz_rect_t r = { x, y, x + w, y + h };
    if (w <= 0 || h <= 0 || !cz_rect_intersect(dst, &r, &g->clip))
        return false;
    *sx = dst->x0 - x;
    *sy = dst->y0 - y;
    return true;
}

void cz_gfx_blit(int x, int y, int w, int h, const u16 *pixels)
{
    cz_rect_t d;
    int sx, sy;
    if (!pixels || !clip_src(tgt, x, y, w, h, &d, &sx, &sy))
        return;
    int n = d.x1 - d.x0;
    for (int yy = d.y0; yy < d.y1; yy++, sy++)
        memcpy(tgt->fb + yy * tgt->width + d.x0, pixels + sy * w + sx, (size_t)n * 2);
    cz_rect_union(&tgt->dirty, &d);
}

void cz_gfx_blit_key(int x, int y, int w, int h, const u16 *pixels, u16 transparent)
{
    cz_rect_t d;
    int sx, sy;
    if (!pixels || !clip_src(tgt, x, y, w, h, &d, &sx, &sy))
        return;
    for (int yy = d.y0; yy < d.y1; yy++, sy++) {
        const u16 *s = pixels + sy * w + sx;
        u16 *o = tgt->fb + yy * tgt->width + d.x0;
        for (int xx = d.x0; xx < d.x1; xx++, s++, o++)
            if (*s != transparent)
                *o = *s;
    }
    cz_rect_union(&tgt->dirty, &d);
}

void cz__gfx_bits(cz_gfx_t *g, int x, int y, int w, int h, const u8 *bits, cz_color_t fg)
{
    cz_rect_t d;
    int sx, sy;
    if (!bits || !clip_src(g, x, y, w, h, &d, &sx, &sy))
        return;
    int stride = (w + 7) / 8;
    for (int yy = d.y0; yy < d.y1; yy++, sy++) {
        const u8 *row = bits + sy * stride;
        u16 *o = g->fb + yy * g->width + d.x0;
        for (int i = sx, xx = d.x0; xx < d.x1; xx++, i++, o++)
            if (row[i >> 3] & (0x80 >> (i & 7)))
                *o = fg;
    }
}

void cz_gfx_bitmap1(int x, int y, int w, int h, const u8 *bits, cz_color_t fg, cz_color_t bg, bool transparent_bg)
{
    if (!bits || w <= 0 || h <= 0)
        return;
    if (!transparent_bg)
        cz__gfx_fill(tgt, x, y, w, h, bg);
    cz__gfx_bits(tgt, x, y, w, h, bits, fg);
    cz__gfx_mark(tgt, x, y, x + w, y + h);
}

void cz_gfx_fill_gradient(int x, int y, int w, int h, cz_color_t top, cz_color_t bottom)
{
    if (w <= 0 || h <= 0)
        return;
    for (int i = 0; i < h; i++) {
        u8 a = h > 1 ? (u8)(255 - (i * 255) / (h - 1)) : 255;
        cz__gfx_fill(tgt, x, y + i, w, 1, cz_color_blend(top, bottom, a));
    }
    cz__gfx_mark(tgt, x, y, x + w, y + h);
}

void cz_gfx_fill_rect_alpha(int x, int y, int w, int h, cz_color_t c, u8 alpha)
{
    cz_rect_t d;
    int sx, sy;
    if (!clip_src(tgt, x, y, w, h, &d, &sx, &sy))
        return;
    for (int yy = d.y0; yy < d.y1; yy++) {
        u16 *o = tgt->fb + yy * tgt->width + d.x0;
        for (int xx = d.x0; xx < d.x1; xx++, o++)
            *o = cz_color_blend(c, *o, alpha);
    }
    cz_rect_union(&tgt->dirty, &d);
}

void cz_gfx_alpha_mask(int x, int y, int w, int h, const u8 *alpha, cz_color_t fg)
{
    cz_rect_t d;
    int sx, sy;
    if (!alpha || !clip_src(tgt, x, y, w, h, &d, &sx, &sy))
        return;
    for (int yy = d.y0; yy < d.y1; yy++, sy++) {
        const u8 *a = alpha + sy * w + sx;
        u16 *o = tgt->fb + yy * tgt->width + d.x0;
        for (int xx = d.x0; xx < d.x1; xx++, a++, o++) {
            if (*a == 255)
                *o = fg;
            else if (*a)
                *o = cz_color_blend(fg, *o, *a);
        }
    }
    cz_rect_union(&tgt->dirty, &d);
}

void cz_gfx_scroll(int x, int y, int w, int h, int dy, cz_color_t fill)
{
    cz_rect_t d;
    int sx, sy;
    if (!clip_src(tgt, x, y, w, h, &d, &sx, &sy))
        return;
    int rows = d.y1 - d.y0, n = d.x1 - d.x0, stride = tgt->width;
    if (dy >= rows || -dy >= rows) {
        cz__gfx_fill(tgt, d.x0, d.y0, n, rows, fill);
    } else if (dy > 0) {
        for (int yy = d.y1 - 1; yy >= d.y0 + dy; yy--)
            memmove(tgt->fb + yy * stride + d.x0, tgt->fb + (yy - dy) * stride + d.x0, (size_t)n * 2);
        cz__gfx_fill(tgt, d.x0, d.y0, n, dy, fill);
    } else if (dy < 0) {
        int up = -dy;
        for (int yy = d.y0; yy < d.y1 - up; yy++)
            memmove(tgt->fb + yy * stride + d.x0, tgt->fb + (yy + up) * stride + d.x0, (size_t)n * 2);
        cz__gfx_fill(tgt, d.x0, d.y1 - up, n, up, fill);
    }
    cz_rect_union(&tgt->dirty, &d);
}

void cz_gfx_read(int x, int y, int w, int h, u16 *out)
{
    cz_rect_t b = bounds_of(tgt), r = { x, y, x + w, y + h }, d;
    if (!out || w <= 0 || h <= 0 || !cz_rect_intersect(&d, &r, &b))
        return;
    for (int yy = d.y0; yy < d.y1; yy++)
        memcpy(out + (yy - y) * w + (d.x0 - x), tgt->fb + yy * tgt->width + d.x0, (size_t)(d.x1 - d.x0) * 2);
}

/* ======================================================================
 * presentation
 * ====================================================================== */
void cz_gfx_set_overlay(cz_gfx_overlay_fn draw, const cz_rect_t *bounds)
{
    cz_rect_t b = bounds_of(&screen), nb = { 0, 0, 0, 0 };
    if (draw && bounds)
        cz_rect_intersect(&nb, bounds, &b);
    if (!cz_rect_empty(&ov_bounds))
        cz_gfx_invalidate(&ov_bounds);
    if (!cz_rect_empty(&nb))
        cz_gfx_invalidate(&nb);
    ov_fn = draw;
    ov_bounds = nb;
}

int cz_gfx_direct(const u16 *px)
{
    if (!px)
        return -CZ_EINVAL;
    if (ov_fn || !cz_display_is_on())
        return -CZ_EAGAIN;
    cz_mutex_lock(&present_mx);
    int rc = ov_fn ? -CZ_EAGAIN : cz_display_show(px);
    if (!rc) {
        direct_px = px;
        screen.dirty = cz_rect_xywh(0, 0, 0, 0);
        if (ov_fn)                    /* came up while we waited: shown at the next present */
            cz_gfx_invalidate(&ov_bounds);
    }
    cz_mutex_unlock(&present_mx);
    return rc;
}

void cz_gfx_direct_end(void)
{
    if (!direct_px)
        return;
    memcpy(fb_main, direct_px, sizeof(fb_main));
    direct_px = NULL;
    cz_gfx_invalidate(NULL);
}

bool cz_gfx_direct_active(void) { return direct_px != NULL; }

void cz_gfx_present(void)
{
    if (cz_rect_empty(&screen.dirty))
        return;
    if (!cz_display_is_on())
        return;                       /* keep the damage until the panel is back on */
    cz_mutex_lock(&present_mx);
    cz_gfx_direct_end();              /* an overlay over a direct picture */
    cz_rect_t r = screen.dirty, b = bounds_of(&screen);
    screen.dirty = cz_rect_xywh(0, 0, 0, 0);
    if (!cz_rect_intersect(&r, &r, &b)) {
        cz_mutex_unlock(&present_mx);
        return;
    }
    const u16 *src = fb_main;
    cz_rect_t ov;
    if (ov_fn && cz_rect_intersect(&ov, &r, &ov_bounds)) {
        cz_display_wait_idle();               /* fb_comp may still be read by DMA */
        int n = r.x1 - r.x0;
        for (int y = r.y0; y < r.y1; y++)
            memcpy(fb_comp + y * W + r.x0, fb_main + y * W + r.x0, (size_t)n * 2);
        cz_gfx_state_t st;
        cz_gfx_save(&st);
        tgt = &comp;
        comp.clip = r;
        ov_fn(&r);
        comp.dirty = cz_rect_xywh(0, 0, 0, 0);
        cz_gfx_restore(&st);
        src = fb_comp;
    }
    cz_display_flush(src, &r);
    n_flush++;
    n_pixels += (u64)cz_rect_area(&r);
    cz_mutex_unlock(&present_mx);
}

u32 cz_gfx_flush_count(void) { return n_flush; }
u64 cz_gfx_flush_pixels(void) { return n_pixels; }
