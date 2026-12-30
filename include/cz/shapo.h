/* ShapoGFX render path (owner: gui/shapo).
 *
 * CardputerOS-side contract for drawing through ShapoGFX 2D on any RGB565
 * surface, exposed as plain C so every app can use it (see
 * .pi/vc-architecture.md section 6):
 *
 *   - Output format is native RGB565 only (third_party/shapo-gfx/
 *     cz-shapo-config.h); colours here are the same cz_color_t as <cz/gfx.h>.
 *   - Draw ONLY into cacheable RAM: the frame buffer or caller-owned static
 *     strip / HUD surfaces - never into the non-cacheable DMA pool.
 *   - Zero dynamic allocation per frame: contexts use fixed static arenas,
 *     and cached static backgrounds live in caller-provided buffers wrapped
 *     with cz_shapo_wrap() (dirty-region updates: redraw what changed, then
 *     blit the regions you touched).
 *   - Every primitive is anti-aliased where ShapoGFX provides it (rounded
 *     rects, ellipses, ring sectors); angles are radians, clockwise on
 *     screen from +x; text strings are UTF-8.
 *
 * Screen context: cz_shapo_screen() re-targets onto the current cz_gfx
 * frame buffer (at the scale of a HiDPI window, and on the LCD's copy of it
 * as well; coordinates stay logical) and clips to the UI clip ∩ limit, and marks everything it
 * paints dirty for cz_gfx_present().  Wrapped contexts draw purely into the
 * caller's memory and touch nothing else. */
#pragma once
#include <cz/types.h>
#include <cz/gfx.h>

typedef struct cz_shapo cz_shapo_t;
typedef struct cz_shapo_rig cz_shapo_rig_t;
/* 12 floats per bone: parent (-1 for root), two local x/y/radian keys,
 * then world x/y/cos/sin and slot index in paint order. */
bool cz_shapo_rig_pose(cz_shapo_rig_t **state, float *rows, int count, float phase);
void cz_shapo_rig_free(cz_shapo_rig_t *state);

/* The shared context on the screen frame buffer (clipped like normal
 * drawing).  NULL when there is no frame buffer yet. */
cz_shapo_t *cz_shapo_screen(void);

/* A context over caller-owned static RGB565 pixels (w*h, w/h <= 2047), for
 * cached HUD backgrounds.  Up to four wraps live at a time; an existing
 * wrap of the same buffer returns the same context.  Pixels must outlive
 * every use of the context. */
cz_shapo_t *cz_shapo_wrap(void *pixels, int w, int h);
/* Release an exclusively owned wrap before freeing its pixel storage. */
void cz_shapo_unwrap(cz_shapo_t *s);

/* Synchronous RGB565 raster pass. The callback borrows the surface only
 * until it returns. Write inside clip (absolute, half-open) and do not
 * retarget the context. Stride is in pixels. No intermediate image.
 * On the screen, pixels and clip are PHYSICAL: `scale` of them per logical
 * pixel of `area` (1 on the LCD and for wraps). The callback scales what it
 * draws. It runs once more for the LCD's copy of a desktop window, so it
 * must not advance any state. */
typedef struct {
    u16 *pixels;
    int stride;
    cz_rect_t clip;
    int scale;
} cz_shapo_surface_t;
typedef void (*cz_shapo_paint_t)(const cz_shapo_surface_t *, void *);
bool cz_shapo_raster(cz_shapo_t *s, const cz_rect_t *area, cz_shapo_paint_t paint, void *user);
static inline u16 *cz_shapo_row(const cz_shapo_surface_t *surface, int y)
{
    return surface->pixels + y * surface->stride;
}
/* Expand a run of indices into a scanline. The caller supplies a palette
 * covering every index in the run. */
static inline void cz_shapo_indexed(u16 *dst, const u8 *indices, int count, const u16 *palette)
{
    for (int i = 0; i < count; ++i) dst[i] = palette[indices[i]];
}

