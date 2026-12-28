/* Frame buffer graphics: contexts, targets, clipping, dirty tracking,
 * primitives and presentation (owner: gui/gfx).
 *
 * Every thread draws into a context (cz_gfx_ctx_t): a screen surface plus
 * the current target and the outer clip limit.  The default context is the
 * built-in LCD: a static 320x170 RGB565 buffer flushed through the display
 * HAL.  The window manager gives each app window its own context.
 *
 * Coordinates are logical.  A surface with scale s holds (w*s) x (h*s)
 * physical pixels; fills, lines and anti-aliased shapes are drawn at the
 * physical resolution, images and 1-bpp bitmaps are scaled up (nearest).
 * Every primitive clips to the target's clip rectangle and adds its clipped
 * logical bounding box to the target's dirty rectangle; cz_gfx_present()
 * hands the bounding box of everything drawn since the last present to the
 * context's presenter (the LCD: one cz_display_flush()).  Overlays (toasts,
 * OSD) are composited into a second buffer at present time so the app frame
 * buffer is never damaged by them (LCD context only).
 *
 * A context may have a shadow context (cz_gfx_ctx_set_shadow): every public
 * drawing call aimed at the screen runs again on the shadow's screen at the
 * shadow's own scale.  The window manager keeps a 1x shadow of each HiDPI
 * window, so the LCD mirror shows the app as drawn for the LCD (bitmap
 * fonts, no averaging).  CZ__SHADOWED_* in gfx_priv.h wraps the calls.
 */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <string.h>
#include "gfx_priv.h"

#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT

#ifdef CZ_USER_LIB
/* In an ELF app (lib/libcz) the default context is the app's window: libcz
 * gives it its pixels, and presenting it is a system call. */
#include "ucz.h"
static cz_gfx_ctx_t lcd_ctx;
static u32 n_flush;
static u64 n_pixels;
#else
static u16 fb_main[W * H] CZ_ALIGNED(64);
static u16 fb_comp[W * H] CZ_ALIGNED(64);   /* composite (app + overlays) */

static cz_gfx_ctx_t lcd_ctx = {
    .screen = { fb_main, W, H, { 0, 0, W, H }, { 0, 0, 0, 0 }, 1, W },
    .tgt = &lcd_ctx.screen,
    .limit = { 0, 0, W, H },
};
static cz_gfx_t comp = { fb_comp, W, H, { 0, 0, W, H }, { 0, 0, 0, 0 }, 1, W };

static cz_mutex_t present_mx = CZ_MUTEX_INIT(present_mx);
static cz_gfx_overlay_fn ov_fn;
static cz_rect_t ov_bounds;
static const u16 *direct_px;        /* cz_gfx_direct(): on the panel, not in fb_main */
static u32 n_flush;
static u64 n_pixels;
#endif

/* ======================================================================
 * contexts
 * ====================================================================== */
cz_gfx_ctx_t *cz__gfx_ctx(void)
{
    cz_gfx_ctx_t *c = cz_thread_local(CZ_TLS_GFX);
    return c ? c : &lcd_ctx;
}
#define CUR    (cz__gfx_ctx())

cz_gfx_t *cz__gfx_target(void) { return cz__gfx_ctx()->tgt; }

cz_gfx_ctx_t *cz_gfx_ctx_default(void) { return &lcd_ctx; }
cz_gfx_ctx_t *cz_gfx_ctx_current(void) { return CUR; }

void cz_gfx_ctx_init(cz_gfx_ctx_t *c, u16 *pixels, int w, int h, int scale, cz_gfx_present_fn present,
                     void *user)
{
    memset(c, 0, sizeof(*c));
    cz_gfx_surface_init_scaled(&c->screen, pixels, w, h, scale);
    c->tgt = &c->screen;
    c->limit = cz_rect_xywh(0, 0, w, h);
    c->present = present;
    c->user = user;
}

int cz_gfx_ctx_rebind_all(cz_gfx_ctx_t *from, cz_gfx_ctx_t *to)
{
    if (!from || from == &lcd_ctx)
        return 0;
    return cz_thread_local_replace(CZ_TLS_GFX, from, to == &lcd_ctx ? NULL : to);
}

void cz_gfx_ctx_set_shadow(cz_gfx_ctx_t *ctx, cz_gfx_ctx_t *shadow)
{
    if (ctx && ctx != shadow)
        ctx->shadow = shadow;
}

/* shadow drawing: see gfx_priv.h */
bool cz__gfx_shadow_enter(cz__shadow_t *t)
{
    cz_gfx_ctx_t *cx = cz__gfx_ctx();
    if (!cx->shadow || cx->in_shadow || cx->tgt != &cx->screen)
        return false;
    t->cx = cx;
    cx->in_shadow = true;
    return true;
}

void cz__gfx_shadow_swap(cz__shadow_t *t)
{
    cz_gfx_ctx_t *cx = t->cx;
    cz_gfx_t *sh = &cx->shadow->screen;
    cz_rect_t b = { 0, 0, sh->width, sh->height };
    t->clip = sh->clip;
    cz_rect_intersect(&sh->clip, &cx->screen.clip, &b);
    cx->tgt = sh;
}

void cz__gfx_shadow_leave(cz__shadow_t *t)
{
    cz_gfx_ctx_t *cx = t->cx;
    cx->shadow->screen.clip = t->clip;
    cx->tgt = &cx->screen;
    cx->in_shadow = false;
}

cz_gfx_ctx_t *cz_gfx_ctx_bind(cz_thread_t *t, cz_gfx_ctx_t *ctx)
{
    cz_gfx_ctx_t *prev;
    if (!t || t == cz_thread_self()) {
        prev = CUR;
        cz_thread_set_local(NULL, CZ_TLS_GFX, ctx == &lcd_ctx ? NULL : ctx);
    } else {
        prev = NULL;
        cz_thread_set_local(t, CZ_TLS_GFX, ctx == &lcd_ctx ? NULL : ctx);
    }
    return prev;
}

