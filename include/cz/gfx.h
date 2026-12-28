/* 2D graphics on the 320x170 RGB565 frame buffer (owner: gui/gfx).
 * Drawing goes to an in-RAM frame buffer; cz_gfx_present() pushes the dirty
 * region to the display HAL.  Only the foreground UI thread draws.
 *
 * Coordinates are absolute screen pixels; every primitive is clipped to the
 * current clip rectangle (which the UI manager additionally limits to the app
 * area, so apps cannot paint over the status bar) and adds its clipped
 * bounding box to the dirty region.  cz_gfx_present() flushes the union of
 * everything drawn since the last present with ONE cz_display_flush() call.
 * Nothing is flushed while the display is off (the dirty region is kept).  */
#pragma once
#include <cz/types.h>
#include <cz/hal.h>
#include <cz/utf8.h>
#include <cz/kernel.h>

typedef u16 cz_color_t;   /* RGB565 */
#define CZ_RGB(r, g, b) ((cz_color_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define CZ_BLACK   CZ_RGB(0, 0, 0)
#define CZ_WHITE   CZ_RGB(255, 255, 255)
#define CZ_RED     CZ_RGB(255, 0, 0)
#define CZ_GREEN   CZ_RGB(0, 255, 0)
#define CZ_BLUE    CZ_RGB(0, 0, 255)
#define CZ_YELLOW  CZ_RGB(255, 255, 0)
#define CZ_CYAN    CZ_RGB(0, 255, 255)
#define CZ_MAGENTA CZ_RGB(255, 0, 255)
#define CZ_GRAY    CZ_RGB(128, 128, 128)
#define CZ_DARKGRAY CZ_RGB(48, 48, 48)
#define CZ_ORANGE  CZ_RGB(255, 153, 0)

typedef struct cz_font {
    const char *name;
    u8  width, height;      /* cell size (monospace fonts) */
    u8  baseline;
    u32 first, last;        /* code point range covered */
    const u8 *bitmap;       /* row-major, 1 bit per pixel, rows padded to bytes */
    /* optional: glyph lookup for sparse/proportional fonts (NULL = monospace table) */
    const u8 *(*glyph)(const struct cz_font *f, u32 cp, u8 *w);
    /* ---- additive fields (gui) ------------------------------------------
     * baseline = number of pixel rows above the baseline (ascent).
     * Glyph of cp in first..last: bitmap + (cp - first) * height * ((width + 7) / 8),
     * MSB = leftmost pixel.  Code points outside that range are looked up in
     * the sorted ext_cp table (same glyph layout in ext_bitmap), then in the
     * fallback font (drawn with its baseline aligned), else a box is drawn.
     * Use cz_font_lookup() instead of reading the tables yourself.        */
    const u16 *ext_cp;
    const u8  *ext_bitmap;
    u32        ext_count;
    const struct cz_font *fallback;
} cz_font_t;
extern const cz_font_t cz_font_6x8;     /* terminal font (53x21 chars) */
extern const cz_font_t cz_font_8x16;    /* UI font: ProggyClean, 7 px advance x 16 rows
                                           (the name is historical; measure, don't assume 8) */
extern const cz_font_t cz_font_5x7;     /* tiny status-bar font */
/* 12x13 Japanese glyphs (kana, CJK punctuation, fullwidth forms, JIS level-1
 * kanji). Automatically used as the fallback of cz_font_8x16.  Optional:
 * weak, so `&cz_font_ja12 == NULL` if the module was left out. */
extern const cz_font_t cz_font_ja12 __attribute__((weak));
/* 8x8 Japanese glyphs (Misaki Gothic: kana, symbols, fullwidth forms, JIS
 * X 0208 level-1 and level-2 kanji), the fallback of cz_font_6x8.  In the
 * terminal a wide character takes two 6x8 cells.  Weak like cz_font_ja12. */
extern const cz_font_t cz_font_misaki8 __attribute__((weak));

typedef struct {
    u16 *fb;                /* pixels (physical: width*scale x height*scale) */
    int  width, height;     /* logical size: what drawing coordinates address */
    cz_rect_t clip;         /* logical */
    cz_rect_t dirty;        /* logical, accumulated since last present */
    /* ---- additive (HiDPI) ---------------------------------------------------
     * scale: physical pixels per logical pixel (0 or 1 = 1).  Drawing always
     * takes logical coordinates; shapes, lines and fills are drawn at full
     * physical resolution, images are scaled up (nearest), and text uses the
     * scalable fonts (cz/vfont.h) when they are installed.
     * stride: physical pixels per row (0 = width * scale). */
    int  scale;
    int  stride;
} cz_gfx_t;

