/* UI framework: apps, status bar, widgets (owner: gui/ui).
 *
 * Screen layout: status bar y=0..11 (12 px), app area y=12..169 (158 px).
 * One app is in the foreground at a time.  The UI thread ("ui") owns input
 * and the screen; an app's main() runs in its own thread and gets events via
 * cz_ui_get_event().  HOME (Fn+Esc / side HOME button) asks the app to quit
 * (CZ_UI_EV_QUIT) and returns to the launcher.
 */
#pragma once
#include <cz/types.h>
#include <cz/keys.h>
#include <cz/gfx.h>
#include <cz/board.h>

#define CZ_UI_STATUSBAR_H 12
#define CZ_UI_APP_Y       CZ_UI_STATUSBAR_H
#define CZ_UI_APP_H       (CZ_LCD_HEIGHT - CZ_UI_STATUSBAR_H)

/* ---- app registry --------------------------------------------------------- */
typedef struct cz_app {
    const char *id;            /* "music" */
    const char *title;         /* "Music" */
    const u16  *icon;          /* 32x32 RGB565 (0xF81F = transparent) or NULL */
    char        glyph;         /* fallback icon letter */
    u16         color;         /* tile colour */
    void      (*main)(void *arg);
    u32         flags;         /* CZ_APP_F_* */
    int         order;         /* launcher sort order */
    /* Optional: false hides the app from the launcher (and the fallback
     * menu), e.g. its hardware is missing (the Cardputer Zero Lite has no
     * camera).  NULL = always available.  Called often: keep it cheap. */
    bool      (*available)(void);
} cz_app_t;
#define CZ_APP_F_HIDDEN     1   /* not shown in launcher (e.g. the launcher itself) */
#define CZ_APP_F_FULLSCREEN 2   /* hide status bar */
#define CZ_APP(ident, ...)                                                      \
    static const cz_app_t __cz_app_##ident                                      \
        __attribute__((used, section(".cz_app." #ident))) = { .id = #ident, __VA_ARGS__ }
/* Shown in the launcher: has main, not CZ_APP_F_HIDDEN, available(). */
bool cz_app_listed(const cz_app_t *a);
const cz_app_t *cz_app_find(const char *id);
int  cz_app_count(void);
const cz_app_t *cz_app_get(int index);
int  cz_app_launch(const char *id, void *arg);   /* switch foreground app */

/* ---- events for apps -------------------------------------------------------- */
enum {
    CZ_UI_EV_NONE = 0,
    CZ_UI_EV_KEY  = 1,     /* key event in .key */
    CZ_UI_EV_QUIT = 2,     /* app must return from main() */
    CZ_UI_EV_TICK = 3,     /* periodic tick if requested */
    CZ_UI_EV_REDRAW = 4,   /* screen was taken over (dialog/sleep): redraw everything */
};
typedef struct {
    int type;
    cz_key_event_t key;
} cz_ui_event_t;
/* Wait for the next event (timeout ms, -1 forever). Returns event type (NONE on timeout). */
int  cz_ui_get_event(cz_ui_event_t *ev, int timeout_ms);
void cz_ui_set_tick(int period_ms);          /* 0 = off */
bool cz_ui_should_quit(void);

/* ---- status bar & notifications ------------------------------------------- */
void cz_ui_set_title(const char *title);
void cz_ui_statusbar_draw(void);              /* redraw now */
void cz_ui_toast(const char *msg, int ms);    /* transient message */
void cz_ui_notify(const char *title, const char *msg);  /* notification centre */

/* ---- theme ------------------------------------------------------------------ */
typedef struct {
    cz_color_t bg, fg, accent, dim, sel_bg, sel_fg, bar_bg, bar_fg, warn;
    cz_color_t panel, border, ok;      /* additive (gui): dialog bg, frames, success */
} cz_theme_t;
const cz_theme_t *cz_theme(void);

/* ---- simple modal widgets (block the calling app thread) ------------------ */
/* Scrollable list menu; returns selected index or -1 (Esc). */
int  cz_ui_menu(const char *title, const char *const *items, int count, int initial);
/* Line editor; returns length or -1 when cancelled. password masks input. */
int  cz_ui_input(const char *title, const char *prompt, char *buf, size_t buflen, bool password);
bool cz_ui_confirm(const char *title, const char *msg);
void cz_ui_message(const char *title, const char *msg);          /* waits for a key */
void cz_ui_progress(const char *title, const char *msg, int percent);  /* non blocking draw */

/* ========================================================================
 * Additive API (gui)
 * ======================================================================== */

/* ---- apps / manager ------------------------------------------------------ */
#define CZ_APP_F_BACKGROUND_TICK 4   /* keep CZ_UI_EV_TICK running while the display is off */
#define CZ_APP_F_RAW_HOME        8   /* Fn+K (CZ_KEY_HOME with CZ_MOD_FN) is delivered to the app as a
                                       normal key (terminals: Home = line start). Fn+Esc and a HOME key
                                       without Fn (side/emulator button) still return to the launcher. */
#define CZ_APP_F_TEXT_INPUT     16   /* the app reads text all the time (terminals, REPLs): the arrow
                                       shortcut below is never applied to it */
/* Arrows without Fn ("navigation keys"): while the foreground app does not
 * take text, the inverted-T keys F, Z, X, C arrive as CZ_KEY_UP / LEFT / DOWN /
 * RIGHT (ch 0) without Fn.  Aa + key (Shift) still gives the letter, and with
 * Ctrl, Alt, Sym or Fn held the keys behave as usual.  The decision is made
 * when the key goes down; its repeats and release follow it.  Setting
 * input.nav_keys (default 1) turns the shortcut off globally.
 * Apps that read text call cz_ui_set_text_input(true) for as long as they do
 * (cz_ui_input() does it by itself; CZ_APP_F_TEXT_INPUT apps never get the
 * shortcut).  Returns the previous state so calls can nest. */
bool cz_ui_set_text_input(bool on);
/* True when F/Z/X/C would currently be turned into arrows for the
 * foreground app. */
bool cz_ui_nav_keys_active(void);
/* Ticks are paused while the display is off (battery) unless the app has
 * CZ_APP_F_BACKGROUND_TICK.  Key RELEASE events are delivered too: most apps
 * should only act on CZ_KEY_PRESSED / CZ_KEY_REPEAT (see cz_ui_key_down). */
static inline bool cz_ui_key_down(const cz_ui_event_t *ev)
{
    return ev->type == CZ_UI_EV_KEY && ev->key.action != CZ_KEY_RELEASED;
}
bool cz_ui_running(void);                 /* UI manager active (a display exists) */
const cz_app_t *cz_ui_foreground(void);   /* foreground app or NULL */
void cz_ui_home(void);                    /* like pressing HOME: quit app, back to launcher */
void cz_ui_request_redraw(void);          /* post CZ_UI_EV_REDRAW to the foreground app */
/* Show/hide the status bar for the calling (foreground) app at runtime.
 * The app area then starts at cz_ui_app_y(). */
void cz_ui_set_fullscreen(bool on);
int  cz_ui_app_y(void);                   /* CZ_UI_APP_Y, or 0 when fullscreen */
/* Post a key event to the foreground app as if typed (automation, tests). */
void cz_ui_inject_key(const cz_key_event_t *ev);

/* ---- status bar, toasts, OSD, notifications -------------------------------- */
/* On-screen display with a level bar (volume/brightness style), ms <= 0: 1.2 s. */
void cz_ui_osd(const char *label, int percent, int ms);
typedef struct {
    char title[32];
    char msg[96];
    i64  time;            /* cz_wallclock() when posted */
} cz_ui_notification_t;
/* Notification centre: most recent first.  Returns the number copied. */
int  cz_ui_notifications(cz_ui_notification_t *out, int max);
int  cz_ui_notifications_unread(void);
void cz_ui_notifications_clear(void);     /* marks all read and empties the list */

/* ---- theme -------------------------------------------------------------------- */
/* cz_theme_t gains (additive, at the end): panel (dialog background), border, ok. */
enum { CZ_THEME_DARK = 0, CZ_THEME_CONTRAST = 1, CZ_THEME_COUNT };
void cz_theme_select(int id);             /* also saved as setting ui.theme */
int  cz_theme_current(void);
void cz_theme_set_accent(int index);      /* index into cz_theme_accent(); setting ui.accent */
int  cz_theme_accent_count(void);
cz_color_t cz_theme_accent(int index);
const char *cz_theme_accent_name(int index);

/* ---- more widgets --------------------------------------------------------------- */
/* Remove the progress box drawn by cz_ui_progress() (restores what was below). */
void cz_ui_progress_done(void);
/* Menu with an optional right-aligned value per item (values may be NULL or
 * contain NULL entries). Same keys/return value as cz_ui_menu. */
int  cz_ui_menu_ex(const char *title, const char *const *items, const char *const *values,
                   int count, int initial);