/* ======================================================================
 * targets & clipping
 * ====================================================================== */
cz_gfx_t *cz_gfx(void) { return &CUR->screen; }

static cz_rect_t bounds_of(const cz_gfx_t *g)
{
    cz_rect_t b = { 0, 0, g->width, g->height };
    return b;
}

cz_gfx_t *cz_gfx_set_target(cz_gfx_t *t)
{
    cz_gfx_ctx_t *c = CUR;
    cz_gfx_t *prev = c->tgt;
    c->tgt = t ? t : &c->screen;
    return prev;
}

void cz_gfx_surface_init_scaled(cz_gfx_t *s, u16 *pixels, int w, int h, int scale)
{
    s->fb = pixels;
    s->width = w;
    s->height = h;
    s->clip = cz_rect_xywh(0, 0, w, h);
    s->dirty = cz_rect_xywh(0, 0, 0, 0);
    s->scale = scale > 1 ? scale : 1;
    s->stride = w * s->scale;
}

void cz_gfx_surface_init(cz_gfx_t *s, u16 *pixels, int w, int h) { cz_gfx_surface_init_scaled(s, pixels, w, h, 1); }

void cz_gfx_set_clip(const cz_rect_t *r)
{
    cz_gfx_ctx_t *cx = CUR;
    cz_gfx_t *t = cx->tgt;
    cz_rect_t b = bounds_of(t);
    cz_rect_t c;
    cz_rect_intersect(&c, r ? r : &b, &b);
    if (t == &cx->screen)
        cz_rect_intersect(&c, &c, &cx->limit);
    t->clip = c;
}

void cz_gfx_get_clip(cz_rect_t *out) { *out = CUR->tgt->clip; }

void cz_gfx_set_limit(const cz_rect_t *r)
{
    cz_gfx_ctx_t *cx = CUR;
    cz_rect_t b = bounds_of(&cx->screen);
    if (r)
        cz_rect_intersect(&cx->limit, r, &b);
    else
        cx->limit = b;
    cx->screen.clip = cx->limit;
}

void cz_gfx_get_limit(cz_rect_t *out) { *out = CUR->limit; }

/* The context's own screen is saved as NULL: a thread that is moved to
 * another context (its app window appeared on HDMI) while a dialog holds a
 * saved state restores the screen of its new context, not the old one. */
void cz_gfx_save(cz_gfx_state_t *s)
{
    cz_gfx_ctx_t *cx = CUR;
    s->target = cx->tgt == &cx->screen ? NULL : cx->tgt;
    s->clip = cx->screen.clip;
    s->limit = cx->limit;
    s->target_clip = cx->tgt->clip;
    s->w = cx->screen.width;
    s->h = cx->screen.height;
}

/* a saved screen rectangle on a screen that has another size now */
static cz_rect_t resized(cz_rect_t r, const cz_gfx_state_t *s, const cz_rect_t *b)
{
    if (r.x1 == s->w)
        r.x1 = b->x1;
    if (r.y1 == s->h)
        r.y1 = b->y1;
    return r;
}

void cz_gfx_restore(const cz_gfx_state_t *s)
{
    cz_gfx_ctx_t *cx = CUR;
    cz_rect_t b = bounds_of(&cx->screen);
    cz_rect_t lim = resized(s->limit, s, &b), clip = resized(s->clip, s, &b);
    cz_rect_intersect(&cx->limit, &lim, &b);
    cz_rect_intersect(&cx->screen.clip, &clip, &cx->limit);
    cx->tgt = s->target ? s->target : &cx->screen;
    if (s->target)
        cx->tgt->clip = s->target_clip;
    else {
        clip = resized(s->target_clip, s, &b);
        cz_rect_intersect(&cx->tgt->clip, &clip, &cx->limit);
    }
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
    cz_gfx_ctx_t *cx = CUR;
    cz_gfx_t *s = &cx->screen;
    cz_rect_t b = bounds_of(s), c;
    if (cz_rect_intersect(&c, r ? r : &b, &b)) {
        cz_rect_union(&s->dirty, &c);
        if (cx->shadow && cz_rect_intersect(&c, &c, &(cz_rect_t){ 0, 0, cx->shadow->screen.width,
                                                                  cx->shadow->screen.height }))
            cz_rect_union(&cx->shadow->screen.dirty, &c);
    }
}

bool cz_gfx_pending(void)
{
    cz_gfx_ctx_t *cx = CUR;
    return !cz_rect_empty(&cx->screen.dirty) || (cx->shadow && !cz_rect_empty(&cx->shadow->screen.dirty));
}

/* ======================================================================
 * physical helpers
 * ====================================================================== */
#define SC(g)  cz_gfx_scale_of(g)
#define ST(g)  cz_gfx_stride_of(g)

static inline cz_rect_t pclip(const cz_gfx_t *g)
{
    int s = SC(g);
    cz_rect_t r = { g->clip.x0 * s, g->clip.y0 * s, g->clip.x1 * s, g->clip.y1 * s };
    return r;
}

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

/* fill the physical rectangle, clipped to the physical clip */
static void pfill(cz_gfx_t *g, int x0, int y0, int x1, int y1, cz_color_t c)
{
    cz_rect_t r = { x0, y0, x1, y1 }, pc = pclip(g);
    if (!cz_rect_intersect(&r, &r, &pc))
        return;
    int n = r.x1 - r.x0, st = ST(g);
    u16 *row = g->fb + r.y0 * st + r.x0;
    for (int yy = r.y0; yy < r.y1; yy++, row += st)
        fill16(row, c, n);
}

/* clipped fill without dirty marking (logical) */
void cz__gfx_fill(cz_gfx_t *g, int x, int y, int w, int h, cz_color_t c)
{
    if (w <= 0 || h <= 0)
        return;
    int s = SC(g);
    pfill(g, x * s, y * s, (x + w) * s, (y + h) * s, c);
}

