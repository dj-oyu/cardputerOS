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

/* One surface to paint: pixels, stride (in pixels), physical pixels per
 * logical pixel and the logical clip. */
struct View {
    u16 *pixels;
    int stride, scale;
    cz_rect_t clip;
};

/* Point the context at a screen surface.  Drawing calls keep their logical
 * coordinates; the transform takes them to the surface's physical pixels, so
 * shapes on a HiDPI window are drawn at its full resolution.  The clip is the
 * UI clip ∩ limit of this moment. */
static View aim(cz_shapo *s, const cz_gfx_t *gf)
{
    const int k = cz_gfx_scale_of(gf), stride = cz_gfx_stride_of(gf);
    cz_rect_t clip, limit;
    const cz_rect_t bounds = cz_rect_xywh(0, 0, gf->width, gf->height);
    cz_gfx_get_clip(&clip);
    cz_gfx_get_limit(&limit);
    cz_rect_intersect(&clip, &clip, &limit);
    cz_rect_intersect(&clip, &clip, &bounds);
    s->pixels = gf->fb;
    s->w = gf->width;
    s->h = gf->height;
    s->g.setTarget(makeSurface(PixelFormat::RGB565, gf->width * k, gf->height * k, gf->fb,
                               (uint32_t)stride * sizeof(u16)));
    s->g.setTransform(affine2f{(float)k, 0, 0, (float)k, 0, 0});
    s->g.setClipRect(clip.x0 * k, clip.y0 * k, (clip.x1 - clip.x0) * k, (clip.y1 - clip.y0) * k);
    return {gf->fb, stride, k, clip};
}

/* Run paint(view) on the surface.  The screen is aimed anew each time: the
 * slot is shared by all apps, and the caller's window, its scale and its limit
 * may have changed since.  A context with a shadow (the LCD's copy of a
 * desktop window) is painted twice, like every cz_gfx call. */
template <class Paint>
static void each_view(cz_shapo *s, Paint paint)
{
    if (!s || !s->pixels)
        return;
    if (!s->screen) {
        paint(View{static_cast<u16 *>(s->pixels), s->w, 1, cz_rect_xywh(0, 0, s->w, s->h)});
        return;
    }
    const cz_gfx_ctx_t *cx = cz_gfx_ctx_current();
    const cz_gfx_t *screen = cz_gfx();
    if (cx && cx->shadow && !cx->in_shadow && cx->shadow->screen.fb)
        paint(aim(s, &cx->shadow->screen));
    paint(aim(s, screen));               /* last: the slot stays on the screen */
}

/* ShapoGFX outlines are one physical pixel wide at any scale.  On a scaled
 * surface these draw them one logical pixel wide. */
static void wide_line(Graphics2D &g, vec2f a, vec2f b, Color c)
{
    float dx = b.x - a.x, dy = b.y - a.y;
    const float len = __builtin_sqrtf(dx * dx + dy * dy);
    dx = len > 0 ? dx * .5f / len : .5f;
    dy = len > 0 ? dy * .5f / len : 0;
    const vec2f v[4] = {{a.x - dx + dy, a.y - dy - dx}, {b.x + dx + dy, b.y + dy - dx},
                        {b.x + dx - dy, b.y + dy + dx}, {a.x - dx - dy, a.y - dy + dx}};
    g.fillPolygon(v, 4, c);
}

static void stroke(Graphics2D &g, const vg::Path &path, float width, Color c)
{
    const auto brush = g.strokeBrush();
    const auto style = g.strokeStyle();
    g.setStrokeColor(c);
    g.setStrokeStyle(vg::strokeStyle(width, vg::LineCap::ROUND, vg::LineJoin::ROUND));
    g.strokePath(path);
    g.setStrokeStyle(style);
    g.setStrokeBrush(brush);
}

