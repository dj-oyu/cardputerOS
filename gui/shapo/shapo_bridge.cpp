/* gui/shapo - ShapoGFX 2D C bridge (owner: gui/shapo).
 *
 * extern "C" API of <cz/shapo.h> onto vendored ShapoGFX
 * (third_party/shapo-gfx).  Fixed static contexts; nothing allocates.
 * Screen slots mark their painted bounds dirty through cz_gfx_invalidate()
 * so cz_gfx_present() flushes exactly what ShapoGFX drew. */
extern "C" {
#include <cz/shapo.h>
#include <cz/gfx.h>
}
#include <string.h>
#include <new>

#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx2d/vg.hpp"
#include "shapoco/gfx2d/pixel.hpp"
#include "shapoco/gfx2d/surface.hpp"

#include "shapoco/gfx2d/font/ShapoSansMono_s08c07.h"
#include "shapoco/gfx2d/font/ShapoSansP_s12c09a01w02.h"
#include "shapoco/gfx2d/font/ShapoSansP_s21c16a01w03.h"

using namespace shapoco::gfx2d;

#define SHAPO_SLOTS     5      /* slot 0 = the screen, 1..4 = wraps */
#define SHAPO_ARENA     4096   /* > Graphics2D::arenaBytes(2048) */

struct cz_shapo {
    Graphics2D g;
    uint8_t arena[SHAPO_ARENA];
    void *pixels;              /* wrapped buffer, NULL = not in use */
    int w, h;                  /* target dimensions in pixels */
    bool screen;               /* mark dirty for cz_gfx_present() */
};

static cz_shapo s_slots[SHAPO_SLOTS];
static bool s_ready;

static const GFXfont *const s_fonts[] = {
    &ShapoSansMono_s08c07,    /* CZ_SHAPO_FONT_SMALL */
    &ShapoSansP_s12c09a01w02, /* CZ_SHAPO_FONT_UI    */
    &ShapoSansP_s21c16a01w03, /* CZ_SHAPO_FONT_LARGE */
};
#define SHAPO_NFONTS ((int)(sizeof(s_fonts) / sizeof(s_fonts[0])))

/* RGB565 -> ARGB8888 (5/6-bit channels expanded to 8 with bit replication). */
static inline Color shapo_color(cz_color_t c)
{
    int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return makeColor((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2));
}