/* one logical pixel */
static inline void put(cz_gfx_t *g, int x, int y, cz_color_t c)
{
    if (x < g->clip.x0 || x >= g->clip.x1 || y < g->clip.y0 || y >= g->clip.y1)
        return;
    int s = SC(g);
    if (s == 1) {
        g->fb[y * ST(g) + x] = c;
        return;
    }
    int st = ST(g);
    u16 *p = g->fb + (y * s) * st + x * s;
    for (int i = 0; i < s; i++, p += st)
        for (int k = 0; k < s; k++)
            p[k] = c;
}

/* ======================================================================
 * primitives
 * ====================================================================== */
#define tgt (CUR->tgt)

CZ__SHADOWED_VOID(cz_gfx_clear, (cz_color_t c), (c))
{
    cz_gfx_t *g = tgt;
    cz_rect_t r = g->clip;
    cz__gfx_fill(g, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, c);
    cz__gfx_mark(g, r.x0, r.y0, r.x1, r.y1);
}

CZ__SHADOWED_VOID(cz_gfx_pixel, (int x, int y, cz_color_t c), (x, y, c))
{
    cz_gfx_t *g = tgt;
    if (x >= g->clip.x0 && x < g->clip.x1 && y >= g->clip.y0 && y < g->clip.y1) {
        put(g, x, y, c);
        cz__gfx_mark(g, x, y, x + 1, y + 1);
    }
}

CZ__SHADOWED_VOID(cz_gfx_fill_rect, (int x, int y, int w, int h, cz_color_t c), (x, y, w, h, c))
{
    if (w <= 0 || h <= 0)
        return;
    cz_gfx_t *g = tgt;
    cz__gfx_fill(g, x, y, w, h, c);
    cz__gfx_mark(g, x, y, x + w, y + h);
}

void cz_gfx_hline(int x, int y, int w, cz_color_t c) { cz_gfx_fill_rect(x, y, w, 1, c); }
void cz_gfx_vline(int x, int y, int h, cz_color_t c) { cz_gfx_fill_rect(x, y, 1, h, c); }

CZ__SHADOWED_VOID(cz_gfx_rect, (int x, int y, int w, int h, cz_color_t c), (x, y, w, h, c))
{
    if (w <= 0 || h <= 0)
        return;
    cz_gfx_t *g = tgt;
    cz__gfx_fill(g, x, y, w, 1, c);
    cz__gfx_fill(g, x, y + h - 1, w, 1, c);
    cz__gfx_fill(g, x, y, 1, h, c);
    cz__gfx_fill(g, x + w - 1, y, 1, h, c);
    cz__gfx_mark(g, x, y, x + w, y + h);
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

CZ__SHADOWED_VOID(cz_gfx_line, (int x0, int y0, int x1, int y1, cz_color_t c), (x0, y0, x1, y1, c))
{
    if (y0 == y1) {
        cz_gfx_hline(CZ_MIN(x0, x1), y0, (x0 > x1 ? x0 - x1 : x1 - x0) + 1, c);
        return;
    }
    if (x0 == x1) {
        cz_gfx_vline(x0, CZ_MIN(y0, y1), (y0 > y1 ? y0 - y1 : y1 - y0) + 1, c);
        return;
    }
    cz_gfx_t *g = tgt;
    line_raw(g, x0, y0, x1, y1, c);
    cz__gfx_mark(g, CZ_MIN(x0, x1), CZ_MIN(y0, y1), CZ_MAX(x0, x1) + 1, CZ_MAX(y0, y1) + 1);
}

CZ__SHADOWED_VOID(cz_gfx_line_w, (int x0, int y0, int x1, int y1, int width, cz_color_t c), (x0, y0, x1, y1, width, c))
{
    if (width <= 1) {
        cz_gfx_line(x0, y0, x1, y1, c);
        return;
    }
    cz_gfx_t *g = tgt;
    int lo = -(width - 1) / 2, hi = width / 2;
    int adx = x1 > x0 ? x1 - x0 : x0 - x1, ady = y1 > y0 ? y1 - y0 : y0 - y1;
    for (int o = lo; o <= hi; o++) {
        if (adx >= ady)
            line_raw(g, x0, y0 + o, x1, y1 + o, c);   /* mostly horizontal: stack vertically */
        else
            line_raw(g, x0 + o, y0, x1 + o, y1, c);
    }
    cz__gfx_mark(g, CZ_MIN(x0, x1) + lo, CZ_MIN(y0, y1) + lo, CZ_MAX(x0, x1) + hi + 1,
                 CZ_MAX(y0, y1) + hi + 1);
}

/* ---- anti-aliased rounded shapes ------------------------------------------
 * A rounded box is the w x h rectangle at x,y (pixel edges) whose corners are
 * quarter circles of radius rad around the corners of the inner rectangle
 * [x + rad, x + w - rad] x [y + rad, y + h - rad].  A pixel's coverage is
 * estimated from the distance d of its centre to that inner rectangle:
 * 0.5 + rad - d, clamped to 0..1 (a one pixel wide ramp centred on the
 * outline).  A ring is the same shape minus the box inset by the line width
 * (same inner rectangle, radius rad - thick): an outline along the inside
 * edge, one logical pixel (= scale physical pixels) wide.
 * Circles are boxes of 2r + 1 pixels with rad = r + 0.5, so both keep the
 * size and centre the old aliased versions had.  Everything is computed in
 * physical pixels, so 2x surfaces get smooth, not blocky, edges.
 * Partially covered pixels are blended over what the target already holds. */
static inline u8 coverage(float rad, float d, float thick)
{
    float a = rad + 0.5f - d;
    a = a <= 0.0f ? 0.0f : a >= 1.0f ? 1.0f : a;
    if (thick > 0.0f) {
        float in = rad - thick + 0.5f - d;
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

/* physical box; thick 0 = filled */
static void aa_box(cz_gfx_t *g, int x, int y, int w, int h, float rad, cz_color_t c, float thick)
{
    cz_rect_t box = { x, y, x + w, y + h }, d, pc = pclip(g);
    if (w <= 0 || h <= 0 || !cz_rect_intersect(&d, &box, &pc))
        return;
    bool ring = thick > 0.0f;
    /* columns that need a per-pixel coverage on each side; the columns
     * between them lie inside the inner rectangle horizontally (dx = 0) */
    int side = (int)rad;
    if ((float)side < rad)
        side++;
    side = CZ_MIN(side, w / 2);
    float ix0 = (float)x + rad, ix1 = (float)(x + w) - rad;
    float iy0 = (float)y + rad, iy1 = (float)(y + h) - rad;
    int m0 = CZ_MAX(x + side, d.x0), m1 = CZ_MIN(x + w - side, d.x1);
    int st = ST(g);
    for (int py = d.y0; py < d.y1; py++) {
        float fy = (float)py + 0.5f;
        float dy = fy < iy0 ? iy0 - fy : fy > iy1 ? fy - iy1 : 0.0f;
        u16 *row = g->fb + py * st;
        if (dy == 0.0f && !ring) {             /* straight part of a filled box */
            fill16(row + d.x0, c, d.x1 - d.x0);
            continue;
        }
        u8 am = coverage(rad, dy, thick);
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
                blend_px(row + px, c, coverage(rad, dist, thick));
            }
        }
    }
}

CZ__SHADOWED_VOID(cz_gfx_round_rect, (int x, int y, int w, int h, int r, cz_color_t c, bool fill), (x, y, w, h, r, c, fill))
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
    cz_gfx_t *g = tgt;
    int s = SC(g);
    aa_box(g, x * s, y * s, w * s, h * s, (float)(r * s), c, fill ? 0.0f : (float)s);
    cz__gfx_mark(g, x, y, x + w, y + h);
}

