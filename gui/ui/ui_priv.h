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
    UI_MF_DESKTOP  = 1 << 6,     /* HDMI plugged / unplugged: start / stop the desktop */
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
/* last polled values: everything the status bar shows (the desktop's
 * taskbar shows the same) */
enum { UI_KB_SHIFT = 1, UI_KB_CAPS = 2, UI_KB_SYM = 4, UI_KB_FN = 8, UI_KB_SYM_LOCK = 16, UI_KB_FN_LOCK = 32 };
typedef struct {
    int  hh, mm, ss;        /* -1: clock not set; ss 0 unless seconds are shown */
    bool h24, secs;
    int  bat;               /* -1 unknown */
    bool charging;
    int  cv;                /* battery voltage in 10 mV steps, -1 hidden (ui.status_volts) */
    int  wifi;              /* -1 off, 0 not connected, 1..4 bars, 5 connecting */
    int  rssi;              /* dBm of the link, 0 hidden (ui.status_rssi) */
    bool wired;
    int  bt;                /* 0 off, 1 on, 2 audio */
    int  play;              /* CZ_PLAYER_* */
    int  unread;            /* notifications */
    u8   kbd;               /* UI_KB_*: keyboard layers */
} ui_status_t;
void ui_status_get(ui_status_t *out);

/* ---- overlays (overlay.c) ---- */
void ui_overlay_init(void);
void ui_overlay_tick(void);              /* manager: expire overlays, present */
void ui_overlay_cursor(bool on, int x, int y);   /* the mouse cursor on the LCD */

/* ---- pointing devices (pointer.c; the desktop's part is in wm.c) ---- */
typedef struct {
    int dx, dy;                  /* desktop pixels (physical), speed applied */
    bool abs;                    /* ax, ay: 0..CZ_PTR_ABS_MAX */
    u16 ax, ay;
    u8 buttons, pressed, released;
    int wheel, pan;
} ui_ptr_t;
void ui_pointer_init(void);
void ui_pointer_key(void);               /* a key was typed: hide the LCD cursor */
void ui_pointer_app_event(void *owner, int x, int y, u8 pressed, u8 released, int wheel, int pan);
void ui_pointer_to_app(void *owner, const cz_ui_pointer_t *p);   /* ui.c: queue it */
bool ui_pointer_wanted(void *owner);
void wm_pointer(const ui_ptr_t *e);      /* the desktop: cursor, frames, taskbar, menu */
bool wm_cursor(int *x, int *y);          /* desktop logical position; true = shown */
void wm_cursor_hide(void);
void wm_logical_size(int *w, int *h);    /* the desktop in logical pixels */

/* ---- theme (theme.c) ---- */
void ui_theme_load(void);

/* ---- desktop window manager on HDMI (wm.c) ----
 * Runs while an HDMI sink is connected (setting wm.enable, default 1).  The
 * manager thread starts / stops it; every running app gets a window whose
 * surface is the app's drawing context.  owner = the app's context in ui.c. */
typedef struct wm_win wm_win_t;
int  wm_start(void);                     /* manager: set up the desktop; 0 = running */
void wm_stop(void);                      /* manager: tear it down (windows first) */
int  wm_restart(void);                   /* new mode / settings, same windows */
void ui_wm_restart(void);                /* the same, through the manager (shell) */
bool wm_mode_changed(void);              /* the monitor's mode is not the desktop's */
void wm_theme_changed(void);             /* repaint the wallpaper and the frames */
bool wm_active(void);
bool wm_output_on(void);                 /* desktop shown (not blanked) */
wm_win_t *wm_win_create(void *owner, const cz_app_t *app, bool fullscreen);
void wm_win_destroy(wm_win_t *w);
cz_gfx_ctx_t *wm_win_gctx(wm_win_t *w);
void wm_win_focus(wm_win_t *w);          /* raise, focus, mirror on the LCD */
void wm_win_set_title(wm_win_t *w, const char *title);
void wm_win_set_fullscreen(wm_win_t *w, bool fs);
void wm_win_set_reflow(wm_win_t *w, bool on);      /* cz_ui_set_reflow */
void wm_win_set_lcd_view(wm_win_t *w, int x, int y);
void wm_win_set_lcd_panel(wm_win_t *w, bool on);    /* cz_ui_set_lcd_panel */
cz_gfx_ctx_t *wm_win_lcd_panel(wm_win_t *w);       /* cz_ui_lcd_begin */
void wm_win_lcd_panel_done(wm_win_t *w);           /* cz_ui_lcd_end */
bool wm_win_over_ready(wm_win_t *w);               /* cz_ui_over_ready */
bool wm_win_set_over(wm_win_t *w, const cz_ui_over_t *o);
void wm_win_over_last(wm_win_t *w);
bool wm_win_over_frame(wm_win_t *w, const void *px);
bool wm_win_is_max(const wm_win_t *w);
void wm_win_set_max(wm_win_t *w, bool on);         /* cz_ui_set_window_max */
bool wm_win_is_full(const wm_win_t *w);
void wm_win_set_full(wm_win_t *w, bool on);        /* cz_ui_set_window_full */
void *wm_top_owner(void);                /* owner of the front window of the workspace shown, NULL if none */
void *wm_any_owner(void);                /* the focused window's owner, else the top one of any workspace */
int  wm_window_count(void);              /* windows on all workspaces */
void wm_focus_none(void);                /* nothing focused: a workspace without windows */
void wm_menu_toggle(void);               /* HOME on the desktop */
bool wm_handle_key(const cz_key_event_t *ev);   /* input thread; true = consumed */
void wm_status_changed(void);            /* manager: taskbar values may have changed */
void wm_power(bool on);                  /* display sleep / wake */
void wm_overlay(const char *toast, const char *osd_label, int osd_pct);  /* NULL, NULL: none */
void wm_ime(const char *text, int x, int y, int height);   /* the SKK box at the caret (app coordinates); NULL: none */
/* callbacks into ui.c */
void ui_wm_focus(void *owner);           /* the WM focused this app (Alt+Tab, ...) */
void ui_wm_unfocus(const char *title);   /* no app has the focus (an empty workspace) */
void ui_wm_close(void *owner);           /* ask the app to quit (Alt+Q) */
void ui_wm_redraw(void *owner);          /* the window's surface changed: REDRAW */
cz_gfx_ctx_t *wm_sink_ctx(void);         /* draws nowhere (threads of closed windows) */

/* ---- drawing helpers (widgets.c) ---- */
void ui_draw_panel(const cz_rect_t *r, const char *title);
