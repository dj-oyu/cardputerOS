/* Desktop window manager on HDMI (owner: gui/ui).
 *
 * While a monitor is connected (and wm.enable is 1) every running app gets a
 * window on an HDMI desktop, JWM style: a taskbar at the bottom (menu
 * button, pager, one button per window, and a tray with what the LCD's
 * status bar shows: wm_tray.c), title
 * bars with minimise / maximise / close marks, and a root menu that lists
 * the apps.  The mouse (pointer.c) works as in JWM: drag a title bar to
 * move, an edge or a corner to resize, double-click it to maximise, click
 * the marks, the task buttons and the menu; a right click on the desktop
 * opens the menu.  The keyboard does
 * all of it too (docs/USAGE.md):
 *
 *   Fn+Esc (HOME)     root menu          Alt+Tab / Alt+Shift+Tab  next window
 *   Alt+Enter         maximise / restore Alt+M                    minimise
 *   Alt+Shift+Enter, Alt+F11  full screen Alt+- / Alt+=            smaller / larger
 *   Alt+Q, Alt+F4     close              Alt+arrows (Alt+F/Z/X/C) move
 *   Alt+1..9          workspace N        Alt+Shift+1..9           send the window there
 *   Ctrl+Alt+Left/Right  previous / next workspace (with Shift: take the window along)
 *
 * Workspaces (wm.workspaces, 4 by default), as JWM's desktops: each window
 * is on one; the taskbar shows the windows of the one shown and a pager
 * (a miniature of each workspace: click one, scroll over it or the bare
 * desktop, drop a dragged title bar on it to send the window there).
 * Showing a window on another workspace (the task of an app started
 * again, `app ID`) goes there.  A workspace without windows has no focus:
 * keys go to no app, and the LCD says which workspace is shown.
 *
 * HiDPI: an app keeps its logical 320x170 screen; its window surface has
 * scale k (the desktop scale D, wm.scale, auto = height / 480, so 2 at
 * 1080p), and gfx draws every primitive and glyph at k times the
 * resolution (vector fonts, cz/vfont.h).  A window can have any size: the
 * app's screen is shown as large as fits in it (the view), drawn at the next
 * integer scale k and shrunk (scaler.c) into a buffer of the window's own;
 * bars fill the rest.  An app that lays itself out for any size (terminals,
 * cz_ui_set_reflow) gets a larger logical screen (aw x ah) instead, at the
 * desktop's scale: the LCD then mirrors a 320x170 part of it.  Only while an edge is dragged the last picture is
 * stretched instead (nearest); the app redraws at the new k on release.  A fractional wm.scale (1.25, 1.5, 1.75, 2.5, ...)
 * draws the whole desktop at the next integer scale into a larger buffer
 * and shrinks what changed into the scan-out buffer (scaler.c).  The LCD mirrors the focused window (wm.lcd=1):
 * each window also has a 1x shadow surface that gfx draws every call into a
 * second time (cz_gfx_ctx_set_shadow), so the LCD shows the app as it looks
 * without HDMI, in the LCD's bitmap fonts, not a scaled-down copy.
 *
 * Composition is done in software, on damage only: an app's present (its
 * gfx context's hook, in the app's thread) repaints that rectangle of the
 * scan-out buffer from the topmost window that covers it, then cleans those
 * rows to RAM; the HVS scans the buffer out (cz/hdmi.h).  Nothing here runs
 * periodically: the taskbar clock follows the status bar's poll, and the
 * output is turned off with the LCD when the power manager sleeps (any key
 * wakes both).  wm.lowres=1 renders the desktop at half the resolution and
 * lets the HVS scale it up: a quarter of the memory traffic for scan-out.
 */
#include "ui_priv.h"
#include "wallpaper.h"
#include "scaler.h"
#include <cz/smp.h>
#include "wm_tray.h"
#include <cz/gfx.h>
#include <cz/hdmi.h>
#include <cz/vfont.h>
#include <cz/hal.h>
#include <cz/tty.h>
#include <cz/mem.h>
#include <cz/power_pm.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define WM_TAG   "wm"
#define MAX_WIN  8
#define TITLE_H  22          /* logical desktop pixels */
#define BAR_H    28
#define APP_W    CZ_LCD_WIDTH
#define APP_H    CZ_LCD_HEIGHT
#define MENU_W   210
#define MENU_ROW 22
#define MENU_MAX 24
#define MOVE_STEP 24
#define WS_MAX   9
#define K_MAX    12          /* largest surface scale (320 x 12 = 3840) */
#define PG_GAP   3           /* between two pager boxes */

void cz_pm_sleep_now(void) __attribute__((weak));
void cz_pm_request_boost(int ms) __attribute__((weak));
cz_color_t cz_app_tile_color(const cz_app_t *a) __attribute__((weak));
const u8 *cz_app_icon_mask(const cz_app_t *a) __attribute__((weak));

struct wm_win {
    bool used;
    void *owner;                 /* ui.c app context */
    const cz_app_t *app;
    char title[40];
    cz_gfx_ctx_t gctx;           /* the app's drawing context */
    u16 *pix;
    cz_gfx_ctx_t lcd;            /* its 1x shadow: what the LCD mirror shows */
    u16 *lcd_pix;                /* NULL: no shadow (wm.lcd=0, no memory) */
    int k;                       /* surface scale */
    int aw, ah;                  /* the app's logical screen (hidden status bar rows included): */
    bool reflow;                 /* 320x170, or as large as the window has room for */
    int lx, ly;                  /* reflow: the part of it the LCD mirrors */
    bool panel;                  /* cz_ui_set_lcd_panel(): lcd is a 320x170 picture of its own, no shadow */
    int ws;                      /* its workspace */
    bool fullscreen;             /* the app hides its status bar: 170 rows, not 158 */
    bool minimized, maximized;
    bool full;                   /* covers the whole monitor, no frame, no taskbar */
    bool sizing;                 /* an edge is being dragged: the view is stretched */
    int x, y;                    /* frame top-left, physical (also while maximised / full: */
    int cw, ch;                  /* client size       where the window goes back to) */
    int vw, vh;                  /* the app's screen as shown in the client (view_rect) */
    u16 *view;                   /* vw x vh: the surface shrunk; NULL: shown 1:1, or no memory */
    ui_taps_t *tx, *ty;
    cz_rect_t stale;             /* of view: the surface changed since it was shrunk */
};

/* what the mouse is over (hit_test) */
enum { HIT_DESKTOP, HIT_MENU, HIT_MENU_ROW, HIT_APPS, HIT_PAGER, HIT_TASK, HIT_BAR, HIT_TITLE, HIT_CLOSE,
       HIT_MAX, HIT_MIN, HIT_CLIENT, HIT_FRAME, HIT_RESIZE, HIT_NONE };
enum { EDGE_L = 1, EDGE_R = 2, EDGE_T = 4, EDGE_B = 8 };    /* HIT_RESIZE: hit_t.idx */
enum { CUR_ARROW, CUR_EW, CUR_NS, CUR_NWSE, CUR_NESW, CUR_N };

static struct {
    bool active, shown;
    int W, H;                    /* the buffer drawn into, physical */
    int D;                       /* desktop scale it is drawn at */
    int pct;                     /* the scale shown, in hundredths (150: 1.5x) */
    int lw, lh;                  /* logical desktop size */
    bool lowres;
    u16 *fb;                     /* drawn into: the scan-out buffer, or for a fractional scale
                                  * a K x buffer that is shrunk into it (scaler.c) */
    int pitch;                   /* bytes */
    bool frac;
    u16 *outb[3];                /* scan-out buffers: three on the device (one is shown, the
                                  * next frame goes into one the monitor no longer reads),
                                  * one in QEMU */
    int nbuf, front;             /* how many, the one shown */
    u64 rel_us[3];               /* when each stopped being shown */
    int out_w, out_h, out_pitch;
    ui_taps_t *tx, *ty;          /* frac: how out's pixels average fb's */
    int rem_x, rem_y;            /* frac / low-res: the fractions of mouse motion */
    cz_gfx_ctx_t gctx;           /* desktop context: screen = fb */
    wm_win_t *order[MAX_WIN];    /* stacking, bottom first */
    int n;
    wm_win_t *focus;             /* NULL on a workspace without windows */
    int ws, nws;                 /* the workspace shown, how many (wm.workspaces) */
    int pg_x0, pg_w, pg_h;       /* the pager's boxes (logical); pg_w 0: no pager */
    int tray_x;                  /* the tray's left edge as last drawn (logical) */
    bool menu_open;
    int menu_sel, menu_n;
    const cz_app_t *menu_apps[MENU_MAX];
    ui_status_t st;
    bool lcd_mirror;
    u64 composed_px;
    int mode_w, mode_h;          /* the HDMI mode the desktop was built for */
    /* mouse */
    int cx, cy;                  /* cursor (physical) */
    bool cur_on;
    struct {                     /* coverage masks at the desktop scale, built when first shown */
        u8 *fill, *edge;
        int w, h, hot;
    } cur[CUR_N];
    int cur_shape;               /* CUR_* */
    struct {                     /* an edge being dragged */
        wm_win_t *w;             /* NULL: none */
        int edges, px, py;       /* EDGE_*, where the button went down */
        int x, y, cw, ch;        /* the window then */
    } rs;
    int task_x0, task_bw;        /* task buttons as last drawn (logical); bw 0 = none */
    struct {
        int kind;                /* HIT_* the left button went down on */
        wm_win_t *w;
        int idx, offx, offy;
        int sx, sy;              /* a title bar: where its window was */
    } press;
    wm_win_t *capture;           /* client that got a press: gets the motion until release */
    wm_win_t *title_w;           /* double clicks on a title bar */
    u64 title_ms;
} wm;

/* the toast / volume OSD of overlay.c, shown above the taskbar too */
static struct {
    bool on, osd;
    char msg[96];
    int pct;
    cz_rect_t r;                 /* logical */
} wov;

/* the SKK box of overlay.c, shown at the caret of the window that is typed in */
static struct {
    wm_win_t *w;                 /* NULL: none */
    char text[256];
    int x, y, h;                 /* the caret, in the app's coordinates */
    int size, tw;                /* of the text as last measured (logical) */
} wim;

/* the wallpaper (wallpaper.c), painted once per desktop size and theme;
 * composition copies rows from it */
static struct {
    u16 *px;                     /* w x h (the area above the taskbar); NULL: plain */
    int w, h;
    cz_color_t accent, bg;
    int theme;
    bool made;                   /* the key above is current (px may still be NULL) */
    u32 build_us;
} wpp;

static wm_win_t wins[MAX_WIN];

/* Frames (see compose()): the damage waiting for the compositor thread and
 * what the last frame changed.  wm_mx guards all of it. */
#define DMG_MAX    8
#define BAND_PX    (48 * 1024)   /* drawn and shrunk between two yields */
#define SHRINK_MIN_PX 4096        /* output pixels per core, at least (~10 us each way to hand over) */
enum { PH_BG, PH_WIN, PH_UI, PH_CURSOR, PH_OUT, PH_FLUSH, PH_SYNC, PH_FLIP, PH_N };
static struct {
    cz_rect_t r[DMG_MAX];        /* waiting (physical, whole logical pixels) */
    int n;
    cz_rect_t hist[2][DMG_MAX];  /* the last two frames, in scan-out pixels ([0] the newest):
                                  * the buffer drawn next lacks them */
    int nhist[2];
    cz_sem_t sem;
    bool thread;
    u64 start_us;                /* when the last frame was begun */
    u32 frame_us;                /* one refresh of the monitor */
    u64 boost_ms;
    /* stats */
    u32 frames, flips;
    u64 us, us_max;
    u64 ph_us[PH_N], ph_px;      /* `wm stats`: since it last ran */
    u32 ph_n;
    u64 iv_us, wait_us;          /* intervals between frames less than 0.1 s apart, waits */
    u32 iv_n;
    u32 run_max_us;              /* the longest stretch between two yields */
} fr;
static cz_mutex_t wm_mx = CZ_MUTEX_INIT(wm_mx);

/* where the threads of a closed window draw until they end */
static u16 sink_pix[APP_W * APP_H];
static cz_gfx_ctx_t sink_ctx;

/* A picture over a part of a window (cz_ui_set_over): scaled by the display's hardware as layers above the
 * desktop's, or by draw_over() where that cannot be. */
enum { OV_PIC = 1, OV_COVER, OV_CURSOR, OV_CUR_PX = 128 };
static struct {
    wm_win_t *w;                 /* NULL: none */
    cz_ui_over_t o;
    bool hw;                     /* the layers are shown, the mouse cursor is one of them */
    bool ending;                 /* the window's next present is the page without it */
    bool late;                   /* the layers go after the next frame */
    cz_rect_t at;                /* where they are */
    u32 *cur;                    /* OV_CUR_PX square */
    int cur_pitch, cur_shape;    /* drawn in it, -1: none yet */
    u32 frames, hw_frames;
} ov;

static void compose(cz_rect_t r);
static void render_locked(void);
static int index_of(const wm_win_t *w);
static void over_drop(void);
static void draw_over(const wm_win_t *w, const cz_rect_t *d);

bool wm_active(void) { return wm.active; }
bool wm_output_on(void) { return wm.active && wm.shown; }
cz_gfx_ctx_t *wm_win_gctx(wm_win_t *w) { return w ? &w->gctx : NULL; }

/* ======================================================================
 * geometry (physical pixels of the scan-out buffer)
 * ====================================================================== */
static int app_rows(const wm_win_t *w) { return w->fullscreen ? APP_H : APP_H - CZ_UI_APP_Y; }
static int app_y0(const wm_win_t *w) { return w->fullscreen ? 0 : CZ_UI_APP_Y; }

static int view_rows(const wm_win_t *w) { return w->ah - app_y0(w); }       /* of the app's screen, shown */

static int work_h(void) { return wm.H - BAR_H * wm.D; }
static int def_k(void) { return wm.lowres ? 1 : wm.D; }      /* a new window's surface scale */

static cz_rect_t client_rect(const wm_win_t *w)
{
    int b = wm.D, t = TITLE_H * wm.D;
    if (w->full)
        return (cz_rect_t){ 0, 0, wm.W, wm.H };
    if (w->maximized)                            /* no side borders: 1080p fits 6x exactly */
        return (cz_rect_t){ 0, t, wm.W, work_h() };
    return cz_rect_xywh(w->x + b, w->y + t, w->cw, w->ch);
}

static cz_rect_t frame_rect(const wm_win_t *w)
{
    int b = wm.D, t = TITLE_H * wm.D;
    if (w->full)
        return (cz_rect_t){ 0, 0, wm.W, wm.H };
    if (w->maximized)
        return (cz_rect_t){ 0, 0, wm.W, work_h() };
    return cz_rect_xywh(w->x, w->y, w->cw + 2 * b, t + w->ch + b);
}

static cz_rect_t title_rect(const wm_win_t *w)
{
    cz_rect_t f = frame_rect(w);
    f.y1 = CZ_MIN(f.y1, f.y0 + TITLE_H * wm.D);
    return f;
}

/* where the app's screen is in the client: centred */
static cz_rect_t view_rect(const wm_win_t *w)
{
    cz_rect_t c = client_rect(w);
    if (w->sizing && w->reflow)                  /* the picture stays until the app has its new size */
        return cz_rect_xywh(c.x0, c.y0, w->vw, w->vh);
    return cz_rect_xywh(c.x0 + (c.x1 - c.x0 - w->vw) / 2, c.y0 + (c.y1 - c.y0 - w->vh) / 2, w->vw, w->vh);
}

/* the smallest client: the app at 1x, the title bar's marks */
static int min_cw(void) { return (CZ_MAX(APP_W, 150 * wm.D) + wm.D - 1) / wm.D * wm.D; }
static int min_ch(void) { return (CZ_MAX(APP_H, 60 * wm.D) + wm.D - 1) / wm.D * wm.D; }

/* The logical screen for the client: 320 x app_rows, unless the app takes any
 * size.  Then as much as fits at the desktop's scale; a client too small for
 * 320 x app_rows at that scale gets smaller text instead (widgets need that much),
 * and both fill the client. */
static void want_size(const wm_win_t *w, int *aw, int *rows)
{
    *aw = APP_W;
    *rows = app_rows(w);
    if (!w->reflow)
        return;
    cz_rect_t c = client_rect(w);
    int cw = c.x1 - c.x0, ch = c.y1 - c.y0, k = def_k();
    if (cw < APP_W * k || ch < *rows * k) {
        if (cw * *rows <= ch * APP_W)
            *rows = CZ_MAX(*rows, ch * APP_W / cw);
        else
            *aw = CZ_MAX(APP_W, cw * *rows / ch);
        k = cw / *aw;
        if (k < 1 || cw - *aw * k > cw / 25)     /* fit_view: near an integer scale it is that one */
            return;
    }
    *aw = cw / k;
    *rows = ch / k;
}

/* The largest view with the app's proportions (aw x rows) that fits in the client;
 * returns the surface scale it needs.  Within 4 % above an integer scale it
 * is that one: sharp, and copied instead of shrunk. */
static int fit_view(wm_win_t *w, int aw, int rows)
{
    cz_rect_t c = client_rect(w);
    int cw = CZ_MIN(c.x1 - c.x0, aw * K_MAX), ch = CZ_MIN(c.y1 - c.y0, rows * K_MAX);
    if (cw * rows <= ch * aw) {
        w->vw = cw;
        w->vh = cw * rows / aw;
    } else {
        w->vh = ch;
        w->vw = ch * aw / rows;
    }
    int q = w->vw / aw;
    if (q >= 1 && w->vw - aw * q <= w->vw / 25) {
        w->vw = aw * q;
        w->vh = rows * q;
        return q;
    }
    return CZ_CLAMP(CZ_MAX((w->vw + aw - 1) / aw, (w->vh + rows - 1) / rows), 1, K_MAX);
}

static bool visible(const wm_win_t *w) { return w->used && !w->minimized && w->ws == wm.ws; }

/* The taskbar hides while the window in front is full screen (not while
 * the menu is open). */
static bool bar_shown(void)
{
    if (wm.menu_open)
        return true;
    for (int i = wm.n - 1; i >= 0; i--)
        if (visible(wm.order[i]))
            return !wm.order[i]->full;
    return true;
}

/* outward to whole logical desktop pixels, inside the screen */
static cz_rect_t align_d(cz_rect_t r)
{
    int d = wm.D;
    r.x0 = r.x0 / d * d;
    r.y0 = r.y0 / d * d;
    r.x1 = (r.x1 + d - 1) / d * d;
    r.y1 = (r.y1 + d - 1) / d * d;
    cz_rect_t s = { 0, 0, wm.W, wm.H };
    cz_rect_intersect(&r, &r, &s);
    return r;
}

static void clamp_pos(wm_win_t *w)
{
    int d = wm.D, fw = w->cw + 2 * d, fh = w->ch + (TITLE_H + 1) * d;
    int minv = TITLE_H * d;                       /* keep a piece of the title bar visible */
    w->x = CZ_CLAMP(w->x, -fw + 64 * d, wm.W - 64 * d);
    w->y = CZ_CLAMP(w->y, 0, CZ_MAX(0, work_h() - minv));
    if (fh <= work_h() && w->y + fh > work_h())
        w->y = CZ_MAX(0, CZ_MIN(w->y, work_h() - fh));
    w->x = w->x / d * d;
    w->y = w->y / d * d;
}