CZ__SHADOWED_VOID(cz_gfx_circle, (int cx, int cy, int r, cz_color_t c, bool fill), (cx, cy, r, c, fill))
{
    if (r < 0)
        return;
    cz_gfx_t *g = tgt;
    int s = SC(g);
    aa_box(g, (cx - r) * s, (cy - r) * s, (2 * r + 1) * s, (2 * r + 1) * s, ((float)r + 0.5f) * (float)s, c,
           fill ? 0.0f : (float)s);
    cz__gfx_mark(g, cx - r, cy - r, cx + r + 1, cy + r + 1);
}

#ifdef __ARM_NEON
#include <arm_neon.h>
/* A keyed layer often leaves whole spans untouched. Classify one 64-byte
 * block before reading the background. Only mixed blocks need blending. */
static inline void keyed32(u16 *dst, uint16x8x4_t v, uint16x8_t k)
{
    uint16x8_t a = vceqq_u16(v.val[0], k), b = vceqq_u16(v.val[1], k);
    uint16x8_t c = vceqq_u16(v.val[2], k), d = vceqq_u16(v.val[3], k);
#ifdef __aarch64__
    if (vminvq_u16(vandq_u16(vandq_u16(a, b), vandq_u16(c, d))))
        return;
    if (vmaxvq_u16(vorrq_u16(vorrq_u16(a, b), vorrq_u16(c, d))))
#endif
    {
        v.val[0] = vbslq_u16(a, vld1q_u16(dst), v.val[0]);
        v.val[1] = vbslq_u16(b, vld1q_u16(dst+8), v.val[1]);
        v.val[2] = vbslq_u16(c, vld1q_u16(dst+16), v.val[2]);
        v.val[3] = vbslq_u16(d, vld1q_u16(dst+24), v.val[3]);
    }
    vst1q_u16_x4(dst, v);
}
#endif

/* Consume RGB565 in long consecutive bursts. Keep overlap
 * semantics of the scalar left-to-right blit and never read past a row. */
static void keyed_row(u16 *dst, const u16 *src, int n, u16 key)
{
#ifdef __ARM_NEON
    if ((uintptr_t)dst - (uintptr_t)src >= (size_t)n * sizeof(u16)) {
        uint16x8_t k = vdupq_n_u16(key);
        /* Issue both reads before consuming the first, especially for
         * non-cacheable V3D surfaces mapped into an ELF app. */
        for (; n >= 64; n -= 64, src += 64, dst += 64) {
            uint16x8x4_t lo = vld1q_u16_x4(src);
            uint16x8x4_t hi = vld1q_u16_x4(src+32);
            keyed32(dst, lo, k);
            keyed32(dst+32, hi, k);
        }
        if (n >= 32) {
            keyed32(dst, vld1q_u16_x4(src), k);
            src += 32;
            dst += 32;
            n -= 32;
        }
    }
#endif
    for (int i = 0; i < n; ++i)
        if (src[i] != key) dst[i] = src[i];
}

/* source rectangle of a w x h image placed at x,y, clipped (logical):
 * returns false if invisible */
static bool clip_src(cz_gfx_t *g, int x, int y, int w, int h, cz_rect_t *dst, int *sx, int *sy)
{
    cz_rect_t r = { x, y, x + w, y + h };
    if (w <= 0 || h <= 0 || !cz_rect_intersect(dst, &r, &g->clip))
        return false;
    *sx = dst->x0 - x;
    *sy = dst->y0 - y;
    return true;
}

/* write a scaled-up row of logical pixels: n logical pixels from src to the
 * s physical rows starting at out */
static inline void row_up(u16 *out, int st, const u16 *src, int n, int s)
{
    if (s == 1) {
        memcpy(out, src, (size_t)n * 2);
        return;
    }
    u16 *o = out;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < s; k++)
            *o++ = src[i];
    for (int r = 1; r < s; r++)
        memcpy(out + r * st, out, (size_t)n * s * 2);
}