static int clamp_i(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static bool shapo_init_slot(cz_shapo *s)
{
    /* Bare-metal .bss is zero-filled without C++ global ctors: construct
     * Graphics2D in place so strokeStyle.width (1.0f) and defaults are valid. */
    new (&s->g) Graphics2D();
    if (s->g.init(s->arena, sizeof(s->arena)))
        return true;
    return s->g.init(s->arena, Graphics2D::arenaBytes(1024));
}

/* Mark the (already target-clipped) bounding box dirty on the screen. */
static void mark_dirty(const cz_shapo *s, int x, int y, int w, int h)
{
    if (!s->screen || !s->pixels)
        return;
    cz_gfx_t *gf = cz_gfx();
    cz_rect_t r = cz_rect_xywh(x, y, w, h);
    cz_rect_t tb = cz_rect_xywh(0, 0, gf->width, gf->height);
    cz_rect_t clipped;
    if (cz_rect_intersect(&clipped, &r, &tb))
        cz_gfx_invalidate(&clipped);
}

/* Re-apply the UI clip ∩ limit before a screen draw, so a draw cycle that
 * starts after the UI changed its limit still respects it. */
static void screen_sync(cz_shapo *s)
{
    if (!s->screen)
        return;
    cz_rect_t clip, limit, out;
    cz_gfx_get_clip(&clip);
    cz_gfx_get_limit(&limit);
    if (cz_rect_intersect(&out, &clip, &limit))
        s->g.setClipRect(out.x0, out.y0, out.x1 - out.x0, out.y1 - out.y0);
    else
        s->g.setClipRect(0, 0, 0, 0);
}

/* The API is declared in <cz/shapo.h>; these definitions keep C linkage so
 * plain C apps can call them. */
extern "C" {

cz_shapo_t *cz_shapo_screen(void)
{
    cz_gfx_t *gf = cz_gfx();
    if (!s_ready) {
        for (int i = 0; i < SHAPO_SLOTS; i++)
            if (!shapo_init_slot(&s_slots[i]))
                return nullptr;
        s_ready = true;
    }
    if (!gf || !gf->fb)
        return nullptr;
    cz_shapo *s = &s_slots[0];
    s->pixels = gf->fb;
    s->w = gf->width;
    s->h = gf->height;
    s->screen = true;
    s->g.setTarget(makeSurface(PixelFormat::RGB565, gf->width, gf->height, gf->fb));
    cz_rect_t clip, limit, out;
    cz_gfx_get_clip(&clip);
    cz_gfx_get_limit(&limit);
    if (cz_rect_intersect(&out, &clip, &limit))
        s->g.setClipRect(out.x0, out.y0, out.x1 - out.x0, out.y1 - out.y0);
    else
        s->g.setClipRect(0, 0, 0, 0);
    return s;
}

cz_shapo_t *cz_shapo_wrap(void *pixels, int w, int h)
{
    if (!pixels || w <= 0 || h <= 0 || w > SHAPOGFX_COORD_MAX || h > SHAPOGFX_COORD_MAX)
        return nullptr;
    if (!s_ready && !cz_shapo_screen())
        return nullptr;
    for (int i = 1; i < SHAPO_SLOTS; i++) {
        cz_shapo *s = &s_slots[i];
        if (s->pixels == pixels)
            return s;
    }
    for (int i = 1; i < SHAPO_SLOTS; i++) {
        cz_shapo *s = &s_slots[i];
        if (!s->pixels) {
            s->pixels = pixels;
            s->w = w;
            s->h = h;
            s->screen = false;
            s->g.setTarget(makeSurface(PixelFormat::RGB565, w, h, pixels));
            return s;
        }
    }
    return nullptr;  /* all four wrap slots busy */
}

void cz_shapo_unwrap(cz_shapo_t *s)
{
    if (s && !s->screen) s->pixels = nullptr;
}

bool cz_shapo_raster(cz_shapo_t *s, const cz_rect_t *area, cz_shapo_paint_t paint, void *user)
{
    if (!s || !s->pixels || !paint) return false;
    screen_sync(s);
    const Surface &target = s->g.target();
    const Rect cb = s->g.clipRect();
    const cz_rect_t bounds = cz_rect_xywh(0, 0, target.width, target.height);
    const cz_rect_t clip = cz_rect_xywh(cb.x, cb.y, cb.width, cb.height);
    cz_rect_t valid, region;
    if (!cz_rect_intersect(&valid, &clip, &bounds) ||
        !cz_rect_intersect(&region, &valid, area ? area : &bounds)) return false;
    const cz_shapo_surface_t view = {static_cast<u16 *>(target.pixels),
                                    (int)(target.stride / sizeof(u16)), region};
    paint(&view, user);
    mark_dirty(s, region.x0, region.y0, region.x1-region.x0, region.y1-region.y0);
    return true;
}

bool cz_shapo_set_antialias(cz_shapo_t *s, bool on)
{
    const bool previous = s->g.antialias();
    s->g.setAntialias(on);
    return previous;
}

void cz_shapo_clear(cz_shapo_t *s, cz_color_t c)
{
    screen_sync(s);
    Rect b = s->g.bounds();
    s->g.setOpacity(255);
    s->g.clear(shapo_color(c));
    mark_dirty(s, b.x, b.y, b.width, b.height);
}

void cz_shapo_fill_rect(cz_shapo_t *s, int x, int y, int w, int h,
                        cz_color_t c, int alpha)
{
    screen_sync(s);
    s->g.setBlend(BlendMode::ALPHA, clamp_i(alpha, 0, 255));
    s->g.fillRect(x, y, w, h, shapo_color(c));
    s->g.setOpacity(255);
    mark_dirty(s, x, y, w, h);
}

void cz_shapo_fill_round_rect(cz_shapo_t *s, int x, int y, int w, int h,
                              int radius, cz_color_t c, int alpha)
{
    screen_sync(s);
    s->g.setBlend(BlendMode::ALPHA, clamp_i(alpha, 0, 255));
    s->g.fillRoundRect(x, y, w, h, radius, shapo_color(c));
    s->g.setOpacity(255);
    mark_dirty(s, x, y, w, h + 1);  /* AA edge margin */
}

void cz_shapo_draw_round_rect(cz_shapo_t *s, int x, int y, int w, int h,
                               int radius, cz_color_t c)
{
    screen_sync(s);
    s->g.setOpacity(255);
    s->g.drawRoundRect(x, y, w, h, radius, shapo_color(c));
    mark_dirty(s, x, y, w + 1, h + 1);
}

void cz_shapo_fill_circle(cz_shapo_t *s, int cx, int cy, int r,
                          cz_color_t c, int alpha)
{
    screen_sync(s);
    s->g.setBlend(BlendMode::ALPHA, clamp_i(alpha, 0, 255));
    s->g.fillCircle(cx, cy, r, shapo_color(c));
    s->g.setOpacity(255);
    mark_dirty(s, cx - r, cy - r, 2 * r + 1, 2 * r + 1);
}

void cz_shapo_draw_circle(cz_shapo_t *s, int cx, int cy, int r, cz_color_t c)
{
    screen_sync(s);
    s->g.setOpacity(255);
    s->g.drawCircle(cx, cy, r, shapo_color(c));
    mark_dirty(s, cx - r - 1, cy - r - 1, 2 * r + 3, 2 * r + 3);
}

void cz_shapo_ring_sector(cz_shapo_t *s, int cx, int cy, int r, int thickness,
                          float start_rad, float end_rad, cz_color_t c,
                          int alpha)
{
    screen_sync(s);
    s->g.setBlend(BlendMode::ALPHA, clamp_i(alpha, 0, 255));
    s->g.fillCircleRingSector(cx, cy, r, thickness, start_rad, end_rad,
                              shapo_color(c));
    s->g.setOpacity(255);
    mark_dirty(s, cx - r - 1, cy - r - 1, 2 * r + 3, 2 * r + 3);
}

void cz_shapo_quad(cz_shapo_t *s, float x, float y, float cx, float cy,
                   float ex, float ey, float width, cz_color_t color)
{
    if (!s || !s->pixels || width <= 0) return;
    screen_sync(s);
    uint8_t ops[2];
    float coords[6];
    vg::PathBuilder path(ops, 2, coords, 6);
    path.moveTo(x, y).quadTo(cx, cy, ex, ey);
    auto &g = s->g;
    const auto brush = g.strokeBrush();
    const auto style = g.strokeStyle();
    g.setStrokeColor(shapo_color(color));
    g.setStrokeStyle(vg::strokeStyle(width, vg::LineCap::ROUND, vg::LineJoin::ROUND));
    g.strokePath(path.path());
    g.setStrokeStyle(style);
    g.setStrokeBrush(brush);
    const Rect clip = g.clipRect();
    mark_dirty(s, clip.x, clip.y, clip.width, clip.height);
}

void cz_shapo_line(cz_shapo_t *s, int x0, int y0, int x1, int y1, cz_color_t c)
{
    screen_sync(s);
    s->g.setOpacity(255);
    s->g.drawLine(x0, y0, x1, y1, shapo_color(c));
    int bx = x0 < x1 ? x0 : x1, by = y0 < y1 ? y0 : y1;
    mark_dirty(s, bx, by, (x0 > x1 ? x0 - x1 : x1 - x0) + 1,
               (y0 > y1 ? y0 - y1 : y1 - y0) + 1);
}

void cz_shapo_line_f(cz_shapo_t *s, float x0, float y0, float x1, float y1,
                     cz_color_t c, int alpha)
{
    screen_sync(s);
    s->g.setBlend(BlendMode::ALPHA, clamp_i(alpha, 0, 255));
    s->g.drawLine(vec2f{x0, y0}, vec2f{x1, y1}, shapo_color(c));
    s->g.setOpacity(255);
    int minx = (int)(x0 < x1 ? x0 : x1) - 1;
    int miny = (int)(y0 < y1 ? y0 : y1) - 1;
    int maxx = (int)(x0 > x1 ? x0 : x1) + 2;
    int maxy = (int)(y0 > y1 ? y0 : y1) + 2;
    mark_dirty(s, minx, miny, maxx - minx, maxy - miny);
}

void cz_shapo_fill_triangle_f(cz_shapo_t *s, float x0, float y0, float x1, float y1,
                              float x2, float y2, cz_color_t c, int alpha)
{
    screen_sync(s);
    s->g.setBlend(BlendMode::ALPHA, clamp_i(alpha, 0, 255));
    s->g.fillTriangle(vec2f{x0, y0}, vec2f{x1, y1}, vec2f{x2, y2}, shapo_color(c));
    s->g.setOpacity(255);
    float fx0 = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    float fy0 = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    float fx1 = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    float fy1 = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    mark_dirty(s, (int)fx0 - 1, (int)fy0 - 1, (int)(fx1 - fx0) + 3, (int)(fy1 - fy0) + 3);
}

void cz_shapo_blit(cz_shapo_t *s, int dx, int dy, const void *src_pixels,
                   int sw, int sh, const cz_rect_t *src)
{
    if (!s || !s->pixels || !src_pixels || sw <= 0 || sh <= 0)
        return;
    screen_sync(s);
    cz_rect_t full = cz_rect_xywh(0, 0, sw, sh), in;
    if (!cz_rect_intersect(&in, src ? src : &full, &full) || cz_rect_empty(&in))
        return;
    /* Clip destination rect against target bounds (and UI clip ∩ limit for screen). */
    Rect cb = s->g.clipRect();
    int cx0 = cb.x < 0 ? 0 : cb.x;
    int cy0 = cb.y < 0 ? 0 : cb.y;
    int cx1 = cb.x + cb.width > s->w ? s->w : cb.x + cb.width;
    int cy1 = cb.y + cb.height > s->h ? s->h : cb.y + cb.height;
    int rw = in.x1 - in.x0, rh = in.y1 - in.y0;
    int sx = in.x0, sy = in.y0;
    if (dx < cx0) { int d = cx0 - dx; dx += d; sx += d; rw -= d; }
    if (dy < cy0) { int d = cy0 - dy; dy += d; sy += d; rh -= d; }
    if (dx + rw > cx1) rw = cx1 - dx;
    if (dy + rh > cy1) rh = cy1 - dy;
    if (rw <= 0 || rh <= 0)
        return;
    /* Fast 1:1 opaque RGB565 row copy (bypasses generic texture sampler). */
    u16 *dst = static_cast<u16 *>(s->pixels);
    const u16 *sp = static_cast<const u16 *>(src_pixels);
    if (rw == s->w && rw == sw && dx == 0 && sx == 0) {
        memcpy(dst + (size_t)dy * (size_t)s->w,
               sp + (size_t)sy * (size_t)sw,
               (size_t)rh * (size_t)rw * sizeof(u16));
    } else {
        size_t row_bytes = (size_t)rw * sizeof(u16);
        for (int row = 0; row < rh; row++) {
            memcpy(dst + (size_t)(dy + row) * (size_t)s->w + dx,
                   sp + (size_t)(sy + row) * (size_t)sw + sx,
                   row_bytes);
        }
    }
    mark_dirty(s, dx, dy, rw, rh);
}

static int font_id(int id) { return clamp_i(id, 0, SHAPO_NFONTS - 1); }

int cz_shapo_text(cz_shapo_t *s, int x, int y, const char *utf8, int font,
                  cz_color_t fg, const cz_color_t *bg)
{
    screen_sync(s);
    const GFXfont *f = s_fonts[font_id(font)];
    s->g.setFont(f);
    s->g.setOpacity(255);
    s->g.setTextColor(shapo_color(fg), bg ? shapo_color(*bg) : Colors::TRANSPARENT);
    s->g.drawString(x, y, utf8);
    int end_x = s->g.cursor().x;
    if (s->screen) {
        int tw = end_x > x ? end_x - x + 1 : 0;
        mark_dirty(s, x, y, tw, (int)f->yAdvance + 1);
    }
    return end_x;
}

static Graphics2D s_metrics_g;

int cz_shapo_text_width(const char *utf8, int font)
{
    s_metrics_g.setFont(s_fonts[font_id(font)]);
    return s_metrics_g.textMetrics(utf8).width;
}

int cz_shapo_font_height(int font)
{
    return (int)s_fonts[font_id(font)]->yAdvance;
}

int cz_shapo_font_ascent(int font)
{
    s_metrics_g.setFont(s_fonts[font_id(font)]);
    return s_metrics_g.textMetrics("Hg").ascent;
}

}  /* extern "C" */
