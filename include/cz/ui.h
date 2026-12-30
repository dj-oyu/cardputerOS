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
#include <cz/pointer.h>

#define CZ_UI_STATUSBAR_H 12
#define CZ_UI_APP_Y       CZ_UI_STATUSBAR_H
#define CZ_UI_APP_H       (CZ_LCD_HEIGHT - CZ_UI_STATUSBAR_H)

/* ---- app registry: built-in apps and the ELF apps found on the card, in that order */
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
    /* Optional, in place of main: the app's thread calls run(self, arg), so one
     * function can serve many apps registered at run time (ELF apps,
     * services/elf).  A built-in app leaves it NULL. */
    void      (*run)(const struct cz_app *self, void *arg);
} cz_app_t;
#define CZ_APP_F_HIDDEN     1   /* not shown in launcher (e.g. the launcher itself) */
#define CZ_APP_F_FULLSCREEN 2   /* hide status bar */
#define CZ_APP(ident, ...)                                                      \
    static const cz_app_t __cz_app_##ident                                      \
        __attribute__((used, section(".cz_app." #ident))) = { .id = #ident, __VA_ARGS__ }
/* Shown in the launcher: has main or run, not CZ_APP_F_HIDDEN, available(). */
bool cz_app_listed(const cz_app_t *a);
const cz_app_t *cz_app_find(const char *id);
/* How the launcher draws an app (apps/launcher; weak, may be missing): the
 * tile colour and the built-in 32x32 alpha mask of its icon (NULL: none,
 * then a->icon or a->glyph).  The desktop's taskbar and menu use them. */
cz_color_t cz_app_tile_color(const cz_app_t *a);
const u8  *cz_app_icon_mask(const cz_app_t *a);
int  cz_app_count(void);
const cz_app_t *cz_app_get(int index);
int  cz_app_launch(const char *id, void *arg);   /* switch foreground app */
/* Ask a running app to quit (CZ_UI_EV_QUIT, as closing its window does) and
 * wait up to 3 s for its main() to return.  0, -CZ_ENOENT when it is not
 * running, -CZ_ETIMEDOUT when it did not return in time, -CZ_EINVAL from the
 * app's own thread. */
int  cz_app_quit(const char *id);
/* Apps registered at run time (ELF apps): they join the built-in ones in the
 * launcher, the desktop's menu, `app ID` and cz_app_find.  The cz_app_t must
 * stay valid while it is registered and while it runs.  Returns -CZ_EEXIST
 * when the id is taken, -CZ_ENOSPC when the table (32) is full. */
int  cz_app_register(const cz_app_t *a);
void cz_app_unregister(const cz_app_t *a);
/* Changes whenever an app comes or goes; the launcher then gets
 * CZ_UI_EV_REDRAW and rebuilds its list when this changed. */
u32  cz_app_generation(void);

/* ---- events for apps -------------------------------------------------------- */
enum {
    CZ_UI_EV_NONE = 0,
    CZ_UI_EV_KEY  = 1,     /* key event in .key */
    CZ_UI_EV_QUIT = 2,     /* app must return from main() */
    CZ_UI_EV_TICK = 3,     /* periodic tick if requested */
    CZ_UI_EV_REDRAW = 4,   /* screen was taken over (dialog/sleep): redraw everything */
    CZ_UI_EV_POINTER = 5,  /* mouse in .ptr (only after cz_ui_set_pointer(true)) */
};
/* A mouse event for the app: position in the app's own logical coordinates
 * (320x170, more with cz_ui_set_reflow)
 *  (y counts from the top of the screen, status bar included),
 * whether the app is on the LCD or in a desktop window. */
typedef struct {
    i16 x, y;
    u8  buttons;           /* CZ_PTR_* (cz/pointer.h) held after this event */
    u8  pressed;           /* the button that went down with this event, or 0 */
    u8  released;          /* the button that went up, or 0 */
    u8  clicks;            /* with pressed: 1, 2 for a double click */
    i8  wheel, pan;        /* detents, + = up / right */
} cz_ui_pointer_t;
typedef struct {
    int type;
    cz_key_event_t key;
    cz_ui_pointer_t ptr;   /* additive: CZ_UI_EV_POINTER */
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
/* The same, with the Japanese input method (SKK) already in hiragana. A kernel built without it takes plain text. */
int  cz_ui_input_kana(const char *title, const char *prompt, char *buf, size_t buflen);
bool cz_ui_confirm(const char *title, const char *msg);
/* The same with "No" chosen at first: a stray Enter does no harm. */
bool cz_ui_confirm_no(const char *title, const char *msg);
void cz_ui_message(const char *title, const char *msg);          /* waits for a key */
void cz_ui_progress(const char *title, const char *msg, int percent);  /* non blocking draw */

/* ========================================================================
 * Additive API (gui)
 * ======================================================================== */

/* ---- apps / manager ------------------------------------------------------ */
#define CZ_APP_F_BACKGROUND_TICK 4   /* keep CZ_UI_EV_TICK running while the display is off */
#define CZ_APP_F_RAW_HOME        8   /* Fn+K (CZ_KEY_HOME with CZ_MOD_FN) is delivered to the app as a
                                       normal key (terminals: Home = line start). Fn+Esc and a HOME key
                                       without Fn (side/emulator button) still return to the launcher.
                                       A USB keyboard's Home (src CZ_KEY_SRC_EXT) goes to every app. */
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
/* Mouse: an app (or a widget, for as long as it runs) that handles
 * CZ_UI_EV_POINTER calls cz_ui_set_pointer(true); returns the previous state
 * so calls nest.  Without it the app gets no pointer events: its wheel turns
 * into UP / DOWN keys and a click only focuses its window. */
bool cz_ui_set_pointer(bool on);
/* Pointer helpers for list-like screens: the row (0-based) of a y inside a
 * list whose first row starts at y0, rows row_h tall, n rows; -1 outside. */
static inline int cz_ui_pointer_row(const cz_ui_pointer_t *p, int y0, int row_h, int n)
{
    if (p->y < y0 || row_h <= 0)
        return -1;
    int r = (p->y - y0) / row_h;
    return r < n ? r : -1;
}
bool cz_ui_running(void);                 /* UI manager active (a display exists) */
const cz_app_t *cz_ui_foreground(void);   /* foreground app or NULL */
void cz_ui_home(void);                    /* like pressing HOME: quit app, back to launcher */
void cz_ui_request_redraw(void);          /* post CZ_UI_EV_REDRAW to the foreground app */
void cz_ui_request_tick(void);            /* post one CZ_UI_EV_TICK: state changed, the app draws the difference */
/* Show/hide the status bar for the calling (foreground) app at runtime.
 * The app area then starts at cz_ui_app_y(). */
void cz_ui_set_fullscreen(bool on);
int  cz_ui_app_y(void);                   /* CZ_UI_APP_Y, or 0 when fullscreen */
/* The caller's app lays itself out for any screen size from 320x170 up
 * (terminals).  On the HDMI desktop a larger window then has a larger screen,
 * with text of the same size, instead of the 320x170 one enlarged; a smaller
 * one still shrinks it.  The size is cz_gfx()->width x cz_gfx()->height (status
 * bar rows included): read it after this call and at every CZ_UI_EV_REDRAW.  On
 * the LCD it stays 320x170.  Turn it off for screens laid out for 320x170 and
 * for cz_ui_menu / cz_ui_input.  Returns the previous state. */
bool cz_ui_set_reflow(bool on);
/* The LCD mirror of such a window shows a 320x170 part of it: its top left
 * corner (the status bar rows do not count).  No effect without one. */
void cz_ui_set_lcd_view(int x, int y);
/* The caller's window on the HDMI desktop covers the whole monitor, without title
 * bar and task bar (as Alt+Shift+Enter does), or goes back to what it was; the
 * user can still leave it with the keys.  Without a desktop the wish is kept for
 * when a monitor is plugged in.  Not to be confused with cz_ui_set_fullscreen.
 * With cz_ui_set_reflow the app's screen has the monitor's proportions.  Read
 * the size again after this call.  Returns the previous state. */
bool cz_ui_set_window_full(bool on);
/* The same for a maximised window, which keeps its title bar and the task bar.  The
 * user can make it smaller again. */
bool cz_ui_set_window_max(bool on);
/* The LCD does not mirror the caller's window while a monitor is connected, but
 * shows a picture of its own (320x170, the status bar on top): the app draws it
 * between cz_ui_lcd_begin() and cz_ui_lcd_end(), with the usual cz_gfx calls.
 * It stays until it is drawn again; do that at every CZ_UI_EV_REDRAW, too.
 * begin answers false if there is nothing to draw on (no monitor, wm.lcd=0);
 * then no end.  Between them do not wait, present or call cz_ui.  Not for ELF
 * apps.  cz_ui_set_lcd_panel returns the previous state. */
bool cz_ui_set_lcd_panel(bool on);
bool cz_ui_lcd_begin(void);
void cz_ui_lcd_end(void);
/* A picture that changes often over a part of the caller's window on a monitor, enlarged by the display's
 * hardware where it can (nothing else in front of it, a whole-numbered wm.scale), else by the CPU.  `cover` is
 * what the app has above it.  x, y, dw, dh count in the pixels of cz_gfx() times its scale.  The buffers are the
 * caller's, from cz_memalign(64, ...) with pitches of whole 64 bytes; they are read until 20 ms after another one, or NULL,
 * was set.  Not for ELF apps.  All answer false when there is none (any more): no monitor, it is dark, or the
 * window has another size: then draw the picture as usual. */
typedef struct {
    const void *px;                 /* RGB565, or alpha: 0xAARRGGBB, multiplied with it */
    size_t skip;                    /* bytes from px to the first pixel that is shown */
    int   w, h, pitch;
    bool  alpha;
    int   x, y, dw, dh;
    const u32 *cover;               /* dw x dh, as with alpha; NULL: nothing */
    int   cover_pitch;
} cz_ui_over_t;
bool cz_ui_over_ready(void);                      /* would there be one? */
bool cz_ui_set_over(const cz_ui_over_t *o);       /* NULL: away with it */
void cz_ui_over_last(void);                       /* it goes with the app's next present, so that nothing is missing between */
bool cz_ui_over_frame(const void *px);            /* the next picture, of the same shape; from any thread of the app */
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

/* ---- the HDMI desktop (gui/ui/wm.c) ---------------------------------------------- */
/* Settings: wm.enable (desktop on HDMI), wm.scale (0 auto = height / 480, else 1 to 4,
 * also fractional: 1.25, 1.5, ...), wm.lowres (render at half resolution, the planes
 * scale up; even scales only), wm.lcd (mirror the focused window on the LCD).  Change
 * them with cz_setting_set*, then cz_ui_desktop_apply; or cz_ui_desktop_set_scale.
 * Scales are in hundredths: 150 = 1.5x. */
typedef struct {
    bool monitor;                /* an HDMI monitor with a mode is connected */
    bool active;                 /* the desktop is running on it */
    int  mode_w, mode_h;         /* the monitor's mode */
    int  scale_pct;              /* the desktop's scale now (0 when not active) */
    int  setting_pct;            /* wm.scale (0: automatic) */
    int  lw, lh;                 /* its size in logical pixels */
    int  auto_pct;               /* what wm.scale=0 picks for this monitor */
    int  max_pct;                /* the largest scale that still fits a window */
    bool lowres;                 /* rendered at half resolution now */
    bool lowres_ok;              /* the output can scale up (firmware planes) */
} cz_ui_desktop_t;
void cz_ui_desktop_info(cz_ui_desktop_t *out);
void cz_ui_desktop_apply(void);           /* start, stop or rebuild it (asynchronous) */
void cz_ui_desktop_set_scale(int pct);    /* save wm.scale (0: automatic) and apply it */

/* ---- more widgets --------------------------------------------------------------- */
/* Remove the progress box drawn by cz_ui_progress() (restores what was below). */
void cz_ui_progress_done(void);
/* Menu with an optional right-aligned value per item (values may be NULL or
 * contain NULL entries). Same keys/return value as cz_ui_menu. */
int  cz_ui_menu_ex(const char *title, const char *const *items, const char *const *values,
                   int count, int initial);