/* ======================================================================
 * small drawing helpers (desktop context bound)
 * ====================================================================== */
static cz_color_t mix(cz_color_t a, cz_color_t b, int t) { return cz_color_blend(a, b, (u8)t); }

/* An app's icon, size logical pixels: the launcher's tile + mask, else the
 * app's own 32x32 key-coloured image (nearest), else its letter. */
static void icon(int lx, int ly, int size, const cz_app_t *a, cz_color_t fallback_fg)
{
    cz_gfx_t *g = &wm.gctx.screen;
    const u8 *mask = a && UI_HAVE(cz_app_icon_mask) ? cz_app_icon_mask(a) : NULL;
    if (mask && !a->icon) {
        cz_color_t bg = UI_HAVE(cz_app_tile_color) ? cz_app_tile_color(a) : a->color;
        cz_gfx_round_rect(lx, ly, size, size, size / 4, bg, true);
        int m = size * 3 / 4, o = (size - m) / 2;
        cz_gfx_alpha_mask_scaled(lx + o, ly + o, m, m, mask, 32, 32, CZ_WHITE);
        return;
    }
    if (!a || !a->icon) {
        cz_gfx_round_rect(lx, ly, size, size, size / 4, a ? a->color : CZ_GRAY, true);
        char s[2] = { a && a->glyph ? a->glyph : '?', 0 };
        int fw = cz_gfx_vtext_width(s, CZ_VFONT_SANS_BOLD, size * 3 / 4);
        cz_gfx_vtext(lx + (size - fw) / 2, ly + (size - cz_gfx_vtext_height(CZ_VFONT_SANS_BOLD, size * 3 / 4)) / 2,
                     s, CZ_VFONT_SANS_BOLD, size * 3 / 4, fallback_fg);
        return;
    }
    int d = wm.D, px = lx * d, py = ly * d, n = size * d;
    cz_rect_t c = { g->clip.x0 * d, g->clip.y0 * d, g->clip.x1 * d, g->clip.y1 * d };
    int st = wm.pitch / 2;
    for (int y = 0; y < n; y++) {
        int yy = py + y;
        if (yy < c.y0 || yy >= c.y1)
            continue;
        const u16 *srow = a->icon + (y * 32 / n) * 32;
        u16 *o = wm.fb + yy * st;
        for (int x = 0; x < n; x++) {
            int xx = px + x;
            if (xx < c.x0 || xx >= c.x1)
                continue;
            u16 p = srow[x * 32 / n];
            if (p != 0xF81F)
                o[xx] = p;
        }
    }
}

static void wallpaper_free(void)
{
    cz_free(wpp.px);
    wpp.px = NULL;
    wpp.made = false;
}

/* Paint it for this size and theme, unless it is already (wm_mx held).
 * About 0.2 s at 1920x1052 on the device: in bands of 16 rows, yielding
 * between them.  The high-contrast theme keeps a plain background. */
static void wallpaper_build(void)
{
    const cz_theme_t *t = cz_theme();
    int w = wm.W, h = work_h(), th = cz_theme_current();
    if (wpp.made && wpp.w == w && wpp.h == h && wpp.accent == t->accent && wpp.bg == t->bg && wpp.theme == th)
        return;
    wallpaper_free();
    wpp.made = true;
    wpp.w = w;
    wpp.h = h;
    wpp.accent = t->accent;
    wpp.bg = t->bg;
    wpp.theme = th;
    if (th == CZ_THEME_CONTRAST || w <= 0 || h <= 0)
        return;
    ui_wallpaper_t wp;
    wpp.px = cz_malloc((size_t)w * h * sizeof(u16));
    if (!wpp.px || ui_wallpaper_init(&wp, w, h, t->accent, t->bg)) {
        CZ_LOGW(WM_TAG, "no memory for the wallpaper (%dx%d): plain background", w, h);
        cz_free(wpp.px);
        wpp.px = NULL;
        return;
    }
    u64 t0 = cz_time_us();
    for (int y = 0; y < h; y += 16) {
        ui_wallpaper_rows(&wp, wpp.px + (size_t)y * w, w, y, CZ_MIN(y + 16, h));
        cz_yield();
    }
    ui_wallpaper_free(&wp);
    wpp.build_us = (u32)(cz_time_us() - t0);
    CZ_LOGD(WM_TAG, "wallpaper %dx%d in %u us", w, h, (unsigned)wpp.build_us);
}

/* r: physical, whole logical pixels; the clip is r in logical pixels */
static void wallpaper(cz_rect_t r)
{
    const cz_theme_t *t = cz_theme();
    int h = wm.lh - BAR_H;
    wallpaper_build();
    cz_rect_t a;
    if (cz_rect_intersect(&a, &r, &(cz_rect_t){ 0, 0, wm.W, work_h() })) {
        if (wpp.px) {
            int st = wm.pitch / 2;
            for (int y = a.y0; y < a.y1; y++)
                memcpy(wm.fb + (size_t)y * st + a.x0, wpp.px + (size_t)y * wpp.w + a.x0,
                       (size_t)(a.x1 - a.x0) * sizeof(u16));
        } else {
            int d = wm.D;
            cz_gfx_fill_rect(a.x0 / d, a.y0 / d, (a.x1 - a.x0) / d, (a.y1 - a.y0) / d, t->bg);
        }
    }
    const char *s = "CardputerOS";
    int w = cz_gfx_vtext_width(s, CZ_VFONT_SANS_BOLD, 18);
    cz_gfx_vtext(wm.lw - w - 16, h - 34, s, CZ_VFONT_SANS_BOLD, 18, mix(t->fg, t->bg, 50));
}

static void title_buttons(int x1, int y, int h, cz_color_t c)
{
    int s = 8, cy = y + (h - s) / 2;
    int xc = x1 - 8 - s;                                   /* close */
    cz_gfx_line_w(xc, cy, xc + s - 1, cy + s - 1, 2, c);
    cz_gfx_line_w(xc + s - 1, cy, xc, cy + s - 1, 2, c);
    int xm = xc - 10 - s;                                  /* maximise */
    cz_gfx_rect(xm, cy, s, s, c);
    cz_gfx_hline(xm, cy + 1, s, c);
    int xn = xm - 10 - s;                                  /* minimise */
    cz_gfx_fill_rect(xn, cy + s - 2, s, 2, c);
}

static void draw_frame(wm_win_t *w, bool focused)
{
    const cz_theme_t *t = cz_theme();
    int d = wm.D;
    cz_rect_t f = frame_rect(w);
    int x = f.x0 / d, y = f.y0 / d, fw = (f.x1 - f.x0) / d, fh = (f.y1 - f.y0) / d;
    cz_color_t edge = focused ? t->accent : mix(t->border, t->bg, 180);
    cz_color_t bar = focused ? mix(t->accent, t->bg, 200) : t->panel;
    cz_color_t txt = focused ? CZ_WHITE : t->dim;
    cz_gfx_rect(x, y, fw, fh, edge);
    cz_gfx_fill_rect(x + 1, y + 1, fw - 2, TITLE_H - 1, bar);
    icon(x + 5, y + 3, 16, w->app, CZ_WHITE);
    cz_gfx_vtext_fit(x + 27, y + (TITLE_H - cz_gfx_vtext_height(CZ_VFONT_SANS_BOLD, 13)) / 2, w->title, fw - 27 - 70,
                     CZ_VFONT_SANS_BOLD, 13, txt);
    title_buttons(x + fw - 1, y + 1, TITLE_H - 1, txt);
}

/* ui_scaler_rect() shared with the worker cores, in strips of whole groups of 3
 * rows (the fast path keeps source rows between the rows of a group). */
typedef struct {
    const u16 *src;
    u16 *dst;
    const ui_taps_t *tx, *ty;
    int sst, dst_st, x0, y0, x1, y1, rows;
} shrink_t;

static void shrink_strip(void *arg, int i, int core)
{
    const shrink_t *s = arg;
    int y = s->y0 + i * s->rows;
    ui_scaler_rect_slot(core, s->src, s->sst, s->dst, s->dst_st, s->tx, s->ty, s->x0, y, s->x1,
                        CZ_MIN(y + s->rows, s->y1));
}

_Static_assert(UI_SCALER_SLOTS >= CZ_MAX_CORES, "a scratch slot per core");

static void shrink(const u16 *src, int sst, u16 *dst, int dst_st, const ui_taps_t *tx, const ui_taps_t *ty, int x0,
                   int y0, int x1, int y1)
{
    int h = y1 - y0, w = x1 - x0;
    if (h <= 0 || w <= 0)
        return;
    shrink_t s = { src, dst, tx, ty, sst, dst_st, x0, y0, x1, y1, h };
    int n = CZ_MIN(cz_smp_cores(), h * w / SHRINK_MIN_PX);   /* a small area is not worth the hand-over */
    if (n > 1)
        s.rows = (h + n * 3 - 1) / (n * 3) * 3;
    cz_parallel_for((h + s.rows - 1) / s.rows, shrink_strip, &s);
}

/* shrink what changed in the surface into w->view (wm_mx held), in bands
 * with a yield between them */
static void refresh_view(wm_win_t *w)
{
    cz_rect_t q = w->stale;
    w->stale = cz_rect_xywh(0, 0, 0, 0);
    if (cz_rect_empty(&q))
        return;
    int k = w->k, sst = w->aw * k, band = CZ_CLAMP(BAND_PX / (q.x1 - q.x0), 6, 512) / 3 * 3;
    const u16 *src = w->pix + (size_t)app_y0(w) * k * sst;
    for (int y = q.y0; y < q.y1; y += band) {
        shrink(src, sst, w->view, w->vw, w->tx, w->ty, q.x0, y, q.x1, CZ_MIN(y + band, q.y1));
        cz_yield();
    }
}

/* while an edge is dragged; an app that takes any size keeps its picture */
static bool stretched(const wm_win_t *w) { return w->sizing && !w->reflow; }

static void fill_px(cz_rect_t a, const cz_rect_t *clip, cz_color_t c)
{
    if (!cz_rect_intersect(&a, &a, clip))
        return;
    for (int y = a.y0; y < a.y1; y++) {
        u16 *o = wm.fb + (size_t)y * (wm.pitch / 2);
        for (int x = a.x0; x < a.x1; x++)
            o[x] = c;
    }
}

/* the window's pixels that fall into r (physical), and the bars beside them */
static void draw_client(wm_win_t *w, const cz_rect_t *r)
{
    cz_rect_t c = client_rect(w), v = view_rect(w), d;
    if (!cz_rect_intersect(&d, &c, r))
        return;
    if (v.x0 > c.x0 || v.y0 > c.y0 || v.x1 < c.x1 || v.y1 < c.y1) {
        cz_color_t bar = w->full || w->reflow ? CZ_BLACK : cz_theme()->bg;
        fill_px((cz_rect_t){ c.x0, c.y0, c.x1, v.y0 }, r, bar);
        fill_px((cz_rect_t){ c.x0, v.y1, c.x1, c.y1 }, r, bar);
        fill_px((cz_rect_t){ c.x0, v.y0, v.x0, v.y1 }, r, bar);
        fill_px((cz_rect_t){ v.x1, v.y0, c.x1, v.y1 }, r, bar);
        if (!cz_rect_intersect(&d, &v, &d))
            return;
    }
    int k = w->k, sst = w->aw * k, srows = view_rows(w) * k, dst = wm.pitch / 2, n = d.x1 - d.x0;
    const u16 *src = w->pix + (size_t)app_y0(w) * k * sst;
    u16 *o = wm.fb + (size_t)d.y0 * dst + d.x0;
    bool same = w->vw == sst && w->vh == srows;
    if (same || (w->view && !stretched(w))) {
        if (!same) {
            refresh_view(w);
            src = w->view;
            sst = w->vw;
        }
        src += (size_t)(d.y0 - v.y0) * sst + (d.x0 - v.x0);
        for (int y = d.y0; y < d.y1; y++, src += sst, o += dst)
            memcpy(o, src, (size_t)n * 2);
    } else {                                     /* while it is resized (or without memory): nearest */
        u32 step = ((u32)sst << 16) / (u32)w->vw, f0 = (u32)(d.x0 - v.x0) * step + step / 2;
        for (int y = d.y0; y < d.y1; y++, o += dst) {
            const u16 *s = src + (size_t)((y - v.y0) * srows / w->vh) * sst;
            u32 f = f0;
            for (int x = 0; x < n; x++, f += step)
                o[x] = s[f >> 16];
        }
    }
    if (w == ov.w && !ov.hw && same)
        draw_over(w, &d);
    wm.composed_px += (u64)n * (u64)(d.y1 - d.y0);
}

/* the windows of the workspace shown, bottom first: the task buttons */
static int tasks(wm_win_t **out)
{
    int n = 0;
    for (int i = 0; i < wm.n; i++)
        if (wm.order[i]->ws == wm.ws)
            out[n++] = wm.order[i];
    return n;
}

/* the pager's boxes: the work area's shape, as tall as the taskbar allows */
static void pager_layout(void)
{
    wm.pg_x0 = 82;
    wm.pg_h = BAR_H - 8;
    wm.pg_w = wm.nws > 1 ? CZ_CLAMP(wm.pg_h * wm.lw / CZ_MAX(1, wm.lh - BAR_H), 16, 48) : 0;
}

static int pager_end(void) { return wm.pg_w ? wm.pg_x0 + wm.nws * (wm.pg_w + PG_GAP) - PG_GAP : wm.pg_x0 - 8; }

/* the pager (physical), for compose() */
static cz_rect_t pager_rect(void)
{
    int d = wm.D;
    return (cz_rect_t){ wm.pg_x0 * d, work_h(), pager_end() * d, wm.H };
}

/* each workspace: its windows as small filled boxes in their stacking
 * order (the focused one in the accent), the one shown lit, its number
 * over them */
static void draw_pager(int y)
{
    const cz_theme_t *t = cz_theme();
    int by = y + (BAR_H - wm.pg_h) / 2, pw = wm.pg_w, ph = wm.pg_h;
    int wh = work_h();
    int nh = cz_gfx_vtext_height(CZ_VFONT_SANS_BOLD, 11);
    for (int i = 0; i < wm.nws; i++) {
        int bx = wm.pg_x0 + i * (pw + PG_GAP);
        bool cur = i == wm.ws;
        cz_gfx_fill_rect(bx, by, pw, ph, cur ? mix(t->accent, t->bar_bg, 90) : mix(t->panel, t->bar_bg, 110));
        cz_rect_t box = { bx + 1, by + 1, bx + pw - 1, by + ph - 1 }, keep;
        cz_gfx_get_clip(&keep);
        cz_rect_intersect(&box, &box, &keep);
        cz_gfx_set_clip(&box);
        for (int j = 0; j < wm.n; j++) {
            wm_win_t *w = wm.order[j];
            if (w->ws != i || w->minimized)
                continue;
            cz_rect_t f = frame_rect(w);
            int x0 = bx + f.x0 * pw / wm.W, x1 = bx + (f.x1 * pw + wm.W - 1) / wm.W;
            int y0 = by + f.y0 * ph / wh, y1 = by + (CZ_MIN(f.y1, wh) * ph + wh - 1) / wh;
            x1 = CZ_MAX(x1, x0 + 4);
            y1 = CZ_MAX(y1, y0 + 3);
            cz_gfx_fill_rect(x0, y0, x1 - x0, y1 - y0,
                             w == wm.focus ? t->accent : mix(t->bar_fg, t->panel, cur ? 120 : 80));
            cz_gfx_rect(x0, y0, x1 - x0, y1 - y0, t->bar_bg);
        }
        char num[4];
        snprintf(num, sizeof num, "%d", i + 1);
        int nx = bx + (pw - cz_gfx_vtext_width(num, CZ_VFONT_SANS_BOLD, 11)) / 2, ny = by + (ph - nh) / 2;
        cz_gfx_vtext(nx + 1, ny + 1, num, CZ_VFONT_SANS_BOLD, 11, t->bar_bg);    /* a shadow over the boxes */
        cz_gfx_vtext(nx, ny, num, CZ_VFONT_SANS_BOLD, 11, cur ? CZ_WHITE : t->bar_fg);
        cz_gfx_set_clip(&keep);
        cz_gfx_rect(bx, by, pw, ph, cur ? t->accent : mix(t->border, t->bar_bg, 200));
    }
}

static void draw_taskbar(void)
{
    const cz_theme_t *t = cz_theme();
    int y = wm.lh - BAR_H, th = cz_gfx_vtext_height(CZ_VFONT_SANS, 13);
    cz_gfx_fill_rect(0, y, wm.lw, BAR_H, t->bar_bg);
    cz_gfx_hline(0, y, wm.lw, mix(t->border, t->bar_bg, 160));
    /* menu button */
    cz_color_t mb = wm.menu_open ? t->accent : mix(t->accent, t->bar_bg, 120);
    cz_gfx_round_rect(4, y + 4, 70, BAR_H - 8, 5, mb, true);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            cz_gfx_fill_rect(12 + i * 5, y + 9 + j * 5, 3, 3, CZ_WHITE);
    cz_gfx_vtext(31, y + (BAR_H - th) / 2, "Apps", CZ_VFONT_SANS_BOLD, 13, CZ_WHITE);
    /* tray (right): what the LCD's status bar shows */
    int x = wm_tray(wm.lw - 10, y, BAR_H, &wm.st, wm.D, true);
    wm.tray_x = x;
    if (wm.pg_w)
        draw_pager(y);
    /* task buttons: the windows of this workspace */
    wm_win_t *tw[MAX_WIN];
    int x0 = pager_end() + 8, x1 = x - 12, n = tasks(tw);
    wm.task_bw = 0;
    if (n <= 0 || x1 - x0 < 40)
        return;
    int bw = CZ_MIN(180, (x1 - x0) / n);
    wm.task_x0 = x0;
    wm.task_bw = bw;
    for (int i = 0; i < n; i++) {
        wm_win_t *w = tw[i];
        int bx = x0 + i * bw;
        bool f = w == wm.focus;
        if (f)
            cz_gfx_round_rect(bx, y + 3, bw - 4, BAR_H - 6, 4, t->sel_bg, true);
        else
            cz_gfx_round_rect(bx, y + 3, bw - 4, BAR_H - 6, 4, mix(t->panel, t->bar_bg, 140), true);
        icon(bx + 5, y + 6, 16, w->app, CZ_WHITE);
        cz_gfx_vtext_fit(bx + 26, y + (BAR_H - th) / 2, w->title, bw - 4 - 32, CZ_VFONT_SANS, 13,
                         f ? t->sel_fg : w->minimized ? t->dim : t->bar_fg);
    }
}

static void draw_overlay(void)
{
    const cz_theme_t *t = cz_theme();
    cz_rect_t r = wov.r;
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    cz_gfx_round_rect(r.x0, r.y0, w, h, h / 2, t->border, true);
    cz_gfx_round_rect(r.x0 + 1, r.y0 + 1, w - 2, h - 2, h / 2 - 1, t->panel, true);
    int th = cz_gfx_vtext_height(CZ_VFONT_SANS, 15);
    if (!wov.osd) {
        cz_gfx_vtext_fit(r.x0 + 20, r.y0 + (h - th) / 2, wov.msg, w - 40, CZ_VFONT_SANS, 15, t->fg);
        return;
    }
    int x = cz_gfx_vtext(r.x0 + 18, r.y0 + (h - th) / 2, wov.msg, CZ_VFONT_SANS, 15, t->fg) + 14;
    int bw = r.x1 - 18 - x;
    cz_gfx_round_rect(x, r.y0 + h / 2 - 4, bw, 8, 4, mix(t->dim, t->panel, 80), true);
    if (wov.pct > 0)
        cz_gfx_round_rect(x, r.y0 + h / 2 - 4, CZ_MAX(8, bw * wov.pct / 100), 8, 4, t->accent, true);
}