/* ---- drawing (alpha 0..255: 255 = overwrite, 128 = half blend) ---------- */
/* Change edge smoothing, returning the old value for scoped rendering. */
bool cz_shapo_set_antialias(cz_shapo_t *s, bool on);
void cz_shapo_clear(cz_shapo_t *s, cz_color_t c);
void cz_shapo_fill_rect(cz_shapo_t *s, int x, int y, int w, int h,
                        cz_color_t c, int alpha);
/* Anti-aliased rounded rectangles; draw_round_rect strokes the edge. */
void cz_shapo_fill_round_rect(cz_shapo_t *s, int x, int y, int w, int h,
                              int radius, cz_color_t c, int alpha);
void cz_shapo_draw_round_rect(cz_shapo_t *s, int x, int y, int w, int h,
                               int radius, cz_color_t c);
/* Anti-aliased circles (cx/cy centre, r >= 0). */
void cz_shapo_fill_circle(cz_shapo_t *s, int cx, int cy, int r,
                          cz_color_t c, int alpha);
void cz_shapo_draw_circle(cz_shapo_t *s, int cx, int cy, int r, cz_color_t c);
/* Anti-aliased ring / progress arc: ring of `thickness` px between the
 * centre circle radius r and r - thickness, from start_rad to end_rad
 * (clockwise).  For a progress gauge: start = -PI/2 (top),
 * end = -PI/2 + 2*PI*pct/100 (see CZ_SHAPO_PROGRESS_* helpers). */
void cz_shapo_ring_sector(cz_shapo_t *s, int cx, int cy, int r, int thickness,
                          float start_rad, float end_rad, cz_color_t c,
                          int alpha);
/* 1 px line. */
void cz_shapo_line(cz_shapo_t *s, int x0, int y0, int x1, int y1, cz_color_t c);
void cz_shapo_quad(cz_shapo_t *s, float x, float y, float cx, float cy,
                   float ex, float ey, float width, cz_color_t color);
/* Subpixel float line and filled anti-aliased triangle (for 3D STL/toolpath rendering). */
void cz_shapo_line_f(cz_shapo_t *s, float x0, float y0, float x1, float y1,
                     cz_color_t c, int alpha);
void cz_shapo_fill_triangle_f(cz_shapo_t *s, float x0, float y0, float x1, float y1,
                              float x2, float y2, cz_color_t c, int alpha);

/* Opaque copy of an RGB565 region from caller memory (sw x sh) onto s at
 * dx/dy; src NULL = the whole source.  Clipped; the fast background path. */
void cz_shapo_blit(cz_shapo_t *s, int dx, int dy, const void *src_pixels,
                   int sw, int sh, const cz_rect_t *src);

/* ---- text (UTF-8) -------------------------------------------------------- */
enum { CZ_SHAPO_FONT_SMALL = 0,   /* 8 px monospace            */
       CZ_SHAPO_FONT_UI = 1,      /* 12 px proportional        */
       CZ_SHAPO_FONT_LARGE = 2 }; /* 21 px proportional        */
/* y is the top of the glyph line box.  bg NULL = transparent.  Returns the
 * x after the text. */
int cz_shapo_text(cz_shapo_t *s, int x, int y, const char *utf8, int font,
                  cz_color_t fg, const cz_color_t *bg);
/* Advance width of a string in the given font (identity transform). */
int cz_shapo_text_width(const char *utf8, int font);
/* Line box height and baseline offset (top of line box -> baseline). */
int cz_shapo_font_height(int font);
int cz_shapo_font_ascent(int font);

/* Convenience for gauges: fraction 0..1000 as an angle sweep from the top. */
#define CZ_SHAPO_PI 3.14159265358979f
#define CZ_SHAPO_PROGRESS_START (-0.5f * CZ_SHAPO_PI)
static inline float cz_shapo_progress_angle(int permille)
{
    if (permille < 0)
        permille = 0;
    if (permille > 1000)
        permille = 1000;
    float end = CZ_SHAPO_PROGRESS_START + 2.0f * CZ_SHAPO_PI * (float)permille / 1000.0f;
    /* A full ring must close: >= 2 pi draws the whole ring (shapo rule). */
    if (permille >= 1000)
        end = CZ_SHAPO_PROGRESS_START + 2.0f * CZ_SHAPO_PI + 0.001f;
    return end;
}