cz_gfx_t  *cz_gfx(void);                       /* the screen of the caller's context */
void cz_gfx_present(void);                     /* flush dirty region */
void cz_gfx_invalidate(const cz_rect_t *r);    /* NULL = whole screen */
void cz_gfx_set_clip(const cz_rect_t *r);      /* NULL = whole screen */

void cz_gfx_clear(cz_color_t c);
void cz_gfx_pixel(int x, int y, cz_color_t c);
void cz_gfx_hline(int x, int y, int w, cz_color_t c);
void cz_gfx_vline(int x, int y, int h, cz_color_t c);
void cz_gfx_line(int x0, int y0, int x1, int y1, cz_color_t c);
void cz_gfx_rect(int x, int y, int w, int h, cz_color_t c);
void cz_gfx_fill_rect(int x, int y, int w, int h, cz_color_t c);
/* Rounded rectangles and circles are anti-aliased: the edge pixels are
 * blended over what the target already holds, so draw them on a cleared
 * background (drawing the same shape again on top of itself, or a different
 * colour over it, leaves the old edge showing through).  fill = false draws a
 * 1 px outline along the inside of the edge.  A circle covers cx-r..cx+r. */
void cz_gfx_round_rect(int x, int y, int w, int h, int r, cz_color_t c, bool fill);
void cz_gfx_circle(int cx, int cy, int r, cz_color_t c, bool fill);
void cz_gfx_blit(int x, int y, int w, int h, const u16 *pixels);           /* RGB565 */
void cz_gfx_blit_key(int x, int y, int w, int h, const u16 *pixels, u16 transparent);
void cz_gfx_bitmap1(int x, int y, int w, int h, const u8 *bits, cz_color_t fg, cz_color_t bg, bool transparent_bg);
/* Text: UTF-8. Returns x after the last glyph. bg = fg means transparent. */
int  cz_gfx_text(int x, int y, const char *utf8, const cz_font_t *f, cz_color_t fg, cz_color_t bg);
int  cz_gfx_text_width(const char *utf8, const cz_font_t *f);
void cz_gfx_text_center(int y, const char *utf8, const cz_font_t *f, cz_color_t fg, cz_color_t bg);
void cz_gfx_glyph(int x, int y, u32 cp, const cz_font_t *f, cz_color_t fg, cz_color_t bg);

/* ========================================================================
 * Additive API (gui)
 * ======================================================================== */

/* ---- rectangles (x0,y0 inclusive, x1,y1 exclusive) ------------------------ */
static inline bool cz_rect_empty(const cz_rect_t *r) { return r->x1 <= r->x0 || r->y1 <= r->y0; }
static inline cz_rect_t cz_rect_xywh(int x, int y, int w, int h)
{
    cz_rect_t r = { x, y, x + w, y + h };
    return r;
}
/* Intersection; returns false (and an empty *out) when they do not overlap. */
static inline bool cz_rect_intersect(cz_rect_t *out, const cz_rect_t *a, const cz_rect_t *b)
{
    cz_rect_t r = { CZ_MAX(a->x0, b->x0), CZ_MAX(a->y0, b->y0), CZ_MIN(a->x1, b->x1), CZ_MIN(a->y1, b->y1) };
    if (cz_rect_empty(&r)) {
        r.x0 = r.y0 = r.x1 = r.y1 = 0;
        *out = r;
        return false;
    }
    *out = r;
    return true;
}
/* Bounding box of a and b (an empty rectangle is the identity). */
static inline void cz_rect_union(cz_rect_t *acc, const cz_rect_t *r)
{
    if (cz_rect_empty(r))
        return;
    if (cz_rect_empty(acc)) {
        *acc = *r;
        return;
    }
    acc->x0 = CZ_MIN(acc->x0, r->x0); acc->y0 = CZ_MIN(acc->y0, r->y0);
    acc->x1 = CZ_MAX(acc->x1, r->x1); acc->y1 = CZ_MAX(acc->y1, r->y1);
}
static inline int cz_rect_area(const cz_rect_t *r)
{
    return cz_rect_empty(r) ? 0 : (r->x1 - r->x0) * (r->y1 - r->y0);
}