CZ__SHADOWED_VOID(cz_gfx_blit, (int x, int y, int w, int h, const u16 *pixels), (x, y, w, h, pixels))
{
    cz_gfx_t *g = tgt;
    cz_rect_t d;
    int sx, sy;
    if (!pixels || !clip_src(g, x, y, w, h, &d, &sx, &sy))
        return;
    int n = d.x1 - d.x0, s = SC(g), st = ST(g);
    for (int yy = d.y0; yy < d.y1; yy++, sy++)
        row_up(g->fb + yy * s * st + d.x0 * s, st, pixels + sy * w + sx, n, s);
    cz_rect_union(&g->dirty, &d);
}

#if defined(__ARM_NEON) && defined(__CARDPUTER_OS__) && !defined(CZ_USER_LIB)
/* On A53 the paired loads in memcpy sustain more outstanding reads from
 * uncached RAM than interleaved SIMD loads and blends. Stage only one LCD
 * row. Separate stack frame keeps the scratch off the ordinary blit path. */
static __attribute__((noinline)) void keyed_dma(u16 *dst, int stride, const u16 *src,
                                                int pitch, int n, int rows, u16 key)
{
    u16 row[W] CZ_ALIGNED(64);
    for (int y = 0; y < rows; ++y) {
        memcpy(row, src + y*pitch, n * sizeof(*src));
        keyed_row(dst + y*stride, row, n, key);
    }
}
#endif

CZ__SHADOWED_VOID(cz_gfx_blit_key, (int x, int y, int w, int h, const u16 *pixels, u16 transparent), (x, y, w, h, pixels, transparent))
{
    cz_gfx_t *g = tgt;
    cz_rect_t d;
    int sx, sy;
    if (!pixels || !clip_src(g, x, y, w, h, &d, &sx, &sy))
        return;
#ifdef __CARDPUTER_OS__
    /* Only a matching GL output with a known transparent clear can
     * reduce this read. Preserve the original source pitch and clip. */
    extern bool cz__gl_key_rect(const u16 *, int, int, u16, int *, int *, int *, int *);
    int l, t, r, b;
    if (cz__gl_key_rect(pixels, w, h, transparent, &l, &t, &r, &b)) {
        cz_rect_t region = {x+l, y+t, x+r, y+b};
        if (!cz_rect_intersect(&d, &d, &region)) return;
        sx = d.x0 - x;
        sy = d.y0 - y;
    }
#endif
#if defined(__ARM_NEON) && defined(__CARDPUTER_OS__) && !defined(CZ_USER_LIB)
    int n = d.x1 - d.x0;
    if (SC(g) == 1 && n >= 64 && n <= W) {
        cz_mem_layout_t m;
        cz_mem_layout(&m);
        if ((uintptr_t)pixels >= m.dma_start && (uintptr_t)pixels < m.dma_end &&
            ((uintptr_t)g->fb < m.dma_start || (uintptr_t)g->fb >= m.dma_end)) {
            keyed_dma(g->fb + d.y0*ST(g) + d.x0, ST(g), pixels + sy*w + sx,
                      w, n, d.y1 - d.y0, transparent);
            cz_rect_union(&g->dirty, &d);
            return;
        }
    }
#endif
    for (int yy = d.y0; yy < d.y1; yy++, sy++) {
        const u16 *src = pixels + sy * w + sx;
        if (SC(g) == 1) {
            keyed_row(g->fb + yy * ST(g) + d.x0, src, d.x1 - d.x0, transparent);
            continue;
        }
        for (int xx = d.x0; xx < d.x1; xx++, src++)
            if (*src != transparent)
                put(g, xx, yy, *src);
    }
    cz_rect_union(&g->dirty, &d);
}

void cz__gfx_bits(cz_gfx_t *g, int x, int y, int w, int h, const u8 *bits, cz_color_t fg)
{
    cz_rect_t d;
    int sx, sy;
    if (!bits || !clip_src(g, x, y, w, h, &d, &sx, &sy))
        return;
    int stride = (w + 7) / 8, s = SC(g), st = ST(g);
    for (int yy = d.y0; yy < d.y1; yy++, sy++) {
        const u8 *row = bits + sy * stride;
        if (s == 1) {
            u16 *o = g->fb + yy * st + d.x0;
            for (int i = sx, xx = d.x0; xx < d.x1; xx++, i++, o++)
                if (row[i >> 3] & (0x80 >> (i & 7)))
                    *o = fg;
        } else {
            for (int i = sx, xx = d.x0; xx < d.x1; xx++, i++)
                if (row[i >> 3] & (0x80 >> (i & 7)))
                    put(g, xx, yy, fg);
        }
    }
}

CZ__SHADOWED_VOID(cz_gfx_bitmap1, (int x, int y, int w, int h, const u8 *bits, cz_color_t fg, cz_color_t bg, bool transparent_bg), (x, y, w, h, bits, fg, bg, transparent_bg))
{
    if (!bits || w <= 0 || h <= 0)
        return;
    cz_gfx_t *g = tgt;
    if (!transparent_bg)
        cz__gfx_fill(g, x, y, w, h, bg);
    cz__gfx_bits(g, x, y, w, h, bits, fg);
    cz__gfx_mark(g, x, y, x + w, y + h);
}

CZ__SHADOWED_VOID(cz_gfx_fill_gradient, (int x, int y, int w, int h, cz_color_t top, cz_color_t bottom), (x, y, w, h, top, bottom))
{
    if (w <= 0 || h <= 0)
        return;
    cz_gfx_t *g = tgt;
    int s = SC(g), ph = h * s;
    for (int i = 0; i < ph; i++) {
        u8 a = ph > 1 ? (u8)(255 - (i * 255) / (ph - 1)) : 255;
        pfill(g, x * s, y * s + i, (x + w) * s, y * s + i + 1, cz_color_blend(top, bottom, a));
    }
    cz__gfx_mark(g, x, y, x + w, y + h);
}