void wm_overlay(const char *toast, const char *osd_label, int osd_pct)
{
    if (!wm.active)
        return;
    cz_mutex_lock(&wm_mx);
    cz_rect_t old = wov.on ? wov.r : cz_rect_xywh(0, 0, 0, 0);
    const char *m = toast ? toast : osd_label;
    wov.on = m != NULL;
    wov.osd = !toast && osd_label;
    if (wov.on) {
        strlcpy(wov.msg, m, sizeof(wov.msg));
        wov.pct = osd_pct;
        cz_gfx_ctx_t *prev = cz_gfx_ctx_bind(NULL, &wm.gctx);       /* measure at the desktop's scale */
        int w = wov.osd ? 300 : cz_gfx_vtext_width(wov.msg, CZ_VFONT_SANS, 15) + 40;
        cz_gfx_ctx_bind(NULL, prev);
        w = CZ_CLAMP(w, 120, wm.lw - 40);
        wov.r = cz_rect_xywh((wm.lw - w) / 2, wm.lh - BAR_H - 52, w, 36);
    }
    cz_rect_t r = old;
    if (wov.on)
        cz_rect_union(&r, &wov.r);
    int d = wm.D;
    if (!cz_rect_empty(&r) && wm.shown)
        compose((cz_rect_t){ r.x0 * d, r.y0 * d, r.x1 * d, r.y1 * d });
    cz_mutex_unlock(&wm_mx);
}

/* The box (logical): above the caret, below it in the first rows, and always inside the client, so that
 * whatever draws the window anew draws the box too. */
static cz_rect_t ime_rect(void)
{
    const wm_win_t *w = wim.w;
    cz_rect_t c = client_rect(w), v = view_rect(w);
    int d = wm.D, rows = view_rows(w), y0 = app_y0(w);
    int x = (v.x0 + wim.x * w->vw / w->aw) / d, top = (v.y0 + (wim.y - y0) * w->vh / rows) / d;
    int end = (v.y0 + (wim.y + wim.h - y0) * w->vh / rows + d - 1) / d;
    c = (cz_rect_t){ (c.x0 + d - 1) / d, (c.y0 + d - 1) / d, c.x1 / d, c.y1 / d };
    int bw = CZ_MIN(wim.tw + 16, c.x1 - c.x0), bh = CZ_MIN(wim.size * 3 / 2 + 4, c.y1 - c.y0);
    int y = top - 2 - bh >= c.y0 ? top - 2 - bh : end + 2;
    return cz_rect_xywh(CZ_CLAMP(x - 8, c.x0, c.x1 - bw), CZ_CLAMP(y, c.y0, c.y1 - bh), bw, bh);
}

static void draw_ime(void)
{
    const cz_theme_t *t = cz_theme();
    cz_rect_t r = ime_rect();
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    cz_gfx_fill_rect(r.x0, r.y0, w, h, t->accent);
    cz_gfx_fill_rect(r.x0 + 1, r.y0 + 1, w - 2, h - 2, t->panel);
    cz_gfx_vtext_fit(r.x0 + 8, r.y0 + (h - cz_gfx_vtext_height(CZ_VFONT_SANS, wim.size)) / 2, wim.text, w - 16,
                     CZ_VFONT_SANS, wim.size, t->fg);
}

static void damage_ime(void)
{
    if (!wim.w || !visible(wim.w) || !wm.shown)
        return;
    cz_rect_t r = ime_rect();
    int d = wm.D;
    compose((cz_rect_t){ r.x0 * d, r.y0 * d, r.x1 * d, r.y1 * d });
}

void wm_ime(const char *text, int x, int y, int height)
{
    if (!wm.active)
        return;
    cz_mutex_lock(&wm_mx);
    damage_ime();                    /* where it was */
    wim.w = text ? wm.focus : NULL;
    if (wim.w) {
        strlcpy(wim.text, text, sizeof(wim.text));
        wim.x = x;
        wim.y = y;
        wim.h = height;
        wim.size = CZ_CLAMP(14 * wim.w->vh / view_rows(wim.w) / wm.D, 14, 28);       /* as large as the window's text */
        cz_gfx_ctx_t *prev = cz_gfx_ctx_bind(NULL, &wm.gctx);
        wim.tw = cz_gfx_vtext_width(wim.text, CZ_VFONT_SANS, wim.size);
        cz_gfx_ctx_bind(NULL, prev);
        damage_ime();
    }
    cz_mutex_unlock(&wm_mx);
}

#define MENU_EXTRA 3         /* rows after the apps */
/* a row's height: less than MENU_ROW where so many apps would not fit above the taskbar */
static int menu_row(void)
{
    int fit = (wm.lh - BAR_H - 8 - 44) / (wm.menu_n + MENU_EXTRA);
    return CZ_CLAMP(fit, 16, MENU_ROW);
}

static cz_rect_t menu_rect(void)
{
    int h = 30 + wm.menu_n * menu_row() + 8 + MENU_EXTRA * menu_row() + 6;
    int y = wm.lh - BAR_H - 4 - h;
    return cz_rect_xywh(4, CZ_MAX(4, y), MENU_W, h);
}

static const char *menu_extra(int i)
{
    static const char *const s[MENU_EXTRA] = { "Full screen", "Show desktop", "Turn screen off" };
    return i == 0 && wm.focus && wm.focus->full ? "Leave full screen" : s[i];
}

static void draw_menu(void)
{
    const cz_theme_t *t = cz_theme();
    cz_rect_t r = menu_rect();
    int x = r.x0, y = r.y0, w = r.x1 - r.x0, h = r.y1 - r.y0;
    cz_gfx_round_rect(x, y, w, h, 8, t->border, true);
    cz_gfx_round_rect(x + 1, y + 1, w - 2, h - 2, 7, t->panel, true);
    cz_gfx_vtext(x + 12, y + 7, "CardputerOS", CZ_VFONT_SANS_BOLD, 14, t->accent);
    int th = cz_gfx_vtext_height(CZ_VFONT_SANS, 13);
    int ry = y + 30;
    for (int i = 0; i < wm.menu_n + MENU_EXTRA; i++) {
        if (i == wm.menu_n) {
            cz_gfx_hline(x + 10, ry + 4, w - 20, mix(t->border, t->panel, 160));
            ry += 8;
        }
        bool sel = i == wm.menu_sel;
        if (sel)
            cz_gfx_round_rect(x + 5, ry, w - 10, menu_row(), 5, t->sel_bg, true);
        cz_color_t fg = sel ? t->sel_fg : t->fg;
        if (i < wm.menu_n) {
            const cz_app_t *a = wm.menu_apps[i];
            icon(x + 10, ry + (menu_row() - 16) / 2, 16, a, CZ_WHITE);
            cz_gfx_vtext_fit(x + 34, ry + (menu_row() - th) / 2, a->title ? a->title : a->id, w - 44,
                             CZ_VFONT_SANS, 13, fg);
        } else {
            cz_gfx_vtext(x + 34, ry + (menu_row() - th) / 2, menu_extra(i - wm.menu_n), CZ_VFONT_SANS, 13,
                         i == wm.menu_n && !(wm.focus && visible(wm.focus)) ? t->dim : fg);
        }
        ry += menu_row();
    }
}

/* ======================================================================
 * mouse cursor: an arrow rasterised at the desktop scale (4x4 samples per
 * pixel), a white fill inside a black edge; drawn last by compose()
 * ====================================================================== */
static const float arrow[][2] = {
    { 0, 0 }, { 0, 16 }, { 4, 12.3f }, { 6.8f, 18.6f }, { 9.2f, 17.6f }, { 6.5f, 11.6f }, { 11.5f, 11.6f },
};
/* resizing: a double arrow around 0,0, turned for the edge */
static const float darrow[][2] = {
    { -10, 0 }, { -5, -5 }, { -5, -1.5f }, { 5, -1.5f }, { 5, -5 }, { 10, 0 }, { 5, 5 }, { 5, 1.5f },
    { -5, 1.5f }, { -5, 5 },
};

static bool in_poly(const float (*p)[2], int n, float x, float y)
{
    bool in = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        float xi = p[i][0], yi = p[i][1], xj = p[j][0], yj = p[j][1];
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi)
            in = !in;
    }
    return in;
}

static void cursor_free(void)
{
    for (int i = 0; i < CUR_N; i++) {
        cz_free(wm.cur[i].fill);
        cz_free(wm.cur[i].edge);
        wm.cur[i].fill = wm.cur[i].edge = NULL;
    }
    wm.cur_shape = CUR_ARROW;
}

static bool cursor_build(int shape)
{
    if (wm.cur[shape].fill)
        return true;
    float p[CZ_ARRAY_SIZE(darrow)][2], bw = 12, bh = 19, org = 0;
    int np = (int)CZ_ARRAY_SIZE(arrow);
    if (shape == CUR_ARROW) {
        memcpy(p, arrow, sizeof arrow);
    } else {
        np = (int)CZ_ARRAY_SIZE(darrow);
        bw = bh = 21;
        org = 10.5f;
        for (int i = 0; i < np; i++) {
            float x = darrow[i][0], y = darrow[i][1], h = 0.7071f;
            p[i][0] = org + (shape == CUR_EW ? x : shape == CUR_NS ? y : (x - y) * h);
            p[i][1] = org + (shape == CUR_EW ? y : shape == CUR_NS ? x : shape == CUR_NWSE ? (x + y) * h : -(x + y) * h);
        }
    }
    float s = (float)wm.D;
    int e = CZ_MAX(1, wm.D * 3 / 4);              /* edge width (physical) */
    int w = (int)(bw * s) + 2 * e + 2, h = (int)(bh * s) + 2 * e + 2, o = e + 1;
    u8 *fill = cz_malloc((size_t)w * h), *edge = cz_malloc((size_t)w * h);
    if (!fill || !edge) {
        cz_free(fill);
        cz_free(edge);
        return false;
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int n = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++)
                    n += in_poly((const float(*)[2])p, np, ((float)(x - o) + (sx + 0.5f) / 4) / s,
                                 ((float)(y - o) + (sy + 0.5f) / 4) / s);
            fill[y * w + x] = (u8)(n * 255 / 16);
        }
    /* the edge: the fill grown by e pixels (max over a disc) */
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            u8 m = 0;
            for (int dy = -e; dy <= e; dy++)
                for (int dx = -e; dx <= e; dx++) {
                    int xx = x + dx, yy = y + dy;
                    if (dx * dx + dy * dy > e * e + e || xx < 0 || yy < 0 || xx >= w || yy >= h)
                        continue;
                    m = CZ_MAX(m, fill[yy * w + xx]);
                }
            edge[y * w + x] = m;
        }
    wm.cur[shape].fill = fill;
    wm.cur[shape].edge = edge;
    wm.cur[shape].w = w;
    wm.cur[shape].h = h;
    wm.cur[shape].hot = o + (int)(org * s);
    return true;
}

static cz_rect_t cursor_rect(void)
{
    int i = wm.cur_shape;
    return cz_rect_xywh(wm.cx - wm.cur[i].hot, wm.cy - wm.cur[i].hot, wm.cur[i].w, wm.cur[i].h);
}

/* compose() helper: the cursor over r (physical) */
static void draw_cursor(const cz_rect_t *r)
{
    cz_rect_t c = cursor_rect(), d;
    const u8 *fill = wm.cur[wm.cur_shape].fill, *edge = wm.cur[wm.cur_shape].edge;
    int cw = wm.cur[wm.cur_shape].w;
    if (!wm.cur_on || ov.hw || !fill || !cz_rect_intersect(&d, &c, r))
        return;
    int st = wm.pitch / 2;
    for (int y = d.y0; y < d.y1; y++) {
        u16 *o = wm.fb + y * st;
        const u8 *f = fill + (y - c.y0) * cw - c.x0, *e = edge + (y - c.y0) * cw - c.x0;
        for (int x = d.x0; x < d.x1; x++) {
            if (e[x])
                o[x] = cz_color_blend(CZ_BLACK, o[x], e[x]);
            if (f[x])
                o[x] = cz_color_blend(CZ_WHITE, o[x], f[x]);
        }
    }
}

/* ======================================================================
 * composition
 * ====================================================================== */
/* Draw r (physical, whole logical pixels) into wm.fb: the wallpaper, the
 * windows from the topmost one that covers r, the taskbar, overlays, the
 * menu and the cursor.  wm_mx held, the compositor's context bound. */
static void draw_area(cz_rect_t r)
{
    u64 t0 = cz_time_us();
    int d = wm.D;
    cz_rect_t lr = { r.x0 / d, r.y0 / d, r.x1 / d, r.y1 / d };
    cz_gfx_set_target(NULL);
    cz_gfx_set_clip(&lr);
    bool bar = bar_shown();
    cz_rect_t work = { 0, 0, wm.W, bar ? work_h() : wm.H };
    /* start at the topmost window whose client covers r: nothing below shows */
    int first = 0;
    bool bg = true;
    for (int i = wm.n - 1; i >= 0; i--) {
        wm_win_t *w = wm.order[i];
        if (!visible(w))
            continue;
        cz_rect_t c = client_rect(w), u;
        cz_rect_intersect(&c, &c, &work);
        if (cz_rect_intersect(&u, &c, &r) && u.x0 == r.x0 && u.y0 == r.y0 && u.x1 == r.x1 && u.y1 == r.y1) {
            first = i;
            bg = false;
            break;
        }
    }
    if (bg)
        wallpaper(r);
    u64 t1 = cz_time_us();
    cz_rect_t wclip;
    cz_rect_intersect(&wclip, &lr, &(cz_rect_t){ 0, 0, wm.lw, bar ? wm.lh - BAR_H : wm.lh });
    cz_gfx_set_clip(&wclip);
    cz_rect_t pr = { wclip.x0 * d, wclip.y0 * d, wclip.x1 * d, wclip.y1 * d };
    for (int i = first; i < wm.n; i++) {
        wm_win_t *w = wm.order[i];
        if (!visible(w))
            continue;
        cz_rect_t f = frame_rect(w), c = client_rect(w), u;
        if (!cz_rect_intersect(&u, &f, &pr))
            continue;
        if (!(pr.x0 >= c.x0 && pr.y0 >= c.y0 && pr.x1 <= c.x1 && pr.y1 <= c.y1))
            draw_frame(w, w == wm.focus);
        draw_client(w, &pr);
        if (w == wim.w)
            draw_ime();
    }
    u64 t2 = cz_time_us();
    cz_gfx_set_clip(&lr);
    if (bar && lr.y1 > wm.lh - BAR_H)
        draw_taskbar();
    cz_rect_t u;
    if (wov.on && cz_rect_intersect(&u, &wov.r, &lr))
        draw_overlay();
    if (wm.menu_open) {
        cz_rect_t m = menu_rect();
        if (cz_rect_intersect(&u, &m, &lr))
            draw_menu();
    }
    u64 t3 = cz_time_us();
    draw_cursor(&r);
    wm.gctx.screen.dirty = cz_rect_xywh(0, 0, 0, 0);
    fr.ph_us[PH_BG] += t1 - t0;
    fr.ph_us[PH_WIN] += t2 - t1;
    fr.ph_us[PH_UI] += t3 - t2;
    fr.ph_us[PH_CURSOR] += cz_time_us() - t3;
}

/* r (physical) -> the scan-out pixels it changes */
static cz_rect_t out_rect(cz_rect_t r)
{
    if (!wm.frac)
        return r;
    cz_rect_t o;
    ui_scaler_span(wm.W, wm.out_w, r.x0, r.x1, &o.x0, &o.x1);
    ui_scaler_span(wm.H, wm.out_h, r.y0, r.y1, &o.y0, &o.y1);
    return o;
}

static bool covered(const cz_rect_t *q, const cz_rect_t *rs, int n)
{
    for (int i = 0; i < n; i++)
        if (q->x0 >= rs[i].x0 && q->y0 >= rs[i].y0 && q->x1 <= rs[i].x1 && q->y1 <= rs[i].y1)
            return true;
    return false;
}

/* r of wm.fb, then o (its scan-out pixels) of ob: in bands of rows, with a
 * yield after each, so that a large area does not hold up the USB polls of
 * the mouse.  A fractional scale shrinks each output row once, when every
 * source row it reads is drawn. */
static void render_rect(cz_rect_t r, cz_rect_t o, u16 *ob)
{
    int d = wm.D, w = CZ_MAX(r.x1 - r.x0, 1);
    int band = CZ_CLAMP(BAND_PX / w, 8, 512) / d * d;
    if (band < d)
        band = d;
    int oy = o.y0;
    for (int y = r.y0; y < r.y1; y += band) {
        int y1 = CZ_MIN(y + band, r.y1);
        u64 tb = cz_time_us();
        draw_area((cz_rect_t){ r.x0, y, r.x1, y1 });
        u64 t0 = cz_time_us(), t1 = t0;
        if (wm.frac) {
            int oe = o.y1;
            if (y1 < r.y1) {
                oe = oy;
                while (oe < o.y1 && (int)wm.ty[oe].s0 + (int)wm.ty[oe].n <= y1)
                    oe++;
            }
            if (oe > oy) {
                shrink(wm.fb, wm.pitch / 2, ob, wm.out_pitch / 2, wm.tx, wm.ty, o.x0, oy, o.x1, oe);
                t1 = cz_time_us();
                cz_hdmi_flush(ob, wm.out_pitch, oy, oe);
                oy = oe;
            }
        } else {
            cz_hdmi_flush(ob, wm.out_pitch, y, y1);
        }
        u64 te = cz_time_us();
        fr.ph_us[PH_OUT] += t1 - t0;
        fr.ph_us[PH_FLUSH] += te - t1;
        if (te - tb > fr.run_max_us)
            fr.run_max_us = (u32)(te - tb);
        cz_yield();
    }
}

/* the shown scan-out buffer as layer 0 */
static int show_front(void)
{
    cz_hdmi_layer_t l = { .pixels = wm.outb[wm.front], .width = wm.out_w, .height = wm.out_h,
                          .pitch = wm.out_pitch, .format = CZ_HDMI_RGB565, .dst_w = wm.mode_w,
                          .dst_h = wm.mode_h, .alpha = 255 };
    return cz_hdmi_set_layer(0, &l);
}

/* ---- a picture over a window ---- */
static cz_rect_t over_rect(void)
{
    cz_rect_t v = view_rect(ov.w);
    return cz_rect_xywh(v.x0 + ov.o.x, v.y0 + ov.o.y - app_y0(ov.w) * ov.w->k, ov.o.dw, ov.o.dh);
}

static bool over_fits(const wm_win_t *w)         /* the window is shown pixel by pixel */
{
    return w->pix && w->vw == w->aw * w->k && w->vh == view_rows(w) * w->k;
}

