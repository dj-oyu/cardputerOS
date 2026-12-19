/* Internal helpers shared by gfx.c and text.c (gui/gfx only). */
#pragma once
#include <cz/gfx.h>

extern cz_gfx_t *cz__gfx_tgt;      /* current drawing target */
/* Add the intersection of [x0,x1)x[y0,y1) with the target clip to its dirty region. */
void cz__gfx_mark(cz_gfx_t *g, int x0, int y0, int x1, int y1);
/* Draw a 1-bpp bitmap (stride (w+7)/8) clipped, without dirty marking. */
void cz__gfx_bits(cz_gfx_t *g, int x, int y, int w, int h, const u8 *bits, cz_color_t fg);
void cz__gfx_fill(cz_gfx_t *g, int x, int y, int w, int h, cz_color_t c);   /* no dirty marking */
