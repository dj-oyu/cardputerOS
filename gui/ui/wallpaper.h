/* The HDMI desktop's wallpaper (gui/ui/wallpaper.c): portable, host-tested. */
#ifndef CZ_UI_WALLPAPER_H
#define CZ_UI_WALLPAPER_H
#include <cz/types.h>
#include <cz/gfx.h>

typedef struct {
    int w, h;                    /* the painted area (the desktop above the taskbar) */
    cz_color_t accent, bg;       /* the theme it was made for */
    float k[15];                 /* gradient stops and glow colours, linear */
    float *col;                  /* per column: ribbons, vignette, glows (one block with the below) */
    float *rib1, *rib2, *gamma;  /* lookup tables: the ribbons' profiles, linear -> gamma */
    float *rows;                 /* two sample rows (half resolution) and their mix */
    int lw, row_j[2];            /* samples per row; the rows in the cache */
} ui_wallpaper_t;

/* 0, or -1 without memory (for the column table) */
int  ui_wallpaper_init(ui_wallpaper_t *wp, int w, int h, cz_color_t accent, cz_color_t bg);
void ui_wallpaper_free(ui_wallpaper_t *wp);
/* rows y0..y1 into px (row y0 first; stride in pixels) */
void ui_wallpaper_rows(ui_wallpaper_t *wp, u16 *px, int stride, int y0, int y1);
#endif