/* The part d (physical) of the window, by the CPU: the picture on what is there, the cover on that. */
static void draw_over(const wm_win_t *w, const cz_rect_t *d)
{
    cz_rect_t at = over_rect(), r;
    (void)w;
    if (!cz_rect_intersect(&r, &at, d))
        return;
    const cz_ui_over_t *o = &ov.o;
    const u32 step = ((u32)o->w << 16) / (u32)o->dw;
    for (int y = r.y0; y < r.y1; y++) {
        u16 *to = wm.fb + (size_t)y * (size_t)(wm.pitch / 2) + r.x0;
        const u8 *row = (const u8 *)o->px + o->skip + (size_t)((y - at.y0) * o->h / o->dh) * (size_t)o->pitch;
        const u32 *c = o->cover ? (const u32 *)((const u8 *)o->cover + (size_t)(y - at.y0) * (size_t)o->cover_pitch) + (r.x0 - at.x0) : NULL;
        u32 f = (u32)(r.x0 - at.x0) * step + step / 2;
        for (int x = r.x0; x < r.x1; x++, f += step, to++) {
            const u32 over[2] = { o->alpha ? ((const u32 *)row)[f >> 16] : 0, c ? *c++ : 0 };
            if (!o->alpha)
                *to = ((const u16 *)row)[f >> 16];
            for (int i = o->alpha ? 0 : 1; i < 2; i++) {
                u32 p = over[i], k = 255 - (p >> 24);
                if (k == 255)
                    continue;
                u32 rr = (p >> 16 & 255) + (((*to >> 11) * 527 + 23) >> 6) * k / 255;
                u32 g = (p >> 8 & 255) + (((*to >> 5 & 63) * 259 + 33) >> 6) * k / 255;
                u32 b = (p & 255) + (((*to & 31) * 527 + 23) >> 6) * k / 255;
                *to = CZ_RGB(CZ_MIN(rr, 255u), CZ_MIN(g, 255u), CZ_MIN(b, 255u));
            }
        }
    }
}

/* Can the layers show it?  They are above all of the desktop, so nothing else may be there. */
static bool over_hw(void)
{
    wm_win_t *w = ov.w;
    if (!w || !visible(w) || !wm.shown || wm.frac || wm.lowres || wm.menu_open || w->sizing || !over_fits(w))
        return false;
    cz_rect_t at = over_rect(), u, all = { 0, 0, wm.W, bar_shown() ? work_h() : wm.H };
    if (at.x0 < all.x0 || at.y0 < all.y0 || at.x1 > all.x1 || at.y1 > all.y1)
        return false;
    cz_rect_t m = { wov.r.x0 * wm.D, wov.r.y0 * wm.D, wov.r.x1 * wm.D, wov.r.y1 * wm.D };
    if (wov.on && cz_rect_intersect(&u, &m, &at))
        return false;
    for (int i = index_of(w) + 1; i < wm.n; i++) {
        cz_rect_t f = frame_rect(wm.order[i]);
        if (visible(wm.order[i]) && cz_rect_intersect(&u, &f, &at))
            return false;
    }
    cz_hdmi_info_t hi;
    cz_hdmi_info(&hi);
    if (strcmp(hi.method, "plane"))
        return false;
    if (!ov.cur) {
        ov.cur = cz_hdmi_alloc(OV_CUR_PX, OV_CUR_PX, CZ_HDMI_ARGB8888, &ov.cur_pitch);
        ov.cur_shape = -1;
    }
    return ov.cur != NULL;
}

static void over_picture(void)
{
    const cz_ui_over_t *o = &ov.o;
    cz_hdmi_layer_t l = { .pixels = (u8 *)(uintptr_t)o->px + o->skip, .width = o->w, .height = o->h, .pitch = o->pitch,
                          .format = o->alpha ? CZ_HDMI_ARGB8888 : CZ_HDMI_RGB565, .dst_x = ov.at.x0, .dst_y = ov.at.y0,
                          .dst_w = o->dw, .dst_h = o->dh, .layer = OV_PIC, .alpha = 255 };
    cz_hdmi_set_layer(OV_PIC, &l);
}

static void over_cursor(void)
{
    const int i = wm.cur_shape, w = wm.cur[i].w, h = wm.cur[i].h;
    cz_rect_t c = cursor_rect(), r, all = { 0, 0, wm.W, wm.H };
    if (!wm.cur_on || !wm.cur[i].fill || w > OV_CUR_PX || h > OV_CUR_PX || !cz_rect_intersect(&r, &c, &all)) {
        cz_hdmi_set_layer(OV_CURSOR, NULL);
        return;
    }
    if (ov.cur_shape != i) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {        /* white on black, multiplied with alpha */
                u32 f = wm.cur[i].fill[y * w + x], e = wm.cur[i].edge[y * w + x], a = 255 - (255 - e) * (255 - f) / 255;
                ov.cur[(size_t)y * (size_t)ov.cur_pitch / 4 + (size_t)x] = a << 24 | f << 16 | f << 8 | f;
            }
        cz_hdmi_flush(ov.cur, ov.cur_pitch, 0, h);
        ov.cur_shape = i;
    }
    cz_hdmi_layer_t l = { .pixels = (u8 *)ov.cur + (size_t)(r.y0 - c.y0) * (size_t)ov.cur_pitch + (size_t)(r.x0 - c.x0) * 4,
                          .width = r.x1 - r.x0, .height = r.y1 - r.y0, .pitch = ov.cur_pitch, .format = CZ_HDMI_ARGB8888,
                          .dst_x = r.x0, .dst_y = r.y0, .layer = OV_CURSOR, .alpha = 255 };
    cz_hdmi_set_layer(OV_CURSOR, &l);
}

static void over_layers(bool on)
{
    ov.hw = on;
    ov.late = false;
    if (!on) {
        for (int n = OV_PIC; n <= OV_CURSOR; n++)
            cz_hdmi_set_layer(n, NULL);
        return;
    }
    ov.at = over_rect();
    over_picture();
    cz_hdmi_layer_t l = { .pixels = (void *)(uintptr_t)ov.o.cover, .width = ov.o.dw, .height = ov.o.dh, .pitch = ov.o.cover_pitch,
                          .format = CZ_HDMI_ARGB8888, .dst_x = ov.at.x0, .dst_y = ov.at.y0, .layer = OV_COVER, .alpha = 255 };
    cz_hdmi_set_layer(OV_COVER, ov.o.cover ? &l : NULL);
    over_cursor();
}

/* Before a frame: something may be in front of the picture now, or not any more.  True: the layers go after it,
 * when the desktop has the picture itself. */
static bool over_look(void)
{
    if (!ov.w || !wm.active || !wm.shown)
        return false;
    const bool hw = over_hw();
    cz_rect_t at = over_rect();
    if (hw && (!ov.hw || memcmp(&at, &ov.at, sizeof at))) {
        over_layers(true);
        if (wm.cur_on)
            compose(cursor_rect());
    } else if (!hw && ov.hw) {
        ov.hw = false;
        compose(at);
        if (wm.cur_on)
            compose(cursor_rect());
        return true;
    }
    return false;
}

static void over_drop(void)
{
    if (!ov.w) {
        if (ov.late)
            over_layers(false);
        return;
    }
    const bool hw = ov.hw;
    ov.ending = false;
    cz_rect_t at = ov.w->used && ov.w->pix ? over_rect() : (cz_rect_t){ 0, 0, wm.W, wm.H };
    ov.w = NULL;
    if (hw) {
        over_layers(false);
        if (wm.cur_on)
            compose(cursor_rect());
    }
    if (wm.shown)
        compose(at);
}

bool wm_win_over_ready(wm_win_t *w) { return w && w->used && wm.active && wm.shown && visible(w) && over_fits(w); }

void wm_win_over_last(wm_win_t *w)
{
    cz_mutex_lock(&wm_mx);
    if (w && w == ov.w)
        ov.ending = true;
    cz_mutex_unlock(&wm_mx);
}

bool wm_win_set_over(wm_win_t *w, const cz_ui_over_t *o)
{
    if (!w || !w->used)
        return false;
    cz_mutex_lock(&wm_mx);
    if (!o && ov.late)
        render_locked();                         /* the frame that they wait for */
    if (o || w == ov.w || ov.late)
        over_drop();
    bool ok = o && wm_win_over_ready(w) && o->w > 0 && o->h > 0 && o->dw > 0 && o->dh > 0 && o->x >= 0 && o->x + o->dw <= w->aw * w->k &&
              o->y >= app_y0(w) * w->k && o->y + o->dh <= w->ah * w->k;
    if (ok) {
        ov.w = w;
        ov.o = *o;
        if (o->cover)
            cz_hdmi_flush(o->cover, o->cover_pitch, 0, o->dh);
        cz_hdmi_flush((const u8 *)o->px + o->skip, o->pitch, 0, o->h);
        compose(over_rect());                    /* over_look() does the rest */
    }
    cz_mutex_unlock(&wm_mx);
    return ok;
}

bool wm_win_over_frame(wm_win_t *w, const void *px)
{
    if (!w)
        return false;
    cz_mutex_lock(&wm_mx);
    bool ok = w == ov.w && wm.active && wm.shown;
    if (ok) {
        ov.o.px = px;
        cz_hdmi_flush((const u8 *)px + ov.o.skip, ov.o.pitch, 0, ov.o.h);
        ov.frames++;
        if (ov.hw) {
            ov.hw_frames++;
            over_picture();
        } else if (visible(w))
            compose(over_rect());
    }
    cz_mutex_unlock(&wm_mx);
    return ok;
}

/* The buffer the next frame goes into. */
static int back_buf(void) { return wm.nbuf > 1 ? (wm.front + 1) % wm.nbuf : wm.front; }

/* One frame: everything damaged since the last one.  With several buffers
 * it is drawn into one that is not shown (first bringing it up to date with
 * what the frames since it was last drawn changed), which then replaces the
 * shown one: the monitor never sees a half-drawn frame.  wm_mx held (also
 * across the yields: whoever changes the desktop waits for the frame). */
static void render_locked(void)
{
    const bool late = over_look() || ov.late;
    if (!fr.n)
        return;
    if (!wm.active || !wm.fb || !wm.shown || !wm.outb[0]) {
        fr.n = 0;                        /* wm_power(true) repaints everything */
        return;
    }
    u64 t0 = cz_time_us();
    cz_rect_t rs[DMG_MAX], os[DMG_MAX];
    int n = fr.n;
    memcpy(rs, fr.r, sizeof(rs[0]) * (size_t)n);
    fr.n = 0;
    for (int i = 0; i < n; i++)
        os[i] = out_rect(rs[i]);
    int back = back_buf();
    u16 *ob = wm.outb[back];
    if (fr.start_us && t0 - fr.start_us < 100000) {
        fr.iv_us += t0 - fr.start_us;
        fr.iv_n++;
    }
    fr.start_us = t0;
    for (int h = 0; h < wm.nbuf - 1 && h < 2; h++) {
        const u16 *of = wm.outb[wm.front];
        int st = wm.out_pitch / 2;
        for (int p = 0; p < fr.nhist[h]; p++) {
            cz_rect_t q = fr.hist[h][p];
            if (covered(&q, os, n))
                continue;
            for (int y = q.y0; y < q.y1; y++)
                memcpy(ob + (size_t)y * st + q.x0, of + (size_t)y * st + q.x0, (size_t)(q.x1 - q.x0) * 2);
            cz_hdmi_flush(ob, wm.out_pitch, q.y0, q.y1);
        }
    }
    if (!wm.frac) {
        wm.fb = ob;                      /* drawn straight into the scan-out buffer */
        wm.gctx.screen.fb = ob;
    }
    u64 t1 = cz_time_us();
    fr.ph_us[PH_SYNC] += t1 - t0;
    cz_gfx_ctx_t *prev = cz_gfx_ctx_bind(NULL, &wm.gctx);
    for (int i = 0; i < n; i++) {
        render_rect(rs[i], os[i], ob);
        fr.ph_px += (u64)(os[i].x1 - os[i].x0) * (u64)(os[i].y1 - os[i].y0);
    }
    cz_gfx_ctx_bind(NULL, prev);
    u64 t2 = cz_time_us();
    if (wm.nbuf > 1) {
        wm.rel_us[wm.front] = t2;
        wm.front = back;
        show_front();
        fr.flips++;
    }
    if (late)
        over_layers(false);
    u64 now = cz_time_us();
    fr.ph_us[PH_FLIP] += now - t2;
    memcpy(fr.hist[1], fr.hist[0], sizeof fr.hist[0]);
    fr.nhist[1] = fr.nhist[0];
    memcpy(fr.hist[0], os, sizeof(os[0]) * (size_t)n);
    fr.nhist[0] = n;
    fr.frames++;
    fr.ph_n++;
    u64 us = now - t0;
    fr.us += us;
    if (us > fr.us_max)
        fr.us_max = us;
    /* frames that take a while (dragging a window): the CPU at full speed
     * for a moment, not only after the governor's next sample */
    if (us > 3000 && UI_HAVE(cz_pm_request_boost) && now / 1000 >= fr.boost_ms) {
        cz_pm_request_boost(300);
        fr.boost_ms = now / 1000 + 100;
    }
}

/* The compositor thread: a frame at most once per refresh, as soon as there
 * is damage; nothing runs while nothing changes.  A buffer is drawn into
 * again a refresh after it stopped being shown (the planes take a new
 * buffer at the next vertical blank).  Normal priority, so that the USB
 * host's worker (the mouse) runs between its bands. */
static void compositor_thread(void *arg)
{
    for (;;) {
        cz_sem_wait(&fr.sem, -1);
        u64 ready = fr.start_us + fr.frame_us;
        if (wm.nbuf > 1)
            ready = CZ_MAX(ready, wm.rel_us[back_buf()] + fr.frame_us);
        u64 now = cz_time_us();
        if (now < ready) {
            cz_sleep_us(ready - now);
            fr.wait_us += ready - now;
        }
        while (cz_sem_wait(&fr.sem, 0) == 0) {}
        cz_mutex_lock(&wm_mx);
        render_locked();
        cz_mutex_unlock(&wm_mx);
    }
}

/* Mark r (physical) to be redrawn by the next frame; wm_mx held.  Overlapping
 * areas merge; with too many the two that grow least when merged do. */
static void compose(cz_rect_t r)
{
    if (!wm.active || !wm.fb)
        return;
    r = align_d(r);
    if (cz_rect_empty(&r))
        return;
    for (int i = 0; i < fr.n; i++) {
        const cz_rect_t *q = &fr.r[i];
        if (q->x0 <= r.x1 && r.x0 <= q->x1 && q->y0 <= r.y1 && r.y0 <= q->y1) {   /* overlap or touch */
            cz_rect_union(&r, &fr.r[i]);
            fr.r[i] = fr.r[--fr.n];
            i = -1;                      /* the larger area may touch others now */
        }
    }
    if (fr.n == DMG_MAX) {
        long best = -1;
        int bi = 0;
        for (int i = 0; i < fr.n; i++) {
            cz_rect_t u = fr.r[i];
            cz_rect_union(&u, &r);
            long grow = (long)(u.x1 - u.x0) * (u.y1 - u.y0) - (long)(fr.r[i].x1 - fr.r[i].x0) * (fr.r[i].y1 - fr.r[i].y0);
            if (best < 0 || grow < best) {
                best = grow;
                bi = i;
            }
        }
        cz_rect_union(&r, &fr.r[bi]);
        fr.r[bi] = fr.r[--fr.n];
    }
    fr.r[fr.n++] = r;
    if (fr.thread)
        cz_sem_post(&fr.sem);
}

static void damage_win(wm_win_t *w)
{
    if (w->ws == wm.ws)
        compose(frame_rect(w));
}
static void damage_bar(void) { compose(cz_rect_xywh(0, work_h(), wm.W, wm.H - work_h())); }
/* a window moved or changed size: its miniature too */
static void damage_pager(void)
{
    if (wm.pg_w)
        compose(pager_rect());
}

/* ======================================================================
 * the app side: present hook, LCD mirror
 * ====================================================================== */
static void mirror(wm_win_t *w, const cz_rect_t *r)
{
    if (!wm.lcd_mirror)
        return;
    cz_gfx_ctx_t *lcd = cz_gfx_ctx_default();
    cz_gfx_t *scr = &lcd->screen;
    cz_rect_t keep = scr->clip;
    scr->clip = lcd->limit;
    /* the 1x shadow; without one, the window's pixels averaged down */
    cz_rect_t part = cz_rect_xywh(w->lx, w->ly, APP_W, APP_H);
    if (cz_rect_intersect(&part, &part, r))
        cz_gfx_copy(scr, part.x0 - w->lx, part.y0 - w->ly, w->lcd_pix ? &w->lcd.screen : &w->gctx.screen, &part);
    scr->clip = keep;
    cz_gfx_ctx_t *prev = cz_gfx_ctx_bind(NULL, lcd);
    cz_gfx_present();
    cz_gfx_ctx_bind(NULL, prev);
}

static void win_present(cz_gfx_ctx_t *c, const cz_rect_t *dirty)
{
    wm_win_t *w = c->user;
    cz_mutex_lock(&wm_mx);
    bool alive = w->used && &w->gctx == c;
    cz_rect_t lr = cz_rect_xywh(0, 0, 0, 0);
    if (alive && w->lcd_pix) {               /* the shadow's damage, for the mirror */
        lr = w->lcd.screen.dirty;
        w->lcd.screen.dirty = cz_rect_xywh(0, 0, 0, 0);
    }
    if (alive && w == ov.w && ov.ending && !cz_rect_empty(dirty)) {
        cz_rect_t at = over_rect();
        ov.w = NULL;
        ov.ending = false;
        ov.late = ov.hw;
        ov.hw = false;                       /* the desktop has the cursor again */
        if (wm.shown) {
            compose(at);
            if (wm.cur_on)
                compose(cursor_rect());
        } else if (ov.late)
            over_layers(false);
    }
    if (alive && !cz_rect_empty(dirty)) {
        int k = w->k, y0 = app_y0(w), rows = view_rows(w);
        cz_rect_t v = view_rect(w), r;
        ui_scaler_span(w->aw * k, w->vw, dirty->x0 * k, dirty->x1 * k, &r.x0, &r.x1);
        ui_scaler_span(rows * k, w->vh, CZ_MAX(dirty->y0 - y0, 0) * k, CZ_MAX(dirty->y1 - y0, 0) * k, &r.y0, &r.y1);
        if (!cz_rect_empty(&r)) {
            if (w->view && !stretched(w))
                cz_rect_union(&w->stale, &r);    /* shrunk when it is composed */
            if (wm.shown && visible(w))
                compose((cz_rect_t){ v.x0 + r.x0, v.y0 + r.y0, v.x0 + r.x1, v.y0 + r.y1 });
        }
    }
    bool focused = alive && w == wm.focus;
    if (!w->lcd_pix)
        lr = *dirty;
    cz_mutex_unlock(&wm_mx);
    if (focused && !cz_rect_empty(&lr))
        mirror(w, &lr);
}

static void sink_present(cz_gfx_ctx_t *c, const cz_rect_t *r) {}      /* also of an LCD panel: wm_win_lcd_panel_done() shows it */

/* ======================================================================
 * windows
 * ====================================================================== */
static int index_of(const wm_win_t *w)
{
    for (int i = 0; i < wm.n; i++)
        if (wm.order[i] == w)
            return i;
    return -1;
}

