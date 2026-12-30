/* Overlays composited at present time (toast, OSD level bar, notification
 * banner) + the notification list.  The app frame buffer is never touched,
 * so nothing needs to be redrawn when an overlay disappears. */
#include "ui_priv.h"
#include <cz/ime_skk.h>
#include <cz/gfx.h>
#include <string.h>
#include <stdio.h>

#define BOTTOM_Y   (CZ_LCD_HEIGHT - 8)
#define MAX_NOTES  16

static struct {
    bool on;
    char msg[96];
    cz_rect_t r;
    u64 until;
} toast;

static struct {
    bool on;
    char label[24];
    int pct;
    cz_rect_t r;
    u64 until;
} osd;

static struct {
    bool on;
    char title[32], msg[96];
    cz_rect_t r;
    u64 until;
} banner;

/* the mouse cursor on the LCD (pointer.c) */
static struct {
    bool on;
    cz_rect_t r;
} cur;
static const char *const arrow[13] = {
    "X       ", "XX      ", "XoX     ", "XooX    ", "XoooX   ", "XooooX  ", "XoooooX ",
    "XooooooX", "XoooXXXX", "XoXoX   ", "XX XoX  ", "X  XoX  ", "    XX  ",
};

static cz_ui_notification_t notes[MAX_NOTES];
static int n_notes, n_unread;
static cz_timer_t ov_timer;
#ifdef CZ_IME_SKK
static const cz_ime_t *ime_owner;
static char ime_label[CZ_IME_CAP];
static cz_rect_t ime_bounds;
#endif

static void timer_cb(cz_timer_t *t, void *arg) { ui_post(UI_MF_OVERLAY); }

void ui_overlay_init(void) {}

int ui_notify_unread(void) { return n_unread; }

/* ---- drawing (target = composite buffer, clip = damaged region) ----------- */
static void draw_toast(const cz_theme_t *t)
{
    cz_rect_t r = toast.r;
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    cz_gfx_round_rect(r.x0, r.y0, w, h, h / 2, t->border, true);
    cz_gfx_round_rect(r.x0 + 1, r.y0 + 1, w - 2, h - 2, h / 2 - 1, t->panel, true);
    cz_gfx_text_fit(r.x0 + 12, r.y0 + (h - 16) / 2, toast.msg, w - 24, &cz_font_8x16, t->fg, t->fg);
}

static void draw_osd(const cz_theme_t *t)
{
    cz_rect_t r = osd.r;
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    cz_gfx_round_rect(r.x0, r.y0, w, h, 8, t->border, true);
    cz_gfx_round_rect(r.x0 + 1, r.y0 + 1, w - 2, h - 2, 7, t->panel, true);
    cz_gfx_text(r.x0 + 10, r.y0 + 5, osd.label, &cz_font_8x16, t->fg, t->fg);
    char pct[8];
    snprintf(pct, sizeof(pct), "%d%%", osd.pct);
    cz_gfx_text_right(r.x1 - 10, r.y0 + 5, pct, &cz_font_8x16, t->accent, t->accent);
    int bx = r.x0 + 10, by = r.y0 + h - 12, bw = w - 20;
    cz_gfx_round_rect(bx, by, bw, 6, 3, cz_color_blend(t->dim, t->panel, 90), true);
    int fw = bw * osd.pct / 100;
    if (fw > 0)
        cz_gfx_round_rect(bx, by, CZ_MAX(fw, 6), 6, 3, t->accent, true);
}

static void draw_banner(const cz_theme_t *t)
{
    cz_rect_t r = banner.r;
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    cz_gfx_round_rect(r.x0, r.y0, w, h, 6, t->accent, true);
    cz_gfx_round_rect(r.x0 + 1, r.y0 + 1, w - 2, h - 2, 5, t->panel, true);
    cz_gfx_fill_rect(r.x0 + 1, r.y0 + 5, 3, h - 10, t->accent);
    cz_gfx_text_fit(r.x0 + 10, r.y0 + 3, banner.title, w - 20, &cz_font_8x16, t->accent, t->accent);
    cz_gfx_text_fit(r.x0 + 10, r.y0 + 20, banner.msg, w - 20, &cz_font_8x16, t->fg, t->fg);
}

