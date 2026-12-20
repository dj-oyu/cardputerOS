/* Internal interfaces of the UI module (gui/ui only). */
#pragma once
#include <cz/ui.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/wireless.h>
#include <cz/net.h>

#define UI_TAG "ui"

/* optional services: weak references, NULL when the module is not linked */
int  cz_wifi_status(cz_wifi_status_t *st) __attribute__((weak));
int  cz_net_info(cz_netinfo_t *info) __attribute__((weak));
int  cz_bt_state(void) __attribute__((weak));
bool cz_bt_audio_active(void) __attribute__((weak));
void cz_player_status(cz_player_status_t *st) __attribute__((weak));
int  cz_pm_add_listener(void (*fn)(int old_state, int new_state)) __attribute__((weak));

/* hide a weak symbol's address from the optimiser (it may assume non-NULL) */
static inline bool ui_have(const void *p)
{
    __asm__("" : "+r"(p));
    return p != NULL;
}
#define UI_HAVE(fn) ui_have((const void *)&(fn))

/* ---- manager (ui.c) ---- */
enum {
    UI_MF_LAUNCH   = 1 << 0,
    UI_MF_EXITED   = 1 << 1,
    UI_MF_STATUS   = 1 << 2,     /* poll status sources */
    UI_MF_OVERLAY  = 1 << 3,     /* overlay changed / expired: present */
    UI_MF_HOME     = 1 << 4,
    UI_MF_PRESENT  = 1 << 5,     /* something was drawn by a non-app thread */
};
void ui_post(u32 flags);                 /* wake the manager */
bool ui_is_fullscreen(void);             /* status bar hidden for the foreground app */
cz_rect_t ui_app_rect(void);             /* current app area */
void ui_repost_redraw(void);             /* widgets: forward a REDRAW to the app later */
bool ui_modal_ok(void);                  /* a UI and an app context exist for the caller */

/* ---- status bar (statusbar.c) ---- */
void ui_status_init(void);
void ui_status_set_title(const char *t);
bool ui_status_refresh(bool force);      /* poll + redraw if changed; true if drawn */
/* Seconds shown in the clock: ms until just after the next wall-clock second
 * (when the next poll should run), else 0. */
int  ui_status_align_ms(void);
void ui_status_hidden(bool hidden);

/* ---- overlays (overlay.c) ---- */
void ui_overlay_init(void);
void ui_overlay_tick(void);              /* manager: expire overlays, present */

/* ---- theme (theme.c) ---- */
void ui_theme_load(void);

/* ---- drawing helpers (widgets.c) ---- */
void ui_draw_panel(const cz_rect_t *r, const char *title);