static void unlink_win(wm_win_t *w)
{
    int i = index_of(w);
    if (i < 0)
        return;
    memmove(&wm.order[i], &wm.order[i + 1], (size_t)(wm.n - i - 1) * sizeof(wm.order[0]));
    wm.n--;
}

static cz_rect_t app_limit(const wm_win_t *w)
{
    return (cz_rect_t){ 0, app_y0(w), w->aw, w->ah };
}

static void shadow_attach(wm_win_t *w);
static void shadow_detach(wm_win_t *w);

/* (re)point the window's context at a new surface of aw x ah logical pixels,
 * keeping the app's state; it shows the old picture (nearest, from the top
 * left corner) until the app has redrawn */
static bool set_surface(wm_win_t *w, int k, int aw, int ah)
{
    int st = aw * k, ok = w->k, ow = w->aw * ok, oh = w->ah * ok;
    u16 *p = cz_malloc((size_t)st * ah * k * 2);
    if (!p)
        return false;
    if (w == ov.w)
        over_drop();
    cz_color_t bg = w->reflow ? CZ_BLACK : cz_theme()->bg;
    for (int y = 0, last = -1; y < ah * k; y++) {
        int sy = w->pix ? y * ok / k : 0;
        u16 *o = p + (size_t)y * st;
        if (sy == last) {
            memcpy(o, o - st, (size_t)st * 2);
            continue;
        }
        int x = 0;
        if (w->pix && sy < oh) {
            const u16 *s = w->pix + (size_t)sy * ow;
            for (int sx; x < st && (sx = x * ok / k) < ow; x++)
                o[x] = s[sx];
        }
        for (; x < st; x++)
            o[x] = bg;
        last = sy;
    }
    bool size = aw != w->aw || ah != w->ah;
    w->aw = aw;
    w->ah = ah;
    cz_gfx_ctx_t *c = &w->gctx;
    if (!w->pix) {
        cz_gfx_ctx_init(c, p, aw, ah, k, win_present, w);
    } else {
        cz_gfx_t *tg = c->tgt == &c->screen ? NULL : c->tgt;
        cz_rect_t clip = c->screen.clip;
        cz_gfx_surface_init_scaled(&c->screen, p, aw, ah, k);
        if (!size)
            c->screen.clip = clip;
        c->tgt = tg ? tg : &c->screen;
        cz_free(w->pix);
    }
    c->limit = app_limit(w);
    cz_rect_intersect(&c->screen.clip, &c->screen.clip, &c->limit);
    w->pix = p;
    w->k = k;
    if (size && w->lcd_pix && !w->panel) {
        shadow_detach(w);
        shadow_attach(w);
    }
    return true;
}

static void view_free(wm_win_t *w)
{
    cz_free(w->view);
    cz_free(w->tx);
    cz_free(w->ty);
    w->view = NULL;
    w->tx = w->ty = NULL;
}

/* After any change of the client's size (wm_mx held): the view, a surface
 * at the scale it needs and the buffer it is shrunk into.  Without memory
 * the surface it has is stretched.  true: a new surface, the app must
 * redraw (ui_wm_redraw, without wm_mx). */
static bool layout(wm_win_t *w)
{
    view_free(w);
    w->sizing = false;
    int aw, rows, y0 = app_y0(w);
    want_size(w, &aw, &rows);
    int k = fit_view(w, aw, rows);
    bool fresh = (k != w->k || aw != w->aw || rows + y0 != w->ah) && set_surface(w, k, aw, rows + y0);
    if (!w->pix)
        return false;
    if (w->aw != aw || w->ah != rows + y0) {     /* no memory: the screen it has */
        aw = w->aw;
        rows = view_rows(w);
        fit_view(w, aw, rows);
    }
    w->lx = w->panel ? 0 : CZ_CLAMP(w->lx, 0, w->aw - APP_W);
    w->ly = w->panel ? 0 : CZ_CLAMP(w->ly, 0, w->ah - APP_H);
    k = w->k;
    if (w->vw == aw * k && w->vh == rows * k)
        return fresh;
    w->view = cz_malloc((size_t)w->vw * w->vh * 2);
    w->tx = cz_malloc((size_t)w->vw * sizeof(ui_taps_t));
    w->ty = cz_malloc((size_t)w->vh * sizeof(ui_taps_t));
    if (!w->view || !w->tx || !w->ty || ui_scaler_taps(w->tx, w->vw, aw * k) ||
        ui_scaler_taps(w->ty, w->vh, rows * k)) {
        CZ_LOGW(WM_TAG, "%s: %dx%d stretched from %dx", w->app ? w->app->id : "?", w->vw, w->vh, k);
        view_free(w);
    }
    w->stale = cz_rect_xywh(0, 0, w->vw, w->vh);
    return fresh;
}

/* The window's 1x shadow (wm.lcd=1); its app is asked to redraw by the
 * caller.  Without memory the mirror averages the window down instead. */
static void shadow_attach(wm_win_t *w)
{
    if (w->lcd_pix || !wm.lcd_mirror)
        return;
    int sw = w->panel ? APP_W : w->aw, sh = w->panel ? APP_H : w->ah;
    u16 *p = cz_malloc((size_t)sw * sh * 2);
    if (!p) {
        CZ_LOGW(WM_TAG, "no memory for the LCD copy of %s", w->app ? w->app->id : "?");
        return;
    }
    const cz_theme_t *t = cz_theme();
    for (int i = 0; i < sw * sh; i++)
        p[i] = t->bg;
    cz_gfx_ctx_init(&w->lcd, p, sw, sh, 1, w->panel ? sink_present : NULL, NULL);
    w->lcd_pix = p;
    if (!w->panel)
        cz_gfx_ctx_set_shadow(&w->gctx, &w->lcd);
}

static void shadow_detach(wm_win_t *w)
{
    cz_gfx_ctx_set_shadow(&w->gctx, NULL);
    cz_free(w->lcd_pix);
    w->lcd_pix = NULL;
}

wm_win_t *wm_win_create(void *owner, const cz_app_t *app, bool fullscreen)
{
    if (!wm.active)
        return NULL;
    cz_mutex_lock(&wm_mx);
    wm_win_t *w = NULL;
    for (int i = 0; i < MAX_WIN; i++)
        if (!wins[i].used) {
            w = &wins[i];
            break;
        }
    if (!w) {
        cz_mutex_unlock(&wm_mx);
        CZ_LOGW(WM_TAG, "no free window for %s", app ? app->id : "?");
        return NULL;
    }
    memset(w, 0, sizeof(*w));
    w->owner = owner;
    w->app = app;
    w->fullscreen = fullscreen;
    strlcpy(w->title, app && app->title ? app->title : app ? app->id : "", sizeof(w->title));
    w->cw = APP_W * def_k();
    w->ch = app_rows(w) * def_k();
    layout(w);
    if (!w->pix) {
        cz_mutex_unlock(&wm_mx);
        CZ_LOGW(WM_TAG, "no memory for the window of %s", app ? app->id : "?");
        return NULL;
    }
    shadow_attach(w);
    w->used = true;
    w->ws = wm.ws;
    /* cascade from the upper left third */
    wm_win_t *tw[MAX_WIN];
    cz_rect_t f = frame_rect(w);
    int fw = f.x1 - f.x0, fh = f.y1 - f.y0, step = 28 * wm.D, slot = tasks(tw) % 6;
    w->x = CZ_MAX(0, (wm.W - fw) / 4) + slot * step;
    w->y = CZ_MAX(0, (work_h() - fh) / 5) + slot * step;
    clamp_pos(w);
    wm.order[wm.n++] = w;
    damage_pager();
    cz_mutex_unlock(&wm_mx);
    return w;
}

void wm_win_destroy(wm_win_t *w)
{
    if (!w || !w->used)
        return;
    cz_mutex_lock(&wm_mx);
    cz_rect_t f = frame_rect(w);
    if (ov.w == w)
        over_drop();
    unlink_win(w);
    if (wm.focus == w)
        wm.focus = NULL;
    if (wm.capture == w)
        wm.capture = NULL;
    if (wm.press.w == w)
        wm.press.kind = HIT_NONE;
    if (wm.title_w == w)
        wm.title_w = NULL;
    if (wm.rs.w == w)
        wm.rs.w = NULL;
    if (wim.w == w)
        wim.w = NULL;
    w->used = false;
    view_free(w);
    cz_gfx_ctx_rebind_all(&w->gctx, &sink_ctx);   /* helpers of a closed app */
    shadow_detach(w);
    u16 *p = w->pix;
    w->pix = NULL;
    w->gctx.present = NULL;
    if (w->ws == wm.ws)
        compose(f);
    damage_bar();
    cz_mutex_unlock(&wm_mx);
    cz_free(p);
}

void wm_win_set_title(wm_win_t *w, const char *title)
{
    if (!w || !w->used)
        return;
    cz_mutex_lock(&wm_mx);
    if (strcmp(w->title, title ? title : "") && w->ws == wm.ws) {
        strlcpy(w->title, title ? title : "", sizeof(w->title));
        compose(title_rect(w));
        damage_bar();
    } else {
        strlcpy(w->title, title ? title : "", sizeof(w->title));
    }
    cz_mutex_unlock(&wm_mx);
}

void wm_win_set_fullscreen(wm_win_t *w, bool fs)
{
    if (!w || !w->used || w->fullscreen == fs)
        return;
    cz_mutex_lock(&wm_mx);
    cz_rect_t before = frame_rect(w);
    int d = wm.D;
    bool fits = w->ch == w->cw * app_rows(w) / APP_W / d * d;    /* the app's proportions: keep them */
    w->fullscreen = fs;
    if (fits)
        w->ch = w->cw * app_rows(w) / APP_W / d * d;
    w->gctx.limit = app_limit(w);
    w->gctx.screen.clip = w->gctx.limit;
    bool fresh = layout(w);
    clamp_pos(w);
    cz_rect_t after = frame_rect(w);
    cz_rect_union(&after, &before);
    if (w->ws == wm.ws)
        compose(after);
    damage_pager();
    cz_mutex_unlock(&wm_mx);
    if (fresh)
        ui_wm_redraw(w->owner);
}

static void lcd_full_mirror(wm_win_t *w)
{
    cz_rect_t all = cz_rect_xywh(w->lx, w->ly, APP_W, APP_H);
    mirror(w, &all);
}

/* the app takes any screen size from now on, or 320x170 again */
void wm_win_set_reflow(wm_win_t *w, bool on)
{
    if (!w || !w->used || w->reflow == on)
        return;
    cz_mutex_lock(&wm_mx);
    w->reflow = on;
    w->lx = w->ly = 0;
    bool fresh = layout(w);
    if (visible(w))
        compose(client_rect(w));
    cz_mutex_unlock(&wm_mx);
    if (fresh)
        ui_wm_redraw(w->owner);
}

void wm_win_set_lcd_view(wm_win_t *w, int x, int y)
{
    if (!w || !w->used || w->panel)
        return;
    x = CZ_CLAMP(x, 0, w->aw - APP_W);
    y = CZ_CLAMP(y, 0, w->ah - APP_H);
    if (x == w->lx && y == w->ly)
        return;
    w->lx = x;
    w->ly = y;
    if (w == wm.focus)
        lcd_full_mirror(w);
}

/* the LCD shows what the app draws for it, or the window again */
void wm_win_set_lcd_panel(wm_win_t *w, bool on)
{
    if (!w || !w->used || w->panel == on)
        return;
    cz_mutex_lock(&wm_mx);
    shadow_detach(w);
    w->panel = on;
    w->lx = w->ly = 0;
    shadow_attach(w);
    cz_mutex_unlock(&wm_mx);
    ui_wm_redraw(w->owner);
}

/* the context for that picture; NULL: the LCD does not mirror (wm.lcd=0), or no memory */
cz_gfx_ctx_t *wm_win_lcd_panel(wm_win_t *w)
{
    return w && w->used && w->panel && w->lcd_pix ? &w->lcd : NULL;
}

void wm_win_lcd_panel_done(wm_win_t *w)
{
    if (!wm_win_lcd_panel(w))
        return;
    cz_mutex_lock(&wm_mx);
    cz_rect_t r = w->lcd.screen.dirty;
    w->lcd.screen.dirty = cz_rect_xywh(0, 0, 0, 0);
    bool focused = w == wm.focus;
    cz_mutex_unlock(&wm_mx);
    if (focused && !cz_rect_empty(&r))
        mirror(w, &r);
}

/* wm.lcd=0: the LCD shows where the apps went, once, and is left alone */
static void lcd_card(void)
{
    if (wm.lcd_mirror)
        return;
    const cz_theme_t *t = cz_theme();
    cz_hdmi_info_t hi;
    cz_hdmi_info(&hi);
    cz_gfx_ctx_t *prev = cz_gfx_ctx_bind(NULL, cz_gfx_ctx_default());
    cz_gfx_state_t st;
    cz_gfx_save(&st);
    cz_gfx_set_target(NULL);
    cz_gfx_set_limit(NULL);
    cz_rect_t a = cz_rect_xywh(0, CZ_UI_APP_Y, APP_W, APP_H - CZ_UI_APP_Y);
    cz_gfx_set_clip(&a);
    cz_gfx_fill_rect(a.x0, a.y0, APP_W, a.y1 - a.y0, t->bg);
    cz_gfx_text_center(50, "Desktop on HDMI", &cz_font_8x16, t->fg, t->bg);
    char line[48];
    snprintf(line, sizeof(line), "%s %dx%d", hi.monitor[0] ? hi.monitor : "monitor", hi.width, hi.height);
    cz_gfx_text_center(74, line, &cz_font_6x8, t->dim, t->bg);
    cz_gfx_text_center(120, "Fn+Esc menu   Alt+Tab switch", &cz_font_6x8, t->dim, t->bg);
    cz_gfx_text_center(134, "Alt+Enter maximise   Alt+Q close", &cz_font_6x8, t->dim, t->bg);
    cz_gfx_restore(&st);
    cz_gfx_present();
    cz_gfx_ctx_bind(NULL, prev);
}

/* wm.lcd=1 on a workspace without windows: which one it is, and the keys */
static void lcd_ws_card(void)
{
    if (!wm.lcd_mirror) {
        lcd_card();
        return;
    }
    const cz_theme_t *t = cz_theme();
    cz_gfx_ctx_t *prev = cz_gfx_ctx_bind(NULL, cz_gfx_ctx_default());
    cz_gfx_state_t st;
    cz_gfx_save(&st);
    cz_gfx_set_target(NULL);
    cz_gfx_set_limit(NULL);
    cz_rect_t a = cz_rect_xywh(0, CZ_UI_APP_Y, APP_W, APP_H - CZ_UI_APP_Y);
    cz_gfx_set_clip(&a);
    cz_gfx_fill_rect(a.x0, a.y0, APP_W, a.y1 - a.y0, t->bg);
    char line[48];
    snprintf(line, sizeof(line), "Workspace %d of %d", wm.ws + 1, wm.nws);
    cz_gfx_text_center(48, line, &cz_font_8x16, t->fg, t->bg);
    cz_gfx_text_center(72, "No windows here", &cz_font_6x8, t->dim, t->bg);
    snprintf(line, sizeof(line), "Fn+Esc apps   Alt+1..%d workspace", wm.nws);
    cz_gfx_text_center(120, line, &cz_font_6x8, t->dim, t->bg);
    cz_gfx_text_center(134, "Ctrl+Alt+Z/C previous / next", &cz_font_6x8, t->dim, t->bg);
    cz_gfx_restore(&st);
    cz_gfx_present();
    cz_gfx_ctx_bind(NULL, prev);
}

/* show workspace n; wm_mx held.  A window being dragged comes along. */
static void ws_enter_locked(int n)
{
    if (n == wm.ws)
        return;
    wm.ws = n;
    if (wm.press.kind == HIT_TITLE && wm.press.w && wm.press.w->used)
        wm.press.w->ws = n;
    else
        wm.press.kind = HIT_NONE;
    wm.capture = NULL;                       /* a press in a window left behind ends there */
    wm.title_w = NULL;
    compose(cz_rect_xywh(0, 0, wm.W, wm.H));
}

void wm_win_focus(wm_win_t *w)
{
    if (!w || !w->used)
        return;
    cz_mutex_lock(&wm_mx);
    if (w->ws != wm.ws)
        ws_enter_locked(w->ws);              /* its workspace comes up with it */
    wm_win_t *old = wm.focus;
    bool changed = old != w || index_of(w) != wm.n - 1 || w->minimized;
    w->minimized = false;
    unlink_win(w);
    wm.order[wm.n++] = w;
    wm.focus = w;
    if (changed) {
        if (old && old != w && old->used && !old->minimized)
            compose(title_rect(old));
        damage_win(w);
        damage_bar();
    }
    cz_mutex_unlock(&wm_mx);
    ui_wm_focus(w->owner);
    if (wm.lcd_mirror)
        lcd_full_mirror(w);
    else
        lcd_card();
}

/* the top window of the workspace shown (a minimised one if all are) */
void *wm_top_owner(void)
{
    for (int i = wm.n - 1; i >= 0; i--)
        if (visible(wm.order[i]))
            return wm.order[i]->owner;
    for (int i = wm.n - 1; i >= 0; i--)
        if (wm.order[i]->ws == wm.ws)
            return wm.order[i]->owner;
    return NULL;
}

/* the top window of any workspace (the desktop is going: it stays on the LCD) */
void *wm_any_owner(void)
{
    if (wm.focus && wm.focus->used)
        return wm.focus->owner;
    return wm.n ? wm.order[wm.n - 1]->owner : NULL;
}

int wm_window_count(void) { return wm.active ? wm.n : 0; }

/* nothing has the focus: a workspace without windows.  Keys go to no app,
 * the LCD says where we are. */
void wm_focus_none(void)
{
    if (!wm.active)
        return;
    cz_mutex_lock(&wm_mx);
    wm_win_t *old = wm.focus;
    wm.focus = NULL;
    if (old && old->used && visible(old))
        compose(title_rect(old));
    damage_bar();
    cz_mutex_unlock(&wm_mx);
    char title[24];
    snprintf(title, sizeof title, "Workspace %d", wm.ws + 1);
    ui_wm_unfocus(title);
    lcd_ws_card();
}

static void focus_top(void)
{
    for (int i = wm.n - 1; i >= 0; i--)
        if (visible(wm.order[i])) {
            wm_win_focus(wm.order[i]);
            return;
        }
}

/* after a workspace change: its top window, or nothing */
static void focus_here(void)
{
    for (int i = wm.n - 1; i >= 0; i--)
        if (visible(wm.order[i])) {
            wm_win_focus(wm.order[i]);
            return;
        }
    wm_focus_none();
}

static void menu_show(bool on);

/* show workspace n (from 0) with its top window focused */
static void ws_switch(int n)
{
    if (!wm.active || n < 0 || n >= wm.nws || n == wm.ws)
        return;
    menu_show(false);
    cz_mutex_lock(&wm_mx);
    ws_enter_locked(n);
    cz_mutex_unlock(&wm_mx);
    CZ_LOGD(WM_TAG, "workspace %d", n + 1);
    focus_here();
}

/* window w to workspace n; follow: show n with w on top, else the
 * workspace shown keeps its windows (and its focus, if w did not have it) */