static void draw_cursor(void)
{
    for (int y = 0; y < (int)CZ_ARRAY_SIZE(arrow); y++)
        for (int x = 0; arrow[y][x]; x++)
            if (arrow[y][x] != ' ')
                cz_gfx_pixel(cur.r.x0 + x, cur.r.y0 + y, arrow[y][x] == 'X' ? CZ_BLACK : CZ_WHITE);
}

static void draw_all(const cz_rect_t *region)
{
    const cz_theme_t *t = cz_theme();
    if (toast.on)
        draw_toast(t);
    if (osd.on)
        draw_osd(t);
    if (banner.on)
        draw_banner(t);
#ifdef CZ_IME_SKK
    if (ime_owner) {
        cz_rect_t r = ime_bounds;
        cz_gfx_fill_rect(r.x0, r.y0, r.x1-r.x0, 18, t->panel);
        cz_gfx_hline(r.x0, r.y1-1, r.x1-r.x0, t->accent);
        cz_gfx_text_fit(r.x0+4, r.y0+1, ime_label, r.x1-r.x0-8, &cz_font_8x16, t->fg, t->fg);
    }
#endif
    if (cur.on)
        draw_cursor();
}

/* recompute the overlay bounds and re-arm the expiry timer */
static void set_bounds(void)
{
    cz_rect_t b = { 0, 0, 0, 0 };
#ifdef CZ_IME_SKK
    if (ime_owner) cz_rect_union(&b, &ime_bounds);
#endif
    if (toast.on) cz_rect_union(&b, &toast.r);
    if (osd.on) cz_rect_union(&b, &osd.r);
    if (banner.on) cz_rect_union(&b, &banner.r);
    if (cur.on) cz_rect_union(&b, &cur.r);
    /* changed content inside unchanged bounds must be repainted too */
    cz_gfx_set_overlay(cz_rect_empty(&b) ? NULL : draw_all, cz_rect_empty(&b) ? NULL : &b);
}

static void update(void)
{
    u64 next = ~0ULL;
    if (toast.on) next = CZ_MIN(next, toast.until);
    if (osd.on) next = CZ_MIN(next, osd.until);
    if (banner.on) next = CZ_MIN(next, banner.until);
    set_bounds();
    wm_overlay(toast.on ? toast.msg : NULL, osd.on ? osd.label : NULL, osd.pct);   /* HDMI desktop */
    cz_timer_stop(&ov_timer);
    if (next != ~0ULL) {
        u64 now = cz_time_ms();
        cz_timer_start(&ov_timer, next > now ? (u32)(next - now) : 1, 0, timer_cb, NULL);
    }
}

#ifdef CZ_IME_SKK
static int ime_x, ime_y, ime_height;

static void place_ime(int w)
{
    int x = CZ_CLAMP(ime_x - 4, 0, CZ_LCD_WIDTH - w);
    int y = ime_y >= 20 ? ime_y - 20 : ime_y + ime_height + 2;
    ime_bounds = cz_rect_xywh(x, CZ_CLAMP(y, 0, CZ_LCD_HEIGHT - 18), w, 18);
    update();
    wm_ime(ime_owner ? ime_label : NULL, ime_x, ime_y, ime_height);
    ui_post(UI_MF_PRESENT);
}

void cz_ime_cursor(const cz_ime_t *owner, int x, int y, int height)
{
    if (!owner || owner != ime_owner) return;
    if (x == ime_x && y == ime_y && height == ime_height) return;
    ime_x = x;
    ime_y = y;
    ime_height = height;
    place_ime(ime_bounds.x1 - ime_bounds.x0);
}

void cz_ime_overlay(const cz_ime_t *owner, const char *text)
{
    if (!text && owner && ime_owner != owner) return;
    if (!text && !ime_owner) return;
    ime_owner = text ? owner : NULL;
    strlcpy(ime_label, text ? text : "", sizeof(ime_label));
    int w = CZ_MIN(CZ_LCD_WIDTH, cz_gfx_text_width(ime_label, &cz_font_8x16) + 8);
    place_ime(w);
}
#endif

