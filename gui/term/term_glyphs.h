/* Internal: procedurally drawn glyphs for the terminal (gui/term). */
#pragma once
#include <cz/types.h>

/* Draws box drawing (U+2500-257F), block elements (U+2580-259F), braille
 * (U+2800-28FF) and powerline separators (U+E0B0-E0B3) into a cell.
 * Returns false if cp is not one of those. */
bool cz_term_draw_special(int x, int y, int w, int h, u32 cp, u16 fg, u16 bg);
/* ASCII / Latin-1 approximation for characters the font lacks, 0 = none. */
u32  cz_term_fallback_char(u32 cp);
