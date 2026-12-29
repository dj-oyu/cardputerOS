/* Scalable fonts: FreeType behind a small, cached API (owner: gui/font).
 *
 * Used by gui/gfx to draw text on high-density surfaces (HiDPI windows on
 * HDMI: scale >= 2), where the bitmap fonts would look blocky.  Faces are
 * TrueType/OpenType files on the SD card (/sd/system/fonts/), loaded into
 * RAM on first use.  Everything here is optional at link time: gui/gfx
 * references these functions weakly and falls back to scaled bitmap fonts
 * when the module or the font files are missing.
 *
 * Threads: callable from any thread (not from IRQs).  A cached glyph costs
 * a hash lookup; a new one is hinted and rasterised on a private stack in
 * the calling thread without blocking (typically 50-300 us on the device).
 * Opening a face reads the file once (blocks).
 */
#pragma once
#include <cz/types.h>

typedef struct cz_vfont cz_vfont_t;

/* Roles: the installed faces gfx maps its bitmap fonts to. */
enum {
    CZ_VFONT_MONO = 0,       /* DejaVuSansMono.ttf      (UI and terminal fonts) */
    CZ_VFONT_SANS = 1,       /* DejaVuSans.ttf          (window titles, menus)  */
    CZ_VFONT_SANS_BOLD = 2,  /* DejaVuSans-Bold.ttf                             */
    CZ_VFONT_CJK = 3,        /* any user-supplied CJK face, see docs/modules/font.md */
    CZ_VFONT_ROLES
};

/* One rendered glyph: 8-bit coverage (0 = transparent, 255 = opaque), w x h
 * bytes, rows of w bytes.  The bitmap's top-left pixel is at
 * (pen_x + left, baseline_y - top).  adv64 = horizontal advance, 1/64 px. */
typedef struct {
    const u8 *alpha;          /* NULL when w or h is 0 (space) */
    u16 w, h;
    i16 left, top;
    i32 adv64;
    u32 glyph_index;          /* 0 = the face has no glyph for the code point */
} cz_vglyph_t;

/* Face of a role, opened on first use; NULL if its file is not installed. */
cz_vfont_t *cz_vfont_get(int role);
/* Open a face by path (TTF/OTF, or face 0 of a TTC).  The same path returns
 * the same face.  NULL if the file is missing or not a font. */
cz_vfont_t *cz_vfont_open(const char *path);

/* Metrics at pixel size px (the em size in pixels), rounded to whole
 * pixels: ascent above the baseline, descent below it (positive), and the
 * recommended line height. */
void cz_vfont_metrics(cz_vfont_t *f, int px, int *ascent, int *descent, int *line_h);

/* Render code point cp at pixel size px: anti-aliased, hinted.  Returns
 * false when the face has no glyph for cp (g then describes the face's
 * .notdef box).  The glyph comes from a cache; g->alpha stays valid until
 * the caller's next cz_vfont_* call or until it blocks: a cache miss of
 * any thread may empty the cache (copy it to keep it longer).  Callers need
 * no large stack. */
bool cz_vfont_glyph(cz_vfont_t *f, u32 cp, int px, cz_vglyph_t *g);
/* Advance of cp at px in 1/64 px (0 when missing), from the cache too. */
i32  cz_vfont_advance64(cz_vfont_t *f, u32 cp, int px);
bool cz_vfont_has(cz_vfont_t *f, u32 cp);
/* Path of the file for CZ_VFONT_CJK (setting font.cjk, else the first face in
 * the fonts folder that is not DejaVu); false if there is none. */
bool cz_vfont_cjk_path(char *path, size_t n);