/* The cursor moves often: only the LCD overlay changes (no desktop, no
 * timers).  The bounds change marks the old and the new place dirty. */
void ui_overlay_cursor(bool on, int x, int y)
{
    cz_rect_t r = cz_rect_xywh(x, y, 8, (int)CZ_ARRAY_SIZE(arrow));
    if (on == cur.on && (!on || (r.x0 == cur.r.x0 && r.y0 == cur.r.y0)))
        return;
    cur.on = on;
    cur.r = r;
    set_bounds();
}

void ui_overlay_tick(void)
{
    u64 now = cz_time_ms();
    if (toast.on && now >= toast.until) toast.on = false;
    if (osd.on && now >= osd.until) osd.on = false;
    if (banner.on && now >= banner.until) banner.on = false;
    update();
}

void cz_ui_toast(const char *msg, int ms)
{
    CZ_LOGI("toast", "%s", msg ? msg : "");
    if (!cz_ui_running())
        return;
    strlcpy(toast.msg, msg ? msg : "", sizeof(toast.msg));
    int w = cz_gfx_text_width(toast.msg, &cz_font_8x16) + 24;
    w = CZ_CLAMP(w, 60, CZ_LCD_WIDTH - 16);
    int h = 24;
    toast.r = cz_rect_xywh((CZ_LCD_WIDTH - w) / 2, BOTTOM_Y - h, w, h);
    toast.until = cz_time_ms() + (u64)(ms > 0 ? ms : 1800);
    toast.on = true;
    osd.on = false;                 /* they share the bottom slot */
    update();
    ui_post(UI_MF_PRESENT);
}

void cz_ui_osd(const char *label, int percent, int ms)
{
    if (!cz_ui_running())
        return;
    strlcpy(osd.label, label ? label : "", sizeof(osd.label));
    osd.pct = CZ_CLAMP(percent, 0, 100);
    int w = 200, h = 38;
    osd.r = cz_rect_xywh((CZ_LCD_WIDTH - w) / 2, BOTTOM_Y - h, w, h);
    osd.until = cz_time_ms() + (u64)(ms > 0 ? ms : 1200);
    osd.on = true;
    toast.on = false;
    update();
    ui_post(UI_MF_PRESENT);
}

void cz_ui_notify(const char *title, const char *msg)
{
    CZ_LOGI("notify", "%s: %s", title ? title : "", msg ? msg : "");
    /* newest first */
    memmove(&notes[1], &notes[0], sizeof(notes[0]) * (MAX_NOTES - 1));
    strlcpy(notes[0].title, title ? title : "", sizeof(notes[0].title));
    strlcpy(notes[0].msg, msg ? msg : "", sizeof(notes[0].msg));
    notes[0].time = cz_wallclock();
    if (n_notes < MAX_NOTES)
        n_notes++;
    n_unread = CZ_MIN(n_unread + 1, MAX_NOTES);
    if (!cz_ui_running())
        return;
    strlcpy(banner.title, notes[0].title, sizeof(banner.title));
    strlcpy(banner.msg, notes[0].msg, sizeof(banner.msg));
    banner.r = cz_rect_xywh(8, CZ_UI_STATUSBAR_H + 4, CZ_LCD_WIDTH - 16, 39);
    banner.until = cz_time_ms() + 3500;
    banner.on = true;
    update();
    ui_post(UI_MF_PRESENT | UI_MF_STATUS);
}

int cz_ui_notifications(cz_ui_notification_t *out, int max)
{
    int n = CZ_MIN(max, n_notes);
    if (out && n > 0)
        memcpy(out, notes, sizeof(notes[0]) * (size_t)n);
    n_unread = 0;
    ui_post(UI_MF_STATUS);
    return n;
}

int cz_ui_notifications_unread(void) { return n_unread; }

void cz_ui_notifications_clear(void)
{
    n_notes = 0;
    n_unread = 0;
    ui_post(UI_MF_STATUS);
}