CZ__SHADOWED_VOID(cz_gfx_fill_rect_alpha, (int x, int y, int w, int h, cz_color_t c, u8 alpha), (x, y, w, h, c, alpha))
{
    cz_gfx_t *g = tgt;
    cz_rect_t d;
    int sx, sy;
    if (!clip_src(g, x, y, w, h, &d, &sx, &sy))
        return;
    int s = SC(g), st = ST(g);
    for (int yy = d.y0 * s; yy < d.y1 * s; yy++) {
        u16 *o = g->fb + yy * st + d.x0 * s;
        for (int xx = d.x0 * s; xx < d.x1 * s; xx++, o++)
            *o = cz_color_blend(c, *o, alpha);
    }
    cz_rect_union(&g->dirty, &d);
}

CZ__SHADOWED_VOID(cz_gfx_alpha_mask, (int x, int y, int w, int h, const u8 *alpha, cz_color_t fg), (x, y, w, h, alpha, fg))
{
    cz_gfx_t *g = tgt;
    cz_rect_t d;
    int sx, sy;
    if (!alpha || !clip_src(g, x, y, w, h, &d, &sx, &sy))
        return;
    int s = SC(g), st = ST(g);
    for (int yy = d.y0; yy < d.y1; yy++, sy++) {
        const u8 *a = alpha + sy * w + sx;
        for (int xx = d.x0; xx < d.x1; xx++, a++) {
            if (!*a)
                continue;
            u16 *p = g->fb + yy * s * st + xx * s;
            for (int i = 0; i < s; i++, p += st)
                for (int k = 0; k < s; k++)
                    blend_px(p + k, fg, *a);
        }
    }
    cz_rect_union(&g->dirty, &d);
}

/* An aw x ah alpha mask resampled into the logical rectangle w x h at the
 * target's full resolution: each physical pixel averages the mask pixels
 * under it (or picks the nearest when enlarging). */
CZ__SHADOWED_VOID(cz_gfx_alpha_mask_scaled, (int x, int y, int w, int h, const u8 *alpha, int aw, int ah, cz_color_t fg), (x, y, w, h, alpha, aw, ah, fg))
{
    cz_gfx_t *g = tgt;
    if (!alpha || w <= 0 || h <= 0 || aw <= 0 || ah <= 0)
        return;
    int s = SC(g), st = ST(g), pw = w * s, ph = h * s;
    cz_rect_t r = { x, y, x + w, y + h }, d;
    if (!cz_rect_intersect(&d, &r, &g->clip))
        return;
    for (int py = (d.y0 - y) * s; py < (d.y1 - y) * s; py++) {
        int sy0 = py * ah / ph, sy1 = CZ_MAX(sy0 + 1, (py + 1) * ah / ph);
        u16 *o = g->fb + (y * s + py) * st + x * s;
        for (int px = (d.x0 - x) * s; px < (d.x1 - x) * s; px++) {
            int sx0 = px * aw / pw, sx1 = CZ_MAX(sx0 + 1, (px + 1) * aw / pw);
            u32 sum = 0;
            for (int j = sy0; j < sy1; j++)
                for (int i = sx0; i < sx1; i++)
                    sum += alpha[j * aw + i];
            u32 a = sum / (u32)((sy1 - sy0) * (sx1 - sx0));
            if (a)
                blend_px(o + px, fg, (u8)a);
        }
    }
    cz_rect_union(&g->dirty, &d);
}

/* 8-bit coverage at PHYSICAL resolution (vector glyphs): x, y physical,
 * clipped to the physical clip; no dirty marking. */
void cz__gfx_alpha_phys(cz_gfx_t *g, int x, int y, int w, int h, int pitch, const u8 *alpha, cz_color_t fg)
{
    cz_rect_t r = { x, y, x + w, y + h }, d, pc = pclip(g);
    if (!alpha || w <= 0 || h <= 0 || !cz_rect_intersect(&d, &r, &pc))
        return;
    int st = ST(g);
    for (int yy = d.y0; yy < d.y1; yy++) {
        const u8 *a = alpha + (yy - y) * pitch + (d.x0 - x);
        u16 *o = g->fb + yy * st + d.x0;
        for (int xx = d.x0; xx < d.x1; xx++, a++, o++)
            blend_px(o, fg, *a);
    }
}

CZ__SHADOWED_VOID(cz_gfx_scroll, (int x, int y, int w, int h, int dy, cz_color_t fill), (x, y, w, h, dy, fill))
{
    cz_gfx_t *g = tgt;
    cz_rect_t d;
    int sx, sy;
    if (!clip_src(g, x, y, w, h, &d, &sx, &sy))
        return;
    int s = SC(g), stride = ST(g);
    int rows = (d.y1 - d.y0) * s, n = (d.x1 - d.x0) * s, x0 = d.x0 * s, y0 = d.y0 * s, y1 = d.y1 * s;
    int pdy = dy * s;
    if (pdy >= rows || -pdy >= rows) {
        pfill(g, x0, y0, x0 + n, y1, fill);
    } else if (pdy > 0) {
        for (int yy = y1 - 1; yy >= y0 + pdy; yy--)
            memmove(g->fb + yy * stride + x0, g->fb + (yy - pdy) * stride + x0, (size_t)n * 2);
        pfill(g, x0, y0, x0 + n, y0 + pdy, fill);
    } else if (pdy < 0) {
        int up = -pdy;
        for (int yy = y0; yy < y1 - up; yy++)
            memmove(g->fb + yy * stride + x0, g->fb + (yy + up) * stride + x0, (size_t)n * 2);
        pfill(g, x0, y1 - up, x0 + n, y1, fill);
    }
    cz_rect_union(&g->dirty, &d);
}