static void ws_send(wm_win_t *w, int n, bool follow)
{
    if (!wm.active || !w || !w->used || n < 0 || n >= wm.nws)
        return;
    if (w->ws != n) {
        cz_mutex_lock(&wm_mx);
        if (visible(w))
            compose(frame_rect(w));          /* it leaves the workspace shown */
        w->ws = n;
        damage_bar();
        cz_mutex_unlock(&wm_mx);
    }
    if (follow)
        wm_win_focus(w);
    else if (w == wm.focus && w->ws != wm.ws)
        focus_here();
}

static void minimise(wm_win_t *w)
{
    cz_mutex_lock(&wm_mx);
    w->minimized = true;
    damage_win(w);
    damage_bar();
    cz_mutex_unlock(&wm_mx);
    focus_top();
}

static void move_by(wm_win_t *w, int dx, int dy)
{
    if (w->maximized || w->full)
        return;
    cz_mutex_lock(&wm_mx);
    cz_rect_t before = frame_rect(w);
    w->x += dx * wm.D;
    w->y += dy * wm.D;
    clamp_pos(w);
    cz_rect_t after = frame_rect(w);
    cz_rect_union(&after, &before);
    compose(after);
    damage_pager();
    cz_mutex_unlock(&wm_mx);
}

/* before: the frame it had; wm_mx held */
static void damage_change(const wm_win_t *w, cz_rect_t before)
{
    cz_rect_t after = frame_rect(w);
    cz_rect_union(&after, &before);
    if (w->ws == wm.ws)
        compose(after);
    damage_bar();                            /* it may hide or show */
}

/* A window's own size and place stay in x, y, cw, ch while it is maximised
 * or full screen: leaving either brings them back. */
static void set_state(wm_win_t *w, bool maximized, bool full)
{
    cz_mutex_lock(&wm_mx);
    if (wm.rs.w == w)
        wm.rs.w = NULL;                      /* a drag ends here */
    cz_rect_t before = frame_rect(w);
    w->maximized = maximized;
    w->full = full;
    bool fresh = layout(w);
    clamp_pos(w);
    damage_change(w, before);
    cz_mutex_unlock(&wm_mx);
    if (fresh)
        ui_wm_redraw(w->owner);
}

/* full screen goes back to what it was before, maximised or not */
static void toggle_max(wm_win_t *w) { set_state(w, w->full ? w->maximized : !w->maximized, false); }

static void toggle_full(wm_win_t *w)
{
    if (!w || !w->used || !visible(w))
        return;
    set_state(w, w->maximized, !w->full);
    if (w->full)
        cz_ui_toast("Alt+Shift+Enter leaves full screen", 2500);
}

/* asked for by the app: no hint about the keys, it would cover what the app shows */
bool wm_win_is_full(const wm_win_t *w) { return w && w->used && w->full; }
void wm_win_set_full(wm_win_t *w, bool on)
{
    if (w && w->used && w->full != on)
        set_state(w, w->maximized, on);
}

void wm_win_set_max(wm_win_t *w, bool on)
{
    if (w && w->used && w->maximized != on)
        set_state(w, on, w->full);
}
bool wm_win_is_max(const wm_win_t *w) { return w && w->used && w->maximized; }

/* a client of cw x ch (physical), inside the work area */
static void resize_win(wm_win_t *w, int cw, int ch)
{
    if (w->maximized || w->full)
        return;
    cz_mutex_lock(&wm_mx);
    if (wm.rs.w == w)
        wm.rs.w = NULL;
    int d = wm.D;
    cz_rect_t before = frame_rect(w);
    w->cw = CZ_CLAMP(cw, min_cw(), CZ_MAX(min_cw(), wm.W - 2 * d)) / d * d;
    w->ch = CZ_CLAMP(ch, min_ch(), CZ_MAX(min_ch(), work_h() - (TITLE_H + 1) * d)) / d * d;
    bool fresh = layout(w);
    clamp_pos(w);
    damage_change(w, before);
    cz_mutex_unlock(&wm_mx);
    if (fresh)
        ui_wm_redraw(w->owner);
}

/* Alt+= / Alt+-: 32 logical pixels wider / narrower, with the app's
 * proportions, as far as the work area goes; an app that takes any size
 * gets 32 x 16 more */
static void resize_step(wm_win_t *w, int dir)
{
    if (w->reflow) {
        resize_win(w, w->cw + dir * 32 * wm.D, w->ch + dir * 16 * wm.D);
        return;
    }
    int d = wm.D, rows = app_rows(w);
    int most = CZ_MIN(wm.W - 2 * d, (work_h() - (TITLE_H + 1) * d) * APP_W / rows);
    int least = CZ_MAX(min_cw(), (min_ch() * APP_W + rows - 1) / rows);
    int cw = CZ_CLAMP(w->cw + dir * 32 * d, least, CZ_MAX(least, most));
    resize_win(w, cw, cw * rows / APP_W);
}

/* ======================================================================
 * root menu
 * ====================================================================== */
static void menu_fill(void)
{
    int n = 0;
    for (int i = 0; i < cz_app_count() && n < MENU_MAX; i++) {
        const cz_app_t *a = cz_app_get(i);
        if (cz_app_listed(a))
            wm.menu_apps[n++] = a;
    }
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0; j--) {
            const cz_app_t *x = wm.menu_apps[j - 1], *y = wm.menu_apps[j];
            int c = x->order != y->order ? x->order - y->order
                                         : strcmp(x->title ? x->title : x->id, y->title ? y->title : y->id);
            if (c <= 0)
                break;
            wm.menu_apps[j - 1] = y;
            wm.menu_apps[j] = x;
        }
    wm.menu_n = n;
}

static void menu_show(bool on)
{
    if (!wm.active || wm.menu_open == on)
        return;
    cz_mutex_lock(&wm_mx);
    cz_rect_t old = menu_rect();
    if (on) {
        menu_fill();
        wm.menu_sel = 0;
    }
    wm.menu_open = on;
    cz_rect_t r = menu_rect();
    cz_rect_union(&r, &old);
    int d = wm.D;
    compose((cz_rect_t){ r.x0 * d, r.y0 * d, r.x1 * d, r.y1 * d });
    damage_bar();
    cz_mutex_unlock(&wm_mx);
}

void wm_menu_toggle(void) { menu_show(!wm.menu_open); }

static void menu_redraw(void)
{
    cz_mutex_lock(&wm_mx);
    cz_rect_t r = menu_rect();
    int d = wm.D;
    compose((cz_rect_t){ r.x0 * d, r.y0 * d, r.x1 * d, r.y1 * d });
    cz_mutex_unlock(&wm_mx);
}

static void menu_activate(int i)
{
    menu_show(false);
    if (i < wm.menu_n) {
        cz_app_launch(wm.menu_apps[i]->id, NULL);
    } else if (i == wm.menu_n) {
        toggle_full(wm.focus);
    } else if (i == wm.menu_n + 1) {         /* show desktop: minimise this workspace's windows */
        cz_mutex_lock(&wm_mx);
        for (int j = 0; j < wm.n; j++)
            if (wm.order[j]->ws == wm.ws)
                wm.order[j]->minimized = true;
        compose(cz_rect_xywh(0, 0, wm.W, wm.H));
        cz_mutex_unlock(&wm_mx);
    } else {
        if (UI_HAVE(cz_pm_sleep_now))
            cz_pm_sleep_now();               /* LCD and HDMI off; a key wakes both */
        else
            wm_power(false);
    }
}

static bool menu_key(const cz_key_event_t *ev)
{
    if (ev->action == CZ_KEY_RELEASED)
        return true;
    int n = wm.menu_n + MENU_EXTRA;
    u16 code = ev->code;
    bool plain = !(ev->mods & (CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_FN | CZ_MOD_SYM | CZ_MOD_SHIFT)) &&
                 ev->src != CZ_KEY_SRC_EXT;   /* an external keyboard has arrows */
    if (plain) {                              /* F Z X C are arrows here too */
        if (code == CZ_KEY_F) code = CZ_KEY_UP;
        else if (code == CZ_KEY_X) code = CZ_KEY_DOWN;
        else if (code == CZ_KEY_Z) code = CZ_KEY_LEFT;
        else if (code == CZ_KEY_C) code = CZ_KEY_RIGHT;
    }
    switch (code) {
    case CZ_KEY_ESC:
    case CZ_KEY_LEFT:
        menu_show(false);
        return true;
    case CZ_KEY_UP:
        wm.menu_sel = (wm.menu_sel + n - 1) % n;
        menu_redraw();
        return true;
    case CZ_KEY_DOWN:
    case CZ_KEY_TAB:
        wm.menu_sel = (wm.menu_sel + 1) % n;
        menu_redraw();
        return true;
    case CZ_KEY_ENTER:
    case CZ_KEY_RIGHT:
    case CZ_KEY_SPACE:
        menu_activate(wm.menu_sel);
        return true;
    }
    if (ev->ch >= 'a' && ev->ch <= 'z') {     /* a letter jumps to the next app */
        for (int j = 1; j <= wm.menu_n; j++) {
            int i = (wm.menu_sel + j) % wm.menu_n;
            const char *t = wm.menu_apps[i]->title ? wm.menu_apps[i]->title : wm.menu_apps[i]->id;
            if ((t[0] | 0x20) == (int)ev->ch) {
                wm.menu_sel = i;
                menu_redraw();
                break;
            }
        }
    }
    return true;                              /* the menu has the keyboard */
}

/* ======================================================================
 * mouse (pointer thread, pointer.c)
 * ====================================================================== */
typedef struct {
    int kind;
    wm_win_t *w;
    int idx;
} hit_t;

static bool inside(const cz_rect_t *r, int x, int y) { return x >= r->x0 && x < r->x1 && y >= r->y0 && y < r->y1; }

/* the menu row at logical y (draw_menu's layout), -1 between rows */
static int menu_row_at(int ly)
{
    cz_rect_t r = menu_rect();
    int ry = r.y0 + 30;
    for (int i = 0; i < wm.menu_n + MENU_EXTRA; i++) {
        if (i == wm.menu_n)
            ry += 8;
        if (ly >= ry && ly < ry + menu_row())
            return i;
        ry += menu_row();
    }
    return -1;
}

/* the edges to resize at px, py: from 5 logical pixels outside the frame to
 * its border (the title bar's top 3), 14 along each side for a corner */
static int edges_at(const wm_win_t *w, int px, int py)
{
    int d = wm.D, g = 5 * d, corner = 14 * d, e = 0;
    cz_rect_t f = frame_rect(w);
    if (w->maximized || w->full || px < f.x0 - g || px >= f.x1 + g || py < f.y0 - g || py >= f.y1 + g)
        return 0;
    if (px < f.x0 + d)
        e |= EDGE_L;
    else if (px >= f.x1 - d)
        e |= EDGE_R;
    if (py < f.y0 + 3 * d)
        e |= EDGE_T;
    else if (py >= f.y1 - d)
        e |= EDGE_B;
    if (e & (EDGE_T | EDGE_B))
        e |= px < f.x0 + corner ? EDGE_L : px >= f.x1 - corner ? EDGE_R : 0;
    if (e & (EDGE_L | EDGE_R))
        e |= py < f.y0 + corner ? EDGE_T : py >= f.y1 - corner ? EDGE_B : 0;
    return e;
}

static int edge_cursor(int e)
{
    if (e == EDGE_L || e == EDGE_R)
        return CUR_EW;
    if (e == EDGE_T || e == EDGE_B)
        return CUR_NS;
    return e == (EDGE_L | EDGE_T) || e == (EDGE_R | EDGE_B) ? CUR_NWSE : CUR_NESW;
}

static hit_t hit_test(int px, int py)
{
    hit_t h = { HIT_DESKTOP, NULL, -1 };
    int d = wm.D, lx = px / d, ly = py / d;
    if (wm.menu_open) {
        cz_rect_t m = menu_rect();
        if (inside(&m, lx, ly)) {
            h.idx = menu_row_at(ly);
            h.kind = h.idx >= 0 ? HIT_MENU_ROW : HIT_MENU;
            return h;
        }
    }
    if (ly >= wm.lh - BAR_H && bar_shown()) {
        wm_win_t *tw[MAX_WIN];
        int n = tasks(tw);
        h.kind = HIT_BAR;
        if (lx >= 4 && lx < 74) {
            h.kind = HIT_APPS;
        } else if (wm.pg_w && lx >= wm.pg_x0 && lx < pager_end()) {
            h.kind = HIT_PAGER;              /* a gap counts for the box at its left */
            h.idx = CZ_MIN((lx - wm.pg_x0) / (wm.pg_w + PG_GAP), wm.nws - 1);
        } else if (wm.task_bw > 0 && lx >= wm.task_x0 && lx < wm.task_x0 + n * wm.task_bw) {
            int i = (lx - wm.task_x0) / wm.task_bw;
            if (lx - wm.task_x0 - i * wm.task_bw < wm.task_bw - 4 && i < n) {
                h.kind = HIT_TASK;
                h.idx = i;
                h.w = tw[i];
            }
        }
        return h;
    }
    for (int i = wm.n - 1; i >= 0; i--) {
        wm_win_t *w = wm.order[i];
        cz_rect_t f = frame_rect(w), c = client_rect(w);
        if (!visible(w))
            continue;
        h.w = w;
        if ((h.idx = edges_at(w, px, py)) != 0) {
            h.kind = HIT_RESIZE;
            return h;
        }
        h.idx = -1;
        if (!inside(&f, px, py)) {
            h.w = NULL;
            continue;
        }
        if (inside(&c, px, py)) {
            h.kind = HIT_CLIENT;
        } else if (py < f.y0 + TITLE_H * d) {
            /* title_buttons(): 8 px marks, 10 apart, 8 from the right edge */
            int x1 = f.x1 / d - 1, xc = x1 - 16, xm = xc - 18, xn = xm - 18;
            h.kind = lx >= xc - 4 && lx < xc + 12   ? HIT_CLOSE
                     : lx >= xm - 4 && lx < xm + 12 ? HIT_MAX
                     : lx >= xn - 4 && lx < xn + 12 ? HIT_MIN
                                                    : HIT_TITLE;
        } else {
            h.kind = HIT_FRAME;
        }
        return h;
    }
    return h;
}

static void cursor_shape(int shape)
{
    if (shape == wm.cur_shape)
        return;
    cz_mutex_lock(&wm_mx);
    if (cursor_build(shape)) {
        cz_rect_t r = cursor_rect();
        wm.cur_shape = shape;
        cz_rect_t now = cursor_rect();
        cz_rect_union(&r, &now);
        if (ov.hw)
            over_cursor();
        else if (wm.shown && wm.cur_on)
            compose(r);
    }
    cz_mutex_unlock(&wm_mx);
}

static void cursor_to(int x, int y, bool on)
{
    x = CZ_CLAMP(x, 0, wm.W - 1);
    y = CZ_CLAMP(y, 0, wm.H - 1);
    if (x == wm.cx && y == wm.cy && on == wm.cur_on)
        return;
    cz_mutex_lock(&wm_mx);
    cz_rect_t old = wm.cur_on ? cursor_rect() : cz_rect_xywh(0, 0, 0, 0);
    wm.cx = x;
    wm.cy = y;
    wm.cur_on = on;
    cz_rect_t now = on ? cursor_rect() : cz_rect_xywh(0, 0, 0, 0), u;
    if (ov.hw) {
        over_cursor();
    } else if (wm.shown) {
        if (cz_rect_intersect(&u, &old, &now)) {
            cz_rect_union(&now, &old);              /* small moves: one repaint */
            compose(now);
        } else {
            if (!cz_rect_empty(&old))
                compose(old);
            if (!cz_rect_empty(&now))
                compose(now);
        }
    }
    cz_mutex_unlock(&wm_mx);
}

bool wm_cursor(int *x, int *y)
{
    int d = wm.D > 0 ? wm.D : 1;
    *x = wm.cx / d;
    *y = wm.cy / d;
    return wm.active && wm.cur_on;
}

void wm_logical_size(int *w, int *h)
{
    *w = wm.lw > 0 ? wm.lw : 1;
    *h = wm.lh > 0 ? wm.lh : 1;
}

/* The dragged edge follows the cursor; the opposite one stays. */
static void resize_drag(void)
{
    cz_mutex_lock(&wm_mx);
    wm_win_t *w = wm.rs.w;
    int d = wm.D, e = wm.rs.edges, dx = wm.cx - wm.rs.px, dy = wm.cy - wm.rs.py;
    int cw = wm.rs.cw + (e & EDGE_R ? dx : e & EDGE_L ? -dx : 0);
    int ch = wm.rs.ch + (e & EDGE_B ? dy : e & EDGE_T ? -CZ_MAX(dy, -wm.rs.y) : 0);
    cw = CZ_MAX(cw, min_cw()) / d * d;
    ch = CZ_MAX(ch, min_ch()) / d * d;
    if (cw != w->cw || ch != w->ch) {
        cz_rect_t before = frame_rect(w);
        w->sizing = true;
        w->cw = cw;
        w->ch = ch;
        if (e & EDGE_L)
            w->x = wm.rs.x + wm.rs.cw - cw;
        if (e & EDGE_T)
            w->y = wm.rs.y + wm.rs.ch - ch;
        if (!w->reflow)
            fit_view(w, w->aw, view_rows(w));
        cz_rect_t after = frame_rect(w);
        cz_rect_union(&after, &before);
        if (w->ws == wm.ws)
            compose(after);
        damage_pager();
    }
    cz_mutex_unlock(&wm_mx);
}

static void resize_end(void)
{
    cz_mutex_lock(&wm_mx);
    wm_win_t *w = wm.rs.w;
    bool fresh = false;
    wm.rs.w = NULL;
    if (w && w->sizing) {
        cz_rect_t before = frame_rect(w);
        fresh = layout(w);
        clamp_pos(w);
        damage_change(w, before);
    }
    cz_mutex_unlock(&wm_mx);
    if (fresh)
        ui_wm_redraw(w->owner);
}

void wm_cursor_hide(void)
{
    resize_end();
    if (wm.active)
        cursor_to(wm.cx, wm.cy, false);
    wm.capture = NULL;
    wm.press.kind = HIT_NONE;
}

static void move_to(wm_win_t *w, int x, int y)
{
    if (w->maximized || w->full || !w->used)
        return;
    cz_mutex_lock(&wm_mx);
    cz_rect_t before = frame_rect(w);
    w->x = x;
    w->y = y;
    clamp_pos(w);
    cz_rect_t after = frame_rect(w);
    if (after.x0 != before.x0 || after.y0 != before.y0) {
        cz_rect_union(&after, &before);
        compose(after);
        damage_pager();
    }
    cz_mutex_unlock(&wm_mx);
}

static void raise_focus(wm_win_t *w)
{
    if (w && w->used && (w != wm.focus || index_of(w) != wm.n - 1 || w->minimized))
        wm_win_focus(w);
}

/* an event for the app in window w at the cursor (logical app coordinates) */
static void to_app(wm_win_t *w, u8 pressed, u8 released, int wheel, int pan)
{
    if (!w || !w->used)
        return;
    cz_rect_t v = view_rect(w);
    int x = CZ_CLAMP((wm.cx - v.x0) * w->aw / w->vw, 0, w->aw - 1);
    int y = CZ_CLAMP((wm.cy - v.y0) * view_rows(w) / w->vh, 0, view_rows(w) - 1) + app_y0(w);
    ui_pointer_app_event(w->owner, x, y, pressed, released, wheel, pan);
}