/* ---- colours ---------------------------------------------------------------- */
/* alpha 255 = a, 0 = b */
static inline cz_color_t cz_color_blend(cz_color_t a, cz_color_t b, u8 alpha)
{
    u32 ia = 256 - alpha, aa = alpha + 1u;
    u32 r = (((a >> 11) & 31) * aa + ((b >> 11) & 31) * ia) >> 8;
    u32 g = (((a >> 5) & 63) * aa + ((b >> 5) & 63) * ia) >> 8;
    u32 bl = ((a & 31) * aa + (b & 31) * ia) >> 8;
    return (cz_color_t)((r << 11) | (g << 5) | bl);
}

/* ---- targets, clipping ------------------------------------------------------ */
/* Redirect drawing to an off-screen surface (fb/width/height/clip filled in by
 * the caller; dirty is maintained).  NULL = the screen.  Returns the previous
 * target.  Present always shows the screen. */
cz_gfx_t *cz_gfx_set_target(cz_gfx_t *t);
/* Initialise an off-screen surface over caller memory (w*h pixels). */
void cz_gfx_surface_init(cz_gfx_t *s, u16 *pixels, int w, int h);
void cz_gfx_get_clip(cz_rect_t *out);
/* Outer limit applied to every screen clip (UI manager: app area). NULL = full screen. */
void cz_gfx_set_limit(const cz_rect_t *r);
void cz_gfx_get_limit(cz_rect_t *out);
/* Save/restore target + clips + limit around a short drawing section
 * (clip = screen clip, target_clip = clip of an off-screen target; w, h: the
 * screen's size then: rectangles that reached its edge follow a new size). */
typedef struct { cz_gfx_t *target; cz_rect_t clip, limit, target_clip; int w, h; } cz_gfx_state_t;
void cz_gfx_save(cz_gfx_state_t *s);
void cz_gfx_restore(const cz_gfx_state_t *s);

/* ---- more primitives ---------------------------------------------------------- */
/* Vertical gradient (top -> bottom colour). */
void cz_gfx_fill_gradient(int x, int y, int w, int h, cz_color_t top, cz_color_t bottom);
/* Blend colour c over the rectangle (alpha 255 = opaque). */
void cz_gfx_fill_rect_alpha(int x, int y, int w, int h, cz_color_t c, u8 alpha);
/* Blend an 8-bit alpha mask (w*h bytes) in colour fg over the target. */
void cz_gfx_alpha_mask(int x, int y, int w, int h, const u8 *alpha, cz_color_t fg);
/* An aw x ah alpha mask drawn into the logical w x h rectangle at the
 * target's full resolution (box-filtered down, nearest up): icons that
 * stay sharp on 2x surfaces. */
void cz_gfx_alpha_mask_scaled(int x, int y, int w, int h, const u8 *alpha, int aw, int ah, cz_color_t fg);
/* Thick line (w >= 1 px). */
void cz_gfx_line_w(int x0, int y0, int x1, int y1, int width, cz_color_t c);
/* Scroll the pixels of a rectangle vertically by dy (>0 = down), filling the
 * uncovered rows with fill.  Clipped; fast (memmove), meant for terminals. */
void cz_gfx_scroll(int x, int y, int w, int h, int dy, cz_color_t fill);
/* Copy w*h pixels of the current target into out (clipped to the target bounds;
 * outside pixels are left untouched). */
void cz_gfx_read(int x, int y, int w, int h, u16 *out);

/* ---- text ---------------------------------------------------------------------- */
/* UTF-8 helpers (cz_utf8_next, cz_utf8_encode, cz_utf8_prev, ...) come from
 * <cz/utf8.h> (libc). */
typedef struct {
    const u8 *bits;   /* 1-bpp rows of (w + 7) / 8 bytes; NULL: nothing to draw */
    u8  w, h;         /* bitmap size */
    u8  adv;          /* advance (pixels) */
    i8  dy;           /* row offset from the top of the base font's cell */
} cz_glyph_t;
/* Resolve cp through f, its ext table and fallback chain.  Returns true when
 * found; false = missing (g describes an empty cell; renderers draw a box).
 * Combining marks and other zero-width characters return true with adv 0. */