void cz_gfx_read(int x, int y, int w, int h, u16 *out)
{
    cz_gfx_t *g = tgt;
    cz_rect_t b = bounds_of(g), r = { x, y, x + w, y + h }, d;
    if (!out || w <= 0 || h <= 0 || !cz_rect_intersect(&d, &r, &b))
        return;
    int s = SC(g), st = ST(g);
    for (int yy = d.y0; yy < d.y1; yy++) {
        const u16 *src = g->fb + yy * s * st + d.x0 * s;
        u16 *o = out + (yy - y) * w + (d.x0 - x);
        if (s == 1)
            memcpy(o, src, (size_t)(d.x1 - d.x0) * 2);
        else
            for (int xx = d.x0; xx < d.x1; xx++, src += s)
                *o++ = *src;
    }
}

/* ======================================================================
 * full-resolution pixel save / restore and surface copies
 * ====================================================================== */
struct cz_gfx_pixels {
    cz_rect_t r;          /* logical, clipped to the target bounds */
    int scale;
    int w, h;             /* physical */
    struct cz_gfx_pixels *shadow;   /* the same region of the context's shadow */
    u16 px[];
};

static cz_gfx_pixels_t *save_from(cz_gfx_t *g, const cz_rect_t *r)
{
    cz_rect_t b = bounds_of(g), d;
    if (!r || !cz_rect_intersect(&d, r, &b))
        return NULL;
    int s = SC(g), st = ST(g);
    int w = (d.x1 - d.x0) * s, h = (d.y1 - d.y0) * s;
    cz_gfx_pixels_t *p = cz_malloc(sizeof(*p) + (size_t)w * h * 2);
    if (!p)
        return NULL;
    p->r = d;
    p->scale = s;
    p->w = w;
    p->h = h;
    p->shadow = NULL;
    for (int yy = 0; yy < h; yy++)
        memcpy(p->px + yy * w, g->fb + (d.y0 * s + yy) * st + d.x0 * s, (size_t)w * 2);
    return p;
}

static bool restore_to(cz_gfx_t *g, const cz_gfx_pixels_t *p)
{
    if (!p || SC(g) != p->scale || p->r.x1 > g->width || p->r.y1 > g->height)
        return false;
    int s = p->scale, st = ST(g);
    cz_rect_t pc = pclip(g);
    int x0 = p->r.x0 * s, y0 = p->r.y0 * s;
    cz_rect_t r = { x0, y0, x0 + p->w, y0 + p->h }, d;
    if (cz_rect_intersect(&d, &r, &pc)) {
        for (int yy = d.y0; yy < d.y1; yy++)
            memcpy(g->fb + yy * st + d.x0, p->px + (yy - y0) * p->w + (d.x0 - x0), (size_t)(d.x1 - d.x0) * 2);
        cz__gfx_mark(g, p->r.x0, p->r.y0, p->r.x1, p->r.y1);
    }
    return true;
}

cz_gfx_pixels_t *cz_gfx_pixels_save(const cz_rect_t *r)
{
    cz__shadow_t t;
    if (!cz__gfx_shadow_enter(&t))
        return save_from(tgt, r);
    cz_gfx_pixels_t *p = save_from(tgt, r);
    cz__gfx_shadow_swap(&t);
    if (p)
        p->shadow = save_from(tgt, r);
    cz__gfx_shadow_leave(&t);
    return p;
}

/* A shadow that came or went since the save: the caller repaints both. */
bool cz_gfx_pixels_restore(const cz_gfx_pixels_t *p)
{
    cz__shadow_t t;
    if (!cz__gfx_shadow_enter(&t))
        return restore_to(tgt, p) && (!p || !p->shadow);
    bool ok = restore_to(tgt, p);
    cz__gfx_shadow_swap(&t);
    ok = restore_to(tgt, p ? p->shadow : NULL) && ok;
    cz__gfx_shadow_leave(&t);
    return ok;
}

void cz_gfx_pixels_free(cz_gfx_pixels_t *p)
{
    if (p)
        cz_free(p->shadow);
    cz_free(p);
}

/* src scale = k * dst scale: average k x k blocks (LCD mirror of a 2x window) */
static void copy_down(cz_gfx_t *dst, const cz_rect_t *d, const cz_gfx_t *src, int sx, int sy)
{
    int ds = SC(dst), k = SC(src) / ds, dst_st = ST(dst), src_st = ST(src), n = k * k;
    for (int yy = d->y0 * ds; yy < d->y1 * ds; yy++) {
        u16 *o = dst->fb + yy * dst_st + d->x0 * ds;
        const u16 *srow = src->fb + ((sy * ds) + (yy - d->y0 * ds)) * k * src_st + sx * ds * k;
        for (int xx = 0; xx < (d->x1 - d->x0) * ds; xx++, srow += k) {
            u32 r = 0, g = 0, b = 0;
            for (int j = 0; j < k; j++)
                for (int i = 0; i < k; i++) {
                    u16 p = srow[j * src_st + i];
                    r += p >> 11;
                    g += (p >> 5) & 63;
                    b += p & 31;
                }
            *o++ = (u16)(((r + n / 2) / n) << 11 | ((g + n / 2) / n) << 5 | ((b + n / 2) / n));
        }
    }
}

static void copy_1(cz_gfx_t *dst, int dx, int dy, const cz_gfx_t *src, const cz_rect_t *src_r);

/* a copy to the caller's screen goes to its shadow too (scaled down) */
void cz_gfx_copy(cz_gfx_t *dst, int dx, int dy, const cz_gfx_t *src, const cz_rect_t *src_r)
{
    cz_gfx_ctx_t *cx = CUR;
    copy_1(dst, dx, dy, src, src_r);
    if (!dst || dst != &cx->screen || !cx->shadow || cx->in_shadow)
        return;
    cz_gfx_t *sh = &cx->shadow->screen;
    cz_rect_t keep = sh->clip, b = bounds_of(sh);
    cz_rect_intersect(&sh->clip, &dst->clip, &b);
    copy_1(sh, dx, dy, src, src_r);
    sh->clip = keep;
}