static void press(const ui_ptr_t *e, const hit_t *h)
{
    u8 b = e->pressed;
    if (wm.menu_open && h->kind != HIT_MENU && h->kind != HIT_MENU_ROW) {
        menu_show(false);                      /* a click outside closes it, nothing more */
        wm.press.kind = HIT_NONE;
        return;
    }
    if (b == CZ_PTR_LEFT) {
        wm.press.kind = h->kind;
        wm.press.w = h->w;
        wm.press.idx = h->idx;
    }
    switch (h->kind) {
    case HIT_APPS:
        if (b == CZ_PTR_LEFT)
            menu_show(true);
        break;
    case HIT_PAGER:
        if (b == CZ_PTR_LEFT)
            ws_switch(h->idx);
        break;
    case HIT_TASK:
        if (b != CZ_PTR_LEFT || !h->w->used)
            break;
        if (h->w == wm.focus && !h->w->minimized)
            minimise(h->w);                    /* like the keyboard's Alt+M */
        else
            wm_win_focus(h->w);
        break;
    case HIT_DESKTOP:
    case HIT_BAR:
        if (b == CZ_PTR_RIGHT)
            menu_show(true);                   /* JWM: the root menu */
        break;
    case HIT_TITLE:
        raise_focus(h->w);
        if (b != CZ_PTR_LEFT)
            break;
        if (wm.title_w == h->w && cz_time_ms() - wm.title_ms < 400) {
            wm.title_w = NULL;
            wm.press.kind = HIT_NONE;
            toggle_max(h->w);
            break;
        }
        wm.title_w = h->w;
        wm.title_ms = cz_time_ms();
        wm.press.offx = wm.cx - h->w->x;      /* drag: the grab point stays under the cursor */
        wm.press.offy = wm.cy - h->w->y;
        wm.press.sx = h->w->x;
        wm.press.sy = h->w->y;
        break;
    case HIT_RESIZE:
        raise_focus(h->w);
        if (b != CZ_PTR_LEFT)
            break;
        wm.rs.edges = h->idx;
        wm.rs.px = wm.cx;
        wm.rs.py = wm.cy;
        wm.rs.x = h->w->x;
        wm.rs.y = h->w->y;
        wm.rs.cw = h->w->cw;
        wm.rs.ch = h->w->ch;
        wm.rs.w = h->w;
        break;
    case HIT_CLIENT:
        raise_focus(h->w);
        cz_rect_t v = view_rect(h->w);
        if (!inside(&v, wm.cx, wm.cy))
            break;                             /* the bars beside the app's screen */
        wm.capture = h->w;
        to_app(h->w, b, 0, 0, 0);
        break;
    case HIT_FRAME:
        raise_focus(h->w);
        break;
    default:                                   /* buttons act on release; menu rows too */
        break;
    }
}

static void release(const ui_ptr_t *e, const hit_t *h)
{
    u8 b = e->released;
    if (wm.capture) {
        to_app(wm.capture, 0, b, 0, 0);
        if (!e->buttons)
            wm.capture = NULL;
    }
    if (b != CZ_PTR_LEFT)
        return;
    int k = wm.press.kind;
    wm.press.kind = HIT_NONE;
    if (k == HIT_MENU_ROW && h->kind == HIT_MENU_ROW && h->idx == wm.press.idx) {
        menu_activate(h->idx);
    } else if (k == HIT_TITLE && h->kind == HIT_PAGER && wm.press.w && wm.press.w->used &&
               h->idx != wm.press.w->ws) {
        /* a title bar dropped on the pager: the window goes to that workspace, where it was */
        wm_win_t *w = wm.press.w;
        move_to(w, wm.press.sx, wm.press.sy);
        ws_send(w, h->idx, false);
    } else if ((k == HIT_CLOSE || k == HIT_MAX || k == HIT_MIN) && h->kind == k && h->w == wm.press.w &&
               h->w->used) {
        if (k == HIT_CLOSE)
            ui_wm_close(h->w->owner);
        else if (k == HIT_MAX)
            toggle_max(h->w);
        else
            minimise(h->w);
    }
}

void wm_pointer(const ui_ptr_t *e)
{
    if (!wm.active || !wm.shown)
        return;
    int x = wm.cx, y = wm.cy;
    if (e->abs) {
        x = (int)((u32)e->ax * (u32)(wm.W - 1) / CZ_PTR_ABS_MAX);
        y = (int)((u32)e->ay * (u32)(wm.H - 1) / CZ_PTR_ABS_MAX);
    } else {
        /* motion is in the monitor's pixels: the same speed at every scale */
        wm.rem_x += e->dx * wm.W;
        wm.rem_y += e->dy * wm.H;
        x += wm.rem_x / wm.mode_w;
        y += wm.rem_y / wm.mode_h;
        wm.rem_x %= wm.mode_w;
        wm.rem_y %= wm.mode_h;
    }
    bool moved = CZ_CLAMP(x, 0, wm.W - 1) != wm.cx || CZ_CLAMP(y, 0, wm.H - 1) != wm.cy;
    cursor_to(x, y, true);
    /* dragging a title bar */
    if (moved && wm.press.kind == HIT_TITLE && (e->buttons & CZ_PTR_LEFT) && wm.press.w)
        move_to(wm.press.w, wm.cx - wm.press.offx, wm.cy - wm.press.offy);
    if (moved && wm.rs.w)
        resize_drag();
    if (wm.rs.w && !(e->buttons & CZ_PTR_LEFT))
        resize_end();
    hit_t h = hit_test(wm.cx, wm.cy);
    cursor_shape(wm.rs.w ? edge_cursor(wm.rs.edges) : h.kind == HIT_RESIZE ? edge_cursor(h.idx) : CUR_ARROW);
    if (wm.menu_open && h.kind == HIT_MENU_ROW && h.idx != wm.menu_sel) {
        wm.menu_sel = h.idx;                   /* the row under the cursor is selected */
        menu_redraw();
    }
    if (e->pressed)
        press(e, &h);
    if (e->released)
        release(e, &h);
    if (moved && !e->pressed && !e->released && !wm.rs.w) {
        if (wm.capture)
            to_app(wm.capture, 0, 0, 0, 0);
        else if (h.kind == HIT_CLIENT && h.w == wm.focus && ui_pointer_wanted(h.w->owner))
            to_app(h.w, 0, 0, 0, 0);           /* hover, for apps that track it */
    }
    if (e->wheel || e->pan) {
        if (wm.menu_open && (h.kind == HIT_MENU || h.kind == HIT_MENU_ROW)) {
            int n = wm.menu_n + MENU_EXTRA;
            wm.menu_sel = ((wm.menu_sel - e->wheel) % n + n) % n;
            menu_redraw();
        } else if ((h.kind == HIT_PAGER || h.kind == HIT_DESKTOP) && wm.nws > 1 && !wm.menu_open) {
            if (e->wheel)                      /* JWM: the wheel over the desktop turns the workspaces */
                ws_switch(((wm.ws + (e->wheel > 0 ? -1 : 1)) % wm.nws + wm.nws) % wm.nws);
        } else if (h.w || wm.focus) {
            to_app(h.w ? h.w : wm.focus, 0, 0, e->wheel, e->pan);   /* the window under the cursor */
        }
    }
}

/* ======================================================================
 * keys (input thread)
 * ====================================================================== */
static u16 alt_arrow(const cz_key_event_t *ev)
{
    switch (ev->code) {
    case CZ_KEY_UP: case CZ_KEY_F: return CZ_KEY_UP;
    case CZ_KEY_DOWN: case CZ_KEY_X: return CZ_KEY_DOWN;
    case CZ_KEY_LEFT: case CZ_KEY_Z: return CZ_KEY_LEFT;
    case CZ_KEY_RIGHT: case CZ_KEY_C: return CZ_KEY_RIGHT;
    }
    return 0;
}

static bool alt_swallow[256];            /* releases of the Alt chords we handled */

bool wm_handle_key(const cz_key_event_t *ev)
{
    if (!wm.active)
        return false;
    if (ev->action == CZ_KEY_RELEASED && ev->code < 256 && alt_swallow[ev->code]) {
        alt_swallow[ev->code] = false;
        return true;
    }
    if (wm.menu_open)
        return menu_key(ev);
    if (!(ev->mods & CZ_MOD_ALT) || ev->action == CZ_KEY_RELEASED)
        return false;
    wm_win_t *f = wm.focus && wm.focus->used ? wm.focus : NULL;
    bool done = true;
    u16 arrow = alt_arrow(ev);
    bool shift = ev->mods & (CZ_MOD_SHIFT | CZ_MOD_SYM);    /* Aa+1 can arrive as Sym '!' */
    int num = ev->code >= CZ_KEY_1 && ev->code <= CZ_KEY_9 ? ev->code - CZ_KEY_1 : -1;
    wm_win_t *tw[MAX_WIN];
    int nt = tasks(tw);
    if (num >= 0 && num < wm.nws && wm.nws > 1) {
        /* Alt+N: workspace N; Alt+Shift+N: the window goes there */
        if (ev->action != CZ_KEY_PRESSED) {
        } else if (shift) {
            if (f)
                ws_send(f, num, false);
        } else {
            ws_switch(num);
        }
    } else if ((ev->mods & CZ_MOD_CTRL) && (arrow == CZ_KEY_LEFT || arrow == CZ_KEY_RIGHT) && wm.nws > 1) {
        /* Ctrl+Alt+Left / Right: the workspace beside; with Shift the window comes along */
        int n = ((wm.ws + (arrow == CZ_KEY_RIGHT ? 1 : -1)) % wm.nws + wm.nws) % wm.nws;
        if (ev->action != CZ_KEY_PRESSED) {
        } else if (shift && f) {
            ws_send(f, n, true);
        } else {
            ws_switch(n);
        }
    } else if (ev->code == CZ_KEY_TAB) {
        /* the windows of this workspace */
        if (ev->action != CZ_KEY_PRESSED || nt < 2) {
        } else if (ev->mods & CZ_MOD_SHIFT) {
            /* previous: the top window goes to the bottom */
            cz_mutex_lock(&wm_mx);
            wm_win_t *top = tw[nt - 1];
            unlink_win(top);
            memmove(&wm.order[1], &wm.order[0], (size_t)wm.n * sizeof(wm.order[0]));
            wm.order[0] = top;
            wm.n++;
            cz_mutex_unlock(&wm_mx);
            wm_win_focus(tw[nt - 2]);
            cz_mutex_lock(&wm_mx);
            damage_win(top);
            cz_mutex_unlock(&wm_mx);
        } else {
            wm_win_focus(tw[0]);               /* the bottom one comes up */
        }
    } else if (ev->code == CZ_KEY_ENTER && f) {
        if (ev->action != CZ_KEY_PRESSED) {
        } else if (shift) {
            toggle_full(f);
        } else {
            toggle_max(f);
        }
    } else if (ev->code == CZ_KEY_F11 && f) {
        if (ev->action == CZ_KEY_PRESSED)
            toggle_full(f);
    } else if ((ev->code == CZ_KEY_MINUS || ev->code == CZ_KEY_EQUAL) && f) {
        resize_step(f, ev->code == CZ_KEY_EQUAL ? 1 : -1);
    } else if ((ev->code == CZ_KEY_Q || ev->code == CZ_KEY_F4) && f) {
        if (ev->action == CZ_KEY_PRESSED)
            ui_wm_close(f->owner);
    } else if (ev->code == CZ_KEY_M && f) {
        if (ev->action == CZ_KEY_PRESSED)
            minimise(f);
    } else if (arrow && f) {
        int s = (ev->mods & CZ_MOD_SHIFT) ? 4 * MOVE_STEP : MOVE_STEP;
        move_by(f, arrow == CZ_KEY_LEFT ? -s : arrow == CZ_KEY_RIGHT ? s : 0,
                arrow == CZ_KEY_UP ? -s : arrow == CZ_KEY_DOWN ? s : 0);
    } else {
        done = false;
    }
    if (done && ev->code < 256)
        alt_swallow[ev->code] = true;
    return done;
}

/* ======================================================================
 * status, power, start / stop
 * ====================================================================== */
void wm_status_changed(void)
{
    if (!wm.active)
        return;
    ui_status_t s;
    ui_status_get(&s);
    if (!memcmp(&s, &wm.st, sizeof(s)))
        return;
    cz_mutex_lock(&wm_mx);
    wm.st = s;
    if (wm.shown) {
        /* the tray alone when it keeps its width (the clock's seconds) */
        cz_gfx_ctx_t *prev = cz_gfx_ctx_bind(NULL, &wm.gctx);    /* measured at the desktop's scale */
        int x = wm_tray(wm.lw - 10, wm.lh - BAR_H, BAR_H, &wm.st, wm.D, false);
        cz_gfx_ctx_bind(NULL, prev);
        if (x == wm.tray_x)
            compose((cz_rect_t){ (x - 2) * wm.D, work_h(), wm.W, wm.H });
        else
            damage_bar();
    }
    cz_mutex_unlock(&wm_mx);
}

void wm_power(bool on)
{
    if (!wm.active || wm.shown == on)
        return;
    cz_mutex_lock(&wm_mx);
    wm.shown = on;
    if (!on && (ov.hw || ov.late))
        over_layers(false);                         /* over_look() brings them back */
    if (on) {
        ui_status_get(&wm.st);
        compose(cz_rect_xywh(0, 0, wm.W, wm.H));   /* apps drew meanwhile */
        render_locked();                            /* before the output comes on */
    }
    cz_mutex_unlock(&wm_mx);
    cz_hdmi_set_power(on);
    CZ_LOGD(WM_TAG, "output %s", on ? "on" : "off");
}

/* ---- scale ------------------------------------------------------------------
 * wm.scale: 0 (auto), an integer, or a decimal such as 1.5 or 1.25; kept in
 * hundredths.  The largest is the one at which a window and the taskbar
 * still fit (1080p: 4.88, so 4; 720p: 3.25). */
#define SCALE_MAX_PCT 400

static int max_pct_for(int w, int h)
{
    int s = CZ_MIN(w * 100 / (APP_W + 2), h * 100 / (BAR_H + TITLE_H + APP_H + 1));
    return CZ_CLAMP(s, 100, SCALE_MAX_PCT);
}

static int auto_pct_for(int w, int h) { return CZ_MIN(CZ_CLAMP(h / 480, 1, 4) * 100, max_pct_for(w, h)); }

/* "1.5" -> 150, "2" -> 200; anything else (or below 1) -> 0, automatic */
static int parse_pct(const char *s)
{
    int v = 0, frac = 0, digits = 0;
    while (*s == ' ')
        s++;
    if (*s < '0' || *s > '9')
        return 0;
    while (*s >= '0' && *s <= '9' && v < 100)
        v = v * 10 + (*s++ - '0');
    if (*s == '.' || *s == ',')
        for (s++; *s >= '0' && *s <= '9'; s++)
            if (digits < 2) {
                frac = frac * 10 + (*s - '0');
                digits++;
            }
    if (digits == 1)
        frac *= 10;
    int pct = v * 100 + frac;
    return pct < 100 ? 0 : pct;
}

static void fmt_pct(char *out, size_t n, int pct)
{
    if (pct % 100 == 0)
        snprintf(out, n, "%d", pct / 100);
    else if (pct % 10 == 0)
        snprintf(out, n, "%d.%d", pct / 100, pct % 100 / 10);
    else
        snprintf(out, n, "%d.%02d", pct / 100, pct % 100);
}

static int setting_pct(void) { return parse_pct(cz_setting_get("wm.scale", "0")); }

static int scale_pct(int w, int h)
{
    int pct = setting_pct();
    if (pct <= 0)
        pct = auto_pct_for(w, h);
    return CZ_CLAMP(pct, 100, max_pct_for(w, h));
}

static void buffers_free(void)
{
    if (wm.frac)
        cz_free(wm.fb);
    for (int i = 0; i < 3; i++) {
        cz_hdmi_free(wm.outb[i]);
        wm.outb[i] = NULL;
    }
    cz_free(wm.tx);
    cz_free(wm.ty);
    wm.fb = NULL;
    wm.tx = wm.ty = NULL;
    wm.frac = false;
    wm.nbuf = wm.front = 0;
    fr.n = fr.nhist[0] = fr.nhist[1] = 0;
}

/* The scan-out buffers: wm.buffers (default 3) where the planes can flip
 * between them (the device), else one (QEMU's frame buffer).  false: not
 * even one. */
static bool out_alloc(const cz_hdmi_info_t *hi)
{
    int want = !strcmp(hi->method, "plane") ? CZ_CLAMP(cz_setting_get_int("wm.buffers", 3), 1, 3) : 1;
    wm.nbuf = 0;
    wm.front = 0;
    memset(wm.rel_us, 0, sizeof wm.rel_us);
    for (int i = 0; i < want; i++) {
        int pitch = 0;
        wm.outb[i] = cz_hdmi_alloc(wm.out_w, wm.out_h, CZ_HDMI_RGB565, &pitch);
        if (!wm.outb[i])
            break;
        wm.out_pitch = pitch;
        wm.nbuf++;
    }
    if (wm.nbuf && wm.nbuf < want)
        CZ_LOGW(WM_TAG, "memory for %d of %d %dx%d scan-out buffers%s", wm.nbuf, want, wm.out_w, wm.out_h,
                wm.nbuf == 1 ? " (tearing)" : "");
    return wm.nbuf > 0;
}

/* The buffers and geometry for the connected mode; false: no memory.
 * An integer scale s draws straight into the scan-out buffer (low-res: half
 * of it, the planes double it).  A fractional scale f draws at K = ceil(f)
 * into a K / f times larger buffer that compose() shrinks into the scan-out
 * buffer: the desktop is mode / f logical pixels, and its text is drawn at K
 * (vector fonts), not enlarged from 1x. */