bool cz_font_lookup(const cz_font_t *f, u32 cp, cz_glyph_t *g);
bool cz_font_has(const cz_font_t *f, u32 cp);
/* Pixel advance of one code point (0 for zero-width characters). */
int  cz_font_advance(const cz_font_t *f, u32 cp);

/* Text ending at x_right (right aligned).  Returns the start x. */
int  cz_gfx_text_right(int x_right, int y, const char *utf8, const cz_font_t *f, cz_color_t fg, cz_color_t bg);
/* Text clipped to max_w pixels, ending in an ellipsis if it does not fit.
 * Returns x after the last glyph. */
int  cz_gfx_text_fit(int x, int y, const char *utf8, int max_w, const cz_font_t *f, cz_color_t fg, cz_color_t bg);
/* Like cz_gfx_text / cz_gfx_text_width for the first n bytes of utf8. */
int  cz_gfx_text_n(int x, int y, const char *utf8, size_t n, const cz_font_t *f, cz_color_t fg, cz_color_t bg);
int  cz_gfx_text_width_n(const char *utf8, size_t n, const cz_font_t *f);
/* Byte length of the longest prefix of utf8 that fits in max_w pixels. */
size_t cz_gfx_text_fit_len(const char *utf8, int max_w, const cz_font_t *f);

/* Proportional text from a scalable face (cz/vfont.h role, e.g.
 * CZ_VFONT_SANS), size = em size in logical pixels, y = top of the line box
 * (cz_gfx_vtext_height() tall).  Drawn at the target's full resolution;
 * transparent background.  Without the face: the 6x8 / 8x16 bitmap font.
 * Returns the x after the text. */
int  cz_gfx_vtext(int x, int y, const char *utf8, int role, int size, cz_color_t fg);
int  cz_gfx_vtext_width(const char *utf8, int role, int size);
int  cz_gfx_vtext_height(int role, int size);
int  cz_gfx_vtext_fit(int x, int y, const char *utf8, int max_w, int role, int size, cz_color_t fg);
/* Word-wrapped text inside box (honours '\n').  align: 0 left, 1 centre,
 * 2 right.  line_h 0 = font height.  draw=false only measures.
 * Returns the number of lines (lines below the box are not drawn). */
enum { CZ_ALIGN_LEFT = 0, CZ_ALIGN_CENTER = 1, CZ_ALIGN_RIGHT = 2 };
int  cz_gfx_text_box(const cz_rect_t *box, const char *utf8, const cz_font_t *f, cz_color_t fg,
                     cz_color_t bg, int align, int line_h, bool draw);

/* ---- presentation ----------------------------------------------------------- */
/* Compositor hook used by the UI for toasts / OSD: while bounds is non-empty,
 * cz_gfx_present() copies the dirty region into a second buffer, calls
 * draw(region) with that buffer as the drawing target (clip = region) and
 * flushes the composite.  The app frame buffer is never touched, so overlays
 * disappear without any redraw by the app.  Changing the bounds invalidates
 * the old and new overlay areas.  draw must not block. */
typedef void (*cz_gfx_overlay_fn)(const cz_rect_t *region);
void cz_gfx_set_overlay(cz_gfx_overlay_fn draw, const cz_rect_t *bounds);
/* A whole 320x170 picture to the panel without the frame buffer: no copy, no
 * comparison (cz_display_show()).  px must stay unchanged until the next
 * cz_gfx_direct() or cz_gfx_direct_end() and, for the transfer, until then or
 * cz_display_wait_idle(): draw the next picture into a second buffer.  < 0 when
 * that is not possible now (display off, a toast or the volume is to be seen,
 * emulator): then cz_gfx_direct_end(), draw px and present as always.
 * cz_gfx_direct_end() puts the last such picture into the frame buffer; call
 * it before drawing anything else.  An overlay that comes up does it itself. */
int  cz_gfx_direct(const u16 *px);
void cz_gfx_direct_end(void);
bool cz_gfx_direct_active(void);
/* ---- contexts (multitasking, windows) ---------------------------------------
 * A context is a screen surface plus the drawing state (target, limit).
 * Every thread draws into its own context (thread-local, inherited by the
 * threads it creates); a thread without one uses the default context, the
 * built-in LCD.  The window manager gives each app window a context whose
 * screen is the window's surface and whose present hook composites it. */