static void copy_1(cz_gfx_t *dst, int dx, int dy, const cz_gfx_t *src, const cz_rect_t *src_r)
{
    if (!dst || !src || !src_r)
        return;
    bool down = SC(src) > SC(dst) && SC(src) % SC(dst) == 0;
    if (SC(dst) != SC(src) && !down)
        return;
    cz_rect_t sb = bounds_of(src), sr;
    if (!cz_rect_intersect(&sr, src_r, &sb))
        return;
    dx += sr.x0 - src_r->x0;
    dy += sr.y0 - src_r->y0;
    cz_rect_t r = { dx, dy, dx + (sr.x1 - sr.x0), dy + (sr.y1 - sr.y0) }, d;
    if (!cz_rect_intersect(&d, &r, &dst->clip))
        return;
    int s = SC(dst), dst_st = ST(dst), src_st = ST(src);
    int sx = sr.x0 + (d.x0 - dx), sy = sr.y0 + (d.y0 - dy);
    if (down) {
        copy_down(dst, &d, src, sx, sy);
        cz_rect_union(&dst->dirty, &d);
        return;
    }
    int n = (d.x1 - d.x0) * s;
    for (int yy = 0; yy < (d.y1 - d.y0) * s; yy++)
        memcpy(dst->fb + (d.y0 * s + yy) * dst_st + d.x0 * s, src->fb + (sy * s + yy) * src_st + sx * s,
               (size_t)n * 2);
    cz_rect_union(&dst->dirty, &d);
}

#undef tgt

#ifdef CZ_USER_LIB
static void lcd_present(void) { cz__u_present(&lcd_ctx); }
#else
/* ======================================================================
 * presentation
 * ====================================================================== */
void cz_gfx_set_overlay(cz_gfx_overlay_fn draw, const cz_rect_t *bounds)
{
    cz_gfx_t *scr = &lcd_ctx.screen;
    cz_rect_t b = bounds_of(scr), nb = { 0, 0, 0, 0 };
    if (draw && bounds)
        cz_rect_intersect(&nb, bounds, &b);
    if (!cz_rect_empty(&ov_bounds) && cz_rect_intersect(&b, &ov_bounds, &b))
        cz_rect_union(&scr->dirty, &b);
    if (!cz_rect_empty(&nb))
        cz_rect_union(&scr->dirty, &nb);
    ov_fn = draw;
    ov_bounds = nb;
}

/* Only for a caller that draws on the LCD itself: an app in a desktop window has
 * a context of its own, and its pictures go through cz_gfx_present(). */
int cz_gfx_direct(const u16 *px)
{
    if (!px)
        return -CZ_EINVAL;
    if (CUR != &lcd_ctx || ov_fn || !cz_display_is_on())
        return -CZ_EAGAIN;
    cz_mutex_lock(&present_mx);
    int rc = ov_fn ? -CZ_EAGAIN : cz_display_show(px);
    if (!rc) {
        direct_px = px;
        lcd_ctx.screen.dirty = cz_rect_xywh(0, 0, 0, 0);
        if (ov_fn)                    /* came up while we waited: shown at the next present */
            cz_rect_union(&lcd_ctx.screen.dirty, &ov_bounds);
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
    lcd_ctx.screen.dirty = bounds_of(&lcd_ctx.screen);
}

bool cz_gfx_direct_active(void) { return direct_px != NULL; }

static void lcd_present(void)
{
    cz_gfx_t *scr = &lcd_ctx.screen;
    if (cz_rect_empty(&scr->dirty))
        return;
    if (!cz_display_is_on())
        return;                       /* keep the damage until the panel is back on */
    cz_mutex_lock(&present_mx);
    cz_gfx_direct_end();              /* an overlay over a direct picture */
    cz_rect_t r = scr->dirty, b = bounds_of(scr);
    scr->dirty = cz_rect_xywh(0, 0, 0, 0);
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
        /* draw the overlays in the LCD context, whatever context the caller has */
        cz_gfx_ctx_t *mine = cz_thread_local(CZ_TLS_GFX);
        cz_thread_set_local(NULL, CZ_TLS_GFX, NULL);
        cz_gfx_state_t st;
        cz_gfx_save(&st);
        lcd_ctx.tgt = &comp;
        comp.clip = r;
        ov_fn(&r);
        comp.dirty = cz_rect_xywh(0, 0, 0, 0);
        cz_gfx_restore(&st);
        cz_thread_set_local(NULL, CZ_TLS_GFX, mine);
        src = fb_comp;
    }
    cz_display_flush(src, &r);
    n_flush++;
    n_pixels += (u64)cz_rect_area(&r);
    cz_mutex_unlock(&present_mx);
}
#endif

/* A context with a shadow is presented when either of them has damage; the
 * presenter takes the shadow's dirty rectangle itself (the dirty rectangle
 * it is given may then be empty). */
void cz_gfx_present(void)
{
    cz_gfx_ctx_t *c = CUR;
    if (c == &lcd_ctx || !c->present) {
        if (c == &lcd_ctx)
            lcd_present();
        return;
    }
    bool sh = c->shadow && !cz_rect_empty(&c->shadow->screen.dirty);
    if (cz_rect_empty(&c->screen.dirty) && !sh)
        return;
    cz_rect_t r = c->screen.dirty, b = bounds_of(&c->screen);
    c->screen.dirty = cz_rect_xywh(0, 0, 0, 0);
    if (cz_rect_intersect(&r, &r, &b) || sh)
        c->present(c, &r);
}

/* Present the LCD context from any thread (the UI manager). */
void cz__gfx_present_lcd(void) { lcd_present(); }

u32 cz_gfx_flush_count(void) { return n_flush; }
u64 cz_gfx_flush_pixels(void) { return n_pixels; }
