/* The tray of the HDMI desktop's taskbar (wm_tray.c). */
#ifndef CZ_GUI_UI_WM_TRAY_H
#define CZ_GUI_UI_WM_TRAY_H
#include "ui_priv.h"

/* Lay out (and with draw, draw) the tray right-aligned at logical x xr in
 * the bar's row y .. y + h, into the bound context of desktop scale d.
 * Returns its left edge.  The shapes it rasterises are kept per scale. */
int  wm_tray(int xr, int y, int h, const ui_status_t *s, int d, bool draw);
void wm_tray_free(void);

#endif