static bool setup(const cz_hdmi_info_t *hi)
{
    int pct = scale_pct(hi->width, hi->height);
    wm.pct = pct;
    wm.mode_w = hi->width;
    wm.mode_h = hi->height;
    wm.rem_x = wm.rem_y = 0;
    if (pct % 100) {
        int k = (pct + 99) / 100;
        wm.frac = true;
        wm.lowres = false;
        wm.D = k;
        wm.lw = hi->width * 100 / pct;
        wm.lh = hi->height * 100 / pct;
        wm.W = wm.lw * k;
        wm.H = wm.lh * k;
        wm.pitch = wm.W * 2;
        wm.out_w = hi->width;
        wm.out_h = hi->height;
        wm.fb = cz_malloc((size_t)wm.W * wm.H * sizeof(u16));
        wm.tx = cz_malloc((size_t)wm.out_w * sizeof(ui_taps_t));
        wm.ty = cz_malloc((size_t)wm.out_h * sizeof(ui_taps_t));
        if (!wm.fb || !out_alloc(hi) || !wm.tx || !wm.ty || ui_scaler_taps(wm.tx, wm.out_w, wm.W) ||
            ui_scaler_taps(wm.ty, wm.out_h, wm.H)) {
            CZ_LOGW(WM_TAG, "no memory for the %dx%d desktop (scale %d.%02d)", wm.W, wm.H, pct / 100, pct % 100);
            buffers_free();
            return false;
        }
    } else {
        int s = pct / 100;
        wm.frac = false;
        /* the planes double a half-size desktop: only an even scale stays the same size */
        wm.lowres = cz_setting_get_int("wm.lowres", 0) && !(s & 1) && !strcmp(hi->method, "plane");
        wm.D = wm.lowres ? s / 2 : s;
        wm.W = wm.lowres ? hi->width / 2 : hi->width;
        wm.H = wm.lowres ? hi->height / 2 : hi->height;
        wm.W = wm.W / wm.D * wm.D;
        wm.H = wm.H / wm.D * wm.D;
        wm.lw = wm.W / wm.D;
        wm.lh = wm.H / wm.D;
        wm.out_w = wm.W;
        wm.out_h = wm.H;
        if (!out_alloc(hi)) {
            CZ_LOGW(WM_TAG, "no scan-out buffer for %dx%d", wm.W, wm.H);
            return false;
        }
        wm.fb = wm.outb[0];              /* drawn into the scan-out buffer (render_locked picks it) */
        wm.pitch = wm.out_pitch;
    }
    fr.n = fr.nhist[0] = fr.nhist[1] = 0;
    fr.frame_us = 1000000u / (u32)(hi->refresh_hz > 0 ? CZ_CLAMP(hi->refresh_hz, 24, 240) : 60);
    wm.nws = CZ_CLAMP(cz_setting_get_int("wm.workspaces", 4), 1, WS_MAX);
    wm.ws = CZ_MIN(wm.ws, wm.nws - 1);
    pager_layout();
    cz_gfx_ctx_init(&wm.gctx, wm.fb, wm.lw, wm.lh, wm.D, NULL, NULL);
    wm.gctx.screen.stride = wm.pitch / 2;
    wm.lcd_mirror = cz_setting_get_int("wm.lcd", 1) != 0;
    cursor_free();                       /* another scale */
    cursor_build(CUR_ARROW);
    wm.cx = CZ_CLAMP(wm.cx, 0, wm.W - 1);
    wm.cy = CZ_CLAMP(wm.cy, 0, wm.H - 1);
    wm.press.kind = HIT_NONE;
    wm.capture = NULL;
    wm.rs.w = NULL;
    return true;
}

static int show(const cz_hdmi_info_t *hi)
{
    cz_mutex_lock(&wm_mx);
    compose(cz_rect_xywh(0, 0, wm.W, wm.H));
    u32 flips = fr.flips;
    render_locked();                     /* two buffers: shows the frame */
    int r = fr.flips == flips ? show_front() : 0;
    cz_mutex_unlock(&wm_mx);
    if (r)
        return r;
    cz_hdmi_set_power(wm.shown);
    char sc[12];
    fmt_pct(sc, sizeof sc, wm.pct);
    if (wm.frac)
        CZ_LOGI(WM_TAG, "desktop %dx%d (scale %s, drawn at %dx into %dx%d) on %s %dx%d, %d buffer%s", wm.lw, wm.lh,
                sc, wm.D, wm.W, wm.H, hi->monitor[0] ? hi->monitor : "HDMI", hi->width, hi->height, wm.nbuf,
                wm.nbuf > 1 ? "s" : "");
    else
        CZ_LOGI(WM_TAG, "desktop %dx%d (scale %s%s) on %s %dx%d, %d buffer%s", wm.lw, wm.lh, sc,
                wm.lowres ? ", low-res" : "", hi->monitor[0] ? hi->monitor : "HDMI", hi->width, hi->height, wm.nbuf,
                wm.nbuf > 1 ? "s" : "");
    return 0;
}

int wm_start(void)
{
    if (wm.active)
        return 0;
    cz_hdmi_info_t hi;
    cz_hdmi_info(&hi);
    if (!hi.connected || !hi.active || hi.width < 640 || hi.height < 400)
        return -CZ_ENODEV;
    memset(&wm, 0, sizeof(wm));
    if (!sink_ctx.screen.fb)
        cz_gfx_ctx_init(&sink_ctx, sink_pix, APP_W, APP_H, 1, sink_present, NULL);
    if (!fr.thread) {
        cz_sem_init(&fr.sem, 0);
        fr.thread = cz_thread_create("wmdraw", compositor_thread, NULL, 32 * 1024, CZ_PRIO_NORMAL) != NULL;
        if (!fr.thread)
            CZ_LOGW(WM_TAG, "no compositor thread: frames are drawn by whoever changes the desktop");
    }
    if (!setup(&hi))
        return -CZ_ENOMEM;
    wm.cx = wm.W / 2;                      /* the cursor starts in the middle, hidden */
    wm.cy = wm.H / 2;
    ui_status_get(&wm.st);
    wm.active = wm.shown = true;
    int r = show(&hi);
    if (r) {
        CZ_LOGW(WM_TAG, "cannot show the desktop: %d", r);
        wm.active = false;
        buffers_free();
    }
    return r;
}

/* New mode or settings (wm.scale, wm.lowres, wm.lcd): rebuild the desktop
 * around the same windows; their apps get a REDRAW. */
int wm_restart(void)
{
    if (!wm.active)
        return wm_start();
    cz_hdmi_info_t hi;
    cz_hdmi_info(&hi);
    if (!hi.connected || !hi.active || hi.width < 640 || hi.height < 400)
        return -CZ_ENODEV;
    cz_mutex_lock(&wm_mx);
    int oldD = wm.D, oldW = wm.W, oldH = wm.H, oldk = def_k();
    over_drop();
    wm.menu_open = false;
    cz_hdmi_set_layer(0, NULL);
    buffers_free();
    bool ok = setup(&hi);
    if (ok) {
        wm.cx = oldW > 0 ? wm.cx * wm.W / oldW : wm.W / 2;
        wm.cy = oldH > 0 ? wm.cy * wm.H / oldH : wm.H / 2;
    }
    if (ok)
        for (int i = 0; i < wm.n; i++) {
            wm_win_t *w = wm.order[i];
            if (w->cw == APP_W * oldk && w->ch == app_rows(w) * oldk) {
                w->cw = APP_W * def_k();         /* never resized */
                w->ch = app_rows(w) * def_k();
            } else {
                w->cw = CZ_CLAMP(w->cw / oldD * wm.D, min_cw(), CZ_MAX(min_cw(), wm.W - 2 * wm.D)) / wm.D * wm.D;
                w->ch = CZ_CLAMP(w->ch / oldD * wm.D, min_ch(),
                                 CZ_MAX(min_ch(), work_h() - (TITLE_H + 1) * wm.D)) / wm.D * wm.D;
            }
            w->x = w->x / oldD * wm.D;
            w->y = w->y / oldD * wm.D;
            layout(w);
            if (wm.lcd_mirror)
                shadow_attach(w);
            else
                shadow_detach(w);
            clamp_pos(w);
            w->ws = CZ_MIN(w->ws, wm.nws - 1);    /* fewer workspaces: the last one takes the rest */
        }
    cz_mutex_unlock(&wm_mx);
    if (!ok) {
        wm.active = false;
        return -CZ_ENOMEM;
    }
    int r = show(&hi);
    for (int i = 0; i < wm.n; i++)
        ui_wm_redraw(wm.order[i]->owner);
    if (!r && !(wm.focus && wm.focus->used && wm.focus->ws == wm.ws))
        focus_here();                     /* fewer workspaces: the one shown may have changed */
    return r;
}

bool wm_mode_changed(void)
{
    cz_hdmi_info_t hi;
    cz_hdmi_info(&hi);
    return wm.active && (hi.width != wm.mode_w || hi.height != wm.mode_h);
}

/* The caller (ui.c) moved the app threads off their windows first; any
 * thread still drawing into one (helpers) goes to the sink. */
void wm_stop(void)
{
    if (!wm.active)
        return;
    cz_mutex_lock(&wm_mx);
    over_drop();
    wim.w = NULL;
    wm.active = false;
    wm.shown = false;
    for (int i = 0; i < MAX_WIN; i++)
        if (wins[i].used) {
            cz_gfx_ctx_rebind_all(&wins[i].gctx, &sink_ctx);
            shadow_detach(&wins[i]);
            wins[i].used = false;
            wins[i].gctx.present = NULL;
            cz_free(wins[i].pix);
            wins[i].pix = NULL;
            view_free(&wins[i]);
        }
    wm.n = 0;
    wm.focus = NULL;
    wm.menu_open = false;
    wm.capture = wm.title_w = wm.press.w = wm.rs.w = NULL;
    wm.cur_on = false;
    cursor_free();
    wallpaper_free();
    wm_tray_free();
    cz_mutex_unlock(&wm_mx);
    cz_hdmi_set_layer(0, NULL);
    buffers_free();
    cz_hdmi_free(ov.cur);
    ov.cur = NULL;
    CZ_LOGI(WM_TAG, "desktop stopped");
}

/* a new theme or accent: the wallpaper, the frames and the taskbar */
void wm_theme_changed(void)
{
    if (!wm.active)
        return;
    cz_mutex_lock(&wm_mx);
    if (wm.active) {
        wallpaper_build();
        compose(cz_rect_xywh(0, 0, wm.W, wm.H));
    }
    cz_mutex_unlock(&wm_mx);
}

void cz_ui_desktop_info(cz_ui_desktop_t *out)
{
    memset(out, 0, sizeof(*out));
    cz_hdmi_info_t hi;
    cz_hdmi_info(&hi);
    out->monitor = hi.connected && hi.active && hi.width >= 640 && hi.height >= 400;
    out->mode_w = hi.width;
    out->mode_h = hi.height;
    out->lowres_ok = !strcmp(hi.method, "plane");
    out->setting_pct = setting_pct();
    if (out->monitor) {
        out->auto_pct = auto_pct_for(hi.width, hi.height);
        out->max_pct = max_pct_for(hi.width, hi.height);
    }
    out->active = wm.active;
    if (wm.active) {
        out->scale_pct = wm.pct;
        out->lw = wm.lw;
        out->lh = wm.lh;
        out->lowres = wm.lowres;
    }
}

void cz_ui_desktop_set_scale(int pct)
{
    char v[12] = "0";
    if (pct >= 100)
        fmt_pct(v, sizeof v, CZ_MIN(pct, SCALE_MAX_PCT));
    if (cz_setting_set("wm.scale", v) < 0)
        CZ_LOGW(WM_TAG, "cannot store wm.scale");
    ui_wm_restart();
}

cz_gfx_ctx_t *wm_sink_ctx(void) { return &sink_ctx; }

/* ======================================================================
 * shell: wm [menu | next | max | full | min | move DX DY | size W H | close | on | off | restart]
 * The keyboard's WM actions, for scripts and SSH sessions.
 * ====================================================================== */
static int cmd_wm(cz_tty_t *tty, int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "restart")) {
        ui_wm_restart();                 /* asynchronous: the manager thread */
        return 0;
    }
    if (!wm.active) {
        cz_tty_printf(tty, "desktop: off (%s)\n", cz_hdmi_connected() ? "wm.enable=0 or not started" : "no HDMI monitor");
        return argc > 1 ? 1 : 0;
    }
    wm_win_t *f = wm.focus && wm.focus->used ? wm.focus : NULL;
    wm_win_t *tw[MAX_WIN];
    int nt = tasks(tw);
    if (argc > 1) {
        const char *c = argv[1];
        if (!strcmp(c, "menu"))
            wm_menu_toggle();
        else if (!strcmp(c, "next") && nt > 1)
            wm_win_focus(tw[0]);
        else if (!strcmp(c, "ws") && argc > 2) {
            int n = atoi(argv[2]);
            if (n < 1 || n > wm.nws) {
                cz_tty_printf(tty, "wm ws: 1 to %d (wm.workspaces)\n", wm.nws);
                return 1;
            }
            ws_switch(n - 1);
        } else if (!strcmp(c, "ws"))
            cz_tty_printf(tty, "workspace %d of %d\n", wm.ws + 1, wm.nws);
        else if (!strcmp(c, "send") && argc > 2) {
            int n = atoi(argv[2]);
            if (n < 1 || n > wm.nws || !f) {
                cz_tty_printf(tty, n < 1 || n > wm.nws ? "wm send: 1 to %d\n" : "wm send: no window has the focus\n",
                              wm.nws);
                return 1;
            }
            ws_send(f, n - 1, argc > 3 && !strcmp(argv[3], "follow"));
        }
        else if (!strcmp(c, "max") && f)
            toggle_max(f);
        else if (!strcmp(c, "full") && f)
            toggle_full(f);
        else if (!strcmp(c, "size") && f && argc > 3)      /* the client, logical desktop pixels */
            resize_win(f, CZ_CLAMP(atoi(argv[2]), 0, 8192) * wm.D, CZ_CLAMP(atoi(argv[3]), 0, 8192) * wm.D);
        else if (!strcmp(c, "min") && f)
            minimise(f);
        else if (!strcmp(c, "move") && f && argc > 3)
            move_by(f, atoi(argv[2]), atoi(argv[3]));
        else if (!strcmp(c, "close") && f)
            ui_wm_close(f->owner);
        else if (!strcmp(c, "on") || !strcmp(c, "off"))
            wm_power(c[1] == 'n');
        else if (!strcmp(c, "bench")) {
            /* the whole desktop shrunk once by each path, into a scratch buffer */
            if (!wm.frac) {
                cz_tty_printf(tty, "wm bench: the desktop is not at a fractional scale (nothing is shrunk)\n");
                return 1;
            }
            u16 *tmp = cz_malloc((size_t)wm.out_w * wm.out_h * 2);
            if (!tmp)
                return 1;
            cz_mutex_lock(&wm_mx);
            u64 t0 = cz_time_us();
            ui_scaler_rect(wm.fb, wm.pitch / 2, tmp, wm.out_w, wm.tx, wm.ty, 0, 0, wm.out_w, wm.out_h);
            u64 t1 = cz_time_us();
            ui_scaler_rect_ref(wm.fb, wm.pitch / 2, tmp, wm.out_w, wm.tx, wm.ty, 0, 0, wm.out_w, wm.out_h);
            u64 t2 = cz_time_us();
            shrink(wm.fb, wm.pitch / 2, tmp, wm.out_w, wm.tx, wm.ty, 0, 0, wm.out_w, wm.out_h);
            u64 t3 = cz_time_us();
            cz_mutex_unlock(&wm_mx);
            cz_free(tmp);
            cz_tty_printf(tty, "shrinking %dx%d: %llu us, generic loop %llu us, on %d cores %llu us\n", wm.out_w,
                          wm.out_h, (unsigned long long)(t1 - t0), (unsigned long long)(t2 - t1), cz_smp_cores(),
                          (unsigned long long)(t3 - t2));
        } else if (!strcmp(c, "stats")) {
            /* the frames since the last `wm stats`: where their time went */
            static const char *const nm[PH_N] = { "background", "windows", "bar+menu", "cursor",
                                                  "shrink",     "flush",   "sync",     "flip" };
            cz_mutex_lock(&wm_mx);
            u32 n = fr.ph_n ? fr.ph_n : 1;
            u64 all = 0;
            for (int i = 0; i < PH_N; i++)
                all += fr.ph_us[i];
            cz_tty_printf(tty, "%u frames, %llu pixels out, %llu us each:", fr.ph_n, (unsigned long long)fr.ph_px,
                          (unsigned long long)(all / n));
            for (int i = 0; i < PH_N; i++)
                cz_tty_printf(tty, " %s %llu", nm[i], (unsigned long long)(fr.ph_us[i] / n));
            cz_tty_printf(tty, "\nback to back: %u, %llu us apart; waited %llu us per frame for the monitor; "
                               "at most %u us between yields\n",
                          fr.iv_n, (unsigned long long)(fr.iv_n ? fr.iv_us / fr.iv_n : 0),
                          (unsigned long long)(fr.wait_us / n), fr.run_max_us);
            fr.iv_us = fr.wait_us = 0;
            fr.iv_n = 0;
            fr.run_max_us = 0;
            memset(fr.ph_us, 0, sizeof fr.ph_us);
            fr.ph_px = 0;
            fr.ph_n = 0;
            cz_mutex_unlock(&wm_mx);
        } else if (strcmp(c, "next")) {
            cz_tty_printf(tty, "usage: wm [menu | next | max | full | min | move DX DY | size W H | close | ws [N] | send N [follow] | on | off |\n"
                               "           stats | bench | restart]\n");
            return 1;
        }
        return 0;
    }
    char sc[12];
    fmt_pct(sc, sizeof sc, wm.pct);
    cz_tty_printf(tty, "desktop: %dx%d logical, scale %s%s, buffer %dx%d, output %s, LCD mirror %s\n", wm.lw, wm.lh,
                  sc, wm.lowres ? " (low-res)" : "", wm.W, wm.H, wm.shown ? "on" : "off",
                  wm.lcd_mirror ? "on" : "off");
    if (wm.frac)
        cz_tty_printf(tty, "fractional: drawn at %dx into %dx%d, shrunk to %dx%d\n", wm.D, wm.W, wm.H, wm.out_w,
                      wm.out_h);
    if (wpp.px)
        cz_tty_printf(tty, "wallpaper: %dx%d, painted in %u ms\n", wpp.w, wpp.h, (unsigned)(wpp.build_us / 1000));
    else
        cz_tty_printf(tty, "wallpaper: plain\n");
    cz_tty_printf(tty, "frames: %u, %d buffer%s (%u flips), %llu us average, %llu us max, %llu window pixels copied\n",
                  fr.frames, wm.nbuf, wm.nbuf > 1 ? "s" : "", fr.flips,
                  (unsigned long long)(fr.frames ? fr.us / fr.frames : 0), (unsigned long long)fr.us_max,
                  (unsigned long long)wm.composed_px);
    if (ov.w)
        cz_tty_printf(tty, "picture over %s: %dx%d for %dx%d, by %s, %u frames (%u by layers)\n", ov.w->app ? ov.w->app->id : "?", ov.o.w, ov.o.h,
                      ov.o.dw, ov.o.dh, ov.hw ? "layers" : "the CPU", (unsigned)ov.frames, (unsigned)ov.hw_frames);
    cz_tty_printf(tty, "workspace %d of %d%s\n", wm.ws + 1, wm.nws, f ? "" : " (no window has the focus)");
    for (int i = wm.n - 1; i >= 0; i--) {
        wm_win_t *w = wm.order[i];
        cz_rect_t fr = frame_rect(w);
        cz_rect_t cr = client_rect(w), v = view_rect(w);
        char view[40] = "", app[24] = "";
        if (w->aw != APP_W || w->ah != APP_H)
            snprintf(app, sizeof app, " app %dx%d", w->aw, w->ah);
        if (memcmp(&cr, &v, sizeof v) || v.x1 - v.x0 != w->aw * w->k)     /* not simply k times the app */
            snprintf(view, sizeof view, " view %d,%d %dx%d", v.x0, v.y0, w->vw, w->vh);
        cz_tty_printf(tty, "%c %-10s %-20s %4d,%-4d %dx%d k=%d client %d,%d y0 %d ws %d%s%s%s%s%s\n",
                      w == wm.focus ? '*' : ' ', w->app ? w->app->id : "?", w->title, fr.x0, fr.y0,
                      fr.x1 - fr.x0, fr.y1 - fr.y0, w->k, cr.x0, cr.y0, app_y0(w), w->ws + 1,
                      w->maximized ? " max" : "", w->minimized ? " min" : "",
                      w->full ? " full" : "", view, app);
    }
    return 0;
}
CZ_SHELL_CMD(wm, "wm [menu|next|max|full|min|move DX DY|size W H|close|ws [N]|send N [follow]|on|off|stats|bench|restart] - the HDMI desktop: windows, workspaces, frames",
             cmd_wm);