typedef struct cz_gfx_ctx cz_gfx_ctx_t;
/* Called by cz_gfx_present() with the logical dirty rectangle of ctx->screen
 * (already cleared in the surface).  Runs in the presenting thread. */
typedef void (*cz_gfx_present_fn)(cz_gfx_ctx_t *ctx, const cz_rect_t *dirty);
struct cz_gfx_ctx {
    cz_gfx_t   screen;
    cz_gfx_t  *tgt;              /* current target: &screen or an off-screen surface */
    cz_rect_t  limit;            /* outer clip on the screen (logical) */
    cz_gfx_present_fn present;   /* NULL: the display HAL (LCD) */
    void      *user;
    cz_gfx_ctx_t *shadow;        /* cz_gfx_ctx_set_shadow(); NULL: none */
    bool       in_shadow;        /* (gfx internal) a call is drawing both */
};
cz_gfx_ctx_t *cz_gfx_ctx_default(void);
/* Set up ctx over pixels (physical: (w*scale) x (h*scale), stride w*scale). */
void cz_gfx_ctx_init(cz_gfx_ctx_t *ctx, u16 *pixels, int w, int h, int scale,
                     cz_gfx_present_fn present, void *user);
/* Make ctx the drawing context of thread t (NULL = the caller); NULL ctx =
 * the default context.  Returns the previous one. */
cz_gfx_ctx_t *cz_gfx_ctx_bind(cz_thread_t *t, cz_gfx_ctx_t *ctx);
/* Move every thread drawing into `from` (the app thread and the helper
 * threads that inherited it) to `to` (NULL = the LCD).  Before a context's
 * pixels are freed.  Returns the number of threads moved. */
int cz_gfx_ctx_rebind_all(cz_gfx_ctx_t *from, cz_gfx_ctx_t *to);
cz_gfx_ctx_t *cz_gfx_ctx_current(void);
/* Draw everything aimed at ctx's screen into shadow's screen as well (same
 * logical size, its own scale): each primitive and text call runs a second
 * time there, so a 1x shadow of a 2x window holds what the app would draw
 * on the 1x LCD, bitmap fonts included, not a scaled-down copy.  Off-screen
 * targets are not shadowed; cz_gfx_copy() to the screen is.  The shadow
 * collects its own dirty rectangle; ctx's presenter deals with it.
 * NULL: no shadow. */
void cz_gfx_ctx_set_shadow(cz_gfx_ctx_t *ctx, cz_gfx_ctx_t *shadow);
/* Surface over caller memory with a scale (physical pixels, stride w*scale). */
void cz_gfx_surface_init_scaled(cz_gfx_t *s, u16 *pixels, int w, int h, int scale);
static inline int cz_gfx_scale_of(const cz_gfx_t *g) { return g->scale > 1 ? g->scale : 1; }
static inline int cz_gfx_stride_of(const cz_gfx_t *g) { return g->stride ? g->stride : g->width * cz_gfx_scale_of(g); }

/* Pixels of a region of the current target at full physical resolution
 * (dialogs save what they cover).  restore puts them back if the target
 * still has the same scale; returns false otherwise (then repaint). */
typedef struct cz_gfx_pixels cz_gfx_pixels_t;
cz_gfx_pixels_t *cz_gfx_pixels_save(const cz_rect_t *r);
bool cz_gfx_pixels_restore(const cz_gfx_pixels_t *p);
void cz_gfx_pixels_free(cz_gfx_pixels_t *p);
/* Copy the logical rectangle src_r of surface src to dst at dx, dy (logical
 * in dst).  Same scale: a plain copy; src scale a multiple of dst scale:
 * each block is averaged (a 2x window shown on the 1x LCD).  Clipped to
 * dst's clip and src's bounds; marks dst dirty. */
void cz_gfx_copy(cz_gfx_t *dst, int dx, int dy, const cz_gfx_t *src, const cz_rect_t *src_r);

/* Statistics: number of cz_display_flush() calls and flushed pixels so far. */
u32  cz_gfx_flush_count(void);
u64  cz_gfx_flush_pixels(void);
/* True when something was drawn and not yet presented. */
bool cz_gfx_pending(void);