/* One shape in colour c, blended with alpha. */
template <class Paint>
static void blended(cz_shapo *s, int alpha, Paint paint)
{
    each_view(s, [&](const View &v) {
        s->g.setBlend(BlendMode::ALPHA, clamp_i(alpha, 0, 255));
        paint(s->g, v.scale);
        s->g.setOpacity(255);
    });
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
    s->screen = true;
    aim(s, gf);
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
    cz_rect_t done = {0, 0, 0, 0};
    each_view(s, [&](const View &v) {
        cz_rect_t r;
        if (!cz_rect_intersect(&r, &v.clip, area ? area : &v.clip)) return;
        const int k = v.scale;
        const cz_shapo_surface_t view = {v.pixels, v.stride, {r.x0 * k, r.y0 * k, r.x1 * k, r.y1 * k}, k};
        paint(&view, user);
        cz_rect_union(&done, &r);
    });
    if (cz_rect_empty(&done)) return false;
    mark_dirty(s, done.x0, done.y0, done.x1 - done.x0, done.y1 - done.y0);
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
    each_view(s, [&](const View &) {
        s->g.setOpacity(255);
        s->g.clear(shapo_color(c));
    });
    mark_dirty(s, 0, 0, s->w, s->h);
}

void cz_shapo_fill_rect(cz_shapo_t *s, int x, int y, int w, int h,
                        cz_color_t c, int alpha)
{
    blended(s, alpha, [&](Graphics2D &g, int) { g.fillRect(x, y, w, h, shapo_color(c)); });
    mark_dirty(s, x, y, w, h);
}

void cz_shapo_fill_round_rect(cz_shapo_t *s, int x, int y, int w, int h,
                              int radius, cz_color_t c, int alpha)
{
    blended(s, alpha, [&](Graphics2D &g, int) { g.fillRoundRect(x, y, w, h, radius, shapo_color(c)); });
    mark_dirty(s, x, y, w, h + 1);  /* AA edge margin */
}

void cz_shapo_draw_round_rect(cz_shapo_t *s, int x, int y, int w, int h,
                               int radius, cz_color_t c)
{
    blended(s, 255, [&](Graphics2D &g, int k) {
        if (k == 1) {
            g.drawRoundRect(x, y, w, h, radius, shapo_color(c));
            return;
        }
        uint8_t ops[16];
        float coords[64];
        vg::PathBuilder path(ops, 16, coords, 64);
        const float r = radius > 0 ? radius - .5f : 0;
        path.roundRect(x + .5f, y + .5f, w - 1, h - 1, r, r);
        stroke(g, path.path(), 1, shapo_color(c));
    });
    mark_dirty(s, x, y, w + 1, h + 1);
}

void cz_shapo_fill_circle(cz_shapo_t *s, int cx, int cy, int r,
                          cz_color_t c, int alpha)
{
    blended(s, alpha, [&](Graphics2D &g, int) { g.fillCircle(cx, cy, r, shapo_color(c)); });
    mark_dirty(s, cx - r, cy - r, 2 * r + 1, 2 * r + 1);
}

void cz_shapo_draw_circle(cz_shapo_t *s, int cx, int cy, int r, cz_color_t c)
{
    blended(s, 255, [&](Graphics2D &g, int k) {
        if (k == 1)
            g.drawCircle(cx, cy, r, shapo_color(c));
        else
            g.fillCircleRing(cx, cy, r, 1, shapo_color(c));
    });
    mark_dirty(s, cx - r - 1, cy - r - 1, 2 * r + 3, 2 * r + 3);
}

void cz_shapo_ring_sector(cz_shapo_t *s, int cx, int cy, int r, int thickness,
                          float start_rad, float end_rad, cz_color_t c,
                          int alpha)
{
    blended(s, alpha, [&](Graphics2D &g, int) {
        g.fillCircleRingSector(cx, cy, r, thickness, start_rad, end_rad, shapo_color(c));
    });
    mark_dirty(s, cx - r - 1, cy - r - 1, 2 * r + 3, 2 * r + 3);
}

void cz_shapo_quad(cz_shapo_t *s, float x, float y, float cx, float cy,
                   float ex, float ey, float width, cz_color_t color)
{
    if (!s || !s->pixels || width <= 0) return;
    uint8_t ops[2];
    float coords[6];
    vg::PathBuilder path(ops, 2, coords, 6);
    path.moveTo(x, y).quadTo(cx, cy, ex, ey);
    cz_rect_t clip = {0, 0, 0, 0};
    each_view(s, [&](const View &v) {
        stroke(s->g, path.path(), width, shapo_color(color));
        clip = v.clip;
    });
    mark_dirty(s, clip.x0, clip.y0, clip.x1 - clip.x0, clip.y1 - clip.y0);
}

void cz_shapo_line(cz_shapo_t *s, int x0, int y0, int x1, int y1, cz_color_t c)
{
    blended(s, 255, [&](Graphics2D &g, int k) {
        if (k == 1)
            g.drawLine(x0, y0, x1, y1, shapo_color(c));
        else
            wide_line(g, vec2f{x0 + .5f, y0 + .5f}, vec2f{x1 + .5f, y1 + .5f}, shapo_color(c));
    });
    int bx = x0 < x1 ? x0 : x1, by = y0 < y1 ? y0 : y1;
    mark_dirty(s, bx, by, (x0 > x1 ? x0 - x1 : x1 - x0) + 1,
               (y0 > y1 ? y0 - y1 : y1 - y0) + 1);
}

void cz_shapo_line_f(cz_shapo_t *s, float x0, float y0, float x1, float y1,
                     cz_color_t c, int alpha)
{
    blended(s, alpha, [&](Graphics2D &g, int k) {
        if (k == 1)
            g.drawLine(vec2f{x0, y0}, vec2f{x1, y1}, shapo_color(c));
        else
            wide_line(g, vec2f{x0, y0}, vec2f{x1, y1}, shapo_color(c));
    });
    int minx = (int)(x0 < x1 ? x0 : x1) - 1;
    int miny = (int)(y0 < y1 ? y0 : y1) - 1;
    int maxx = (int)(x0 > x1 ? x0 : x1) + 2;
    int maxy = (int)(y0 > y1 ? y0 : y1) + 2;
    mark_dirty(s, minx, miny, maxx - minx, maxy - miny);
}

void cz_shapo_fill_triangle_f(cz_shapo_t *s, float x0, float y0, float x1, float y1,
                              float x2, float y2, cz_color_t c, int alpha)
{
    blended(s, alpha, [&](Graphics2D &g, int) {
        g.fillTriangle(vec2f{x0, y0}, vec2f{x1, y1}, vec2f{x2, y2}, shapo_color(c));
    });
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
    cz_rect_t full = cz_rect_xywh(0, 0, sw, sh), in;
    if (!cz_rect_intersect(&in, src ? src : &full, &full))
        return;
    const u16 *sp = static_cast<const u16 *>(src_pixels);
    const cz_rect_t to = cz_rect_xywh(dx, dy, in.x1 - in.x0, in.y1 - in.y0);
    each_view(s, [&](const View &v) {
        cz_rect_t r;
        if (!cz_rect_intersect(&r, &to, &v.clip))
            return;
        const int k = v.scale, n = r.x1 - r.x0;
        for (int y = r.y0; y < r.y1; y++) {
            const u16 *from = sp + (size_t)(in.y0 + y - dy) * (size_t)sw + in.x0 + r.x0 - dx;
            u16 *row = v.pixels + (size_t)y * k * v.stride + r.x0 * k;
            if (k == 1) {
                memcpy(row, from, (size_t)n * sizeof(u16));
                continue;
            }
            u16 *out = row;              /* nearest, like cz_gfx_blit() */
            for (int x = 0; x < n; x++)
                for (int i = 0; i < k; i++)
                    *out++ = from[x];
            for (int i = 1; i < k; i++)
                memcpy(row + (size_t)i * v.stride, row, (size_t)n * k * sizeof(u16));
        }
    });
    mark_dirty(s, to.x0, to.y0, to.x1 - to.x0, to.y1 - to.y0);
}

static int font_id(int id) { return clamp_i(id, 0, SHAPO_NFONTS - 1); }

int cz_shapo_text(cz_shapo_t *s, int x, int y, const char *utf8, int font,
                  cz_color_t fg, const cz_color_t *bg)
{
    const GFXfont *f = s_fonts[font_id(font)];
    int end_x = x;
    each_view(s, [&](const View &) {
        s->g.setFont(f);
        s->g.setOpacity(255);
        s->g.setTextColor(shapo_color(fg), bg ? shapo_color(*bg) : Colors::TRANSPARENT);
        s->g.drawString(x, y, utf8);
        end_x = s->g.cursor().x;
    });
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
