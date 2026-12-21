/* Status bar (12 px): title | kbd layers, notifications, play, BT, wired
 * LAN, WiFi (+ dBm), battery (+ volts), clock.  Polled once a second by the manager;
 * drawn (and thereby flushed) only when something visible changed.  With
 * seconds shown ("time.seconds") the manager polls right after each
 * wall-clock second (ui_status_align_ms), so they change on time.
 * "ui.status_rssi" / "ui.status_volts" add the link's signal in dBm and the
 * battery voltage: both come from the same polls as the bars and the
 * percentage (the CYW43 driver refreshes its RSSI at most every 5 s), so
 * they cost no extra wakeups. */
#include "ui_priv.h"
#include <cz/gfx.h>
#include <cz/hal.h>
#include <cz/input_kbd.h>
#include <string.h>
#include <stdio.h>

int  cz_keyboard_add_state_listener(cz_kbd_state_cb_t cb, void *arg) __attribute__((weak));
void cz_keyboard_get_state(cz_kbd_state_t *st) __attribute__((weak));

enum { KB_SHIFT = UI_KB_SHIFT, KB_CAPS = UI_KB_CAPS, KB_SYM = UI_KB_SYM, KB_FN = UI_KB_FN,
       KB_SYM_LOCK = UI_KB_SYM_LOCK, KB_FN_LOCK = UI_KB_FN_LOCK };

typedef struct {
    char title[40];
    int  hh, mm, ss;        /* -1: clock not set; ss 0 unless seconds are shown */
    bool h24, secs;
    int  bat;               /* -1 unknown */
    bool charging;
    int  cv;                /* battery voltage in 10 mV steps, -1 hidden */
    int  wifi;              /* -1 off, 0 not connected, 1..4 bars, 5 connecting */
    int  rssi;              /* dBm of the link, 0 hidden */
    bool wired;             /* the default route is wired Ethernet */
    int  bt;                /* 0 off, 1 on, 2 audio connected */
    int  play;              /* CZ_PLAYER_* */
    int  unread;
    u8   kbd;
    u16  theme_fg, theme_bg, theme_acc;   /* redraw after theme changes */
} sb_t;

static sb_t cur, drawn;
static bool valid, hidden;
static volatile u8 kbd_bits;

extern int ui_notify_unread(void);

/* ---- icons (1 bpp, MSB left) ---------------------------------------------- */
static const u8 ic_bt[8]    = { 0x20, 0x30, 0xA8, 0x70, 0x70, 0xA8, 0x30, 0x20 };          /* 5x8 */
static const u8 ic_play[7]  = { 0x80, 0xC0, 0xE0, 0xF0, 0xE0, 0xC0, 0x80 };                /* 4x7 */
static const u8 ic_pause[7] = { 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8, 0xD8 };                /* 5x7 */
static const u8 ic_bolt[8]  = { 0x10, 0x20, 0x60, 0xF8, 0x30, 0x20, 0x40, 0x00 };          /* 5x8 */
static const u8 ic_lan[16]  = { 0x0E, 0x00, 0x0E, 0x00, 0x0E, 0x00, 0x04, 0x00,           /* 11x8 */
                                0x7F, 0xC0, 0xE0, 0xE0, 0xE0, 0xE0, 0xE0, 0xE0 };

static void kbd_cb(const cz_kbd_state_t *st, void *arg)
{
    u8 b = 0;
    if (st->shift == CZ_KBD_LAYER_LOCKED)
        b |= KB_CAPS;
    else if (st->shift != CZ_KBD_LAYER_OFF)
        b |= KB_SHIFT;
    if (st->sym != CZ_KBD_LAYER_OFF)
        b |= KB_SYM | (st->sym == CZ_KBD_LAYER_LOCKED ? KB_SYM_LOCK : 0);
    if (st->fn != CZ_KBD_LAYER_OFF)
        b |= KB_FN | (st->fn == CZ_KBD_LAYER_LOCKED ? KB_FN_LOCK : 0);
    if (b != kbd_bits) {
        kbd_bits = b;
        ui_post(UI_MF_STATUS);
    }
}

void ui_status_init(void)
{
    memset(&cur, 0, sizeof(cur));
    cur.hh = cur.mm = -1;
    cur.bat = -1;
    cur.wifi = -1;
    if (UI_HAVE(cz_keyboard_add_state_listener))
        cz_keyboard_add_state_listener(kbd_cb, NULL);
    if (UI_HAVE(cz_keyboard_get_state)) {
        cz_kbd_state_t st;
        cz_keyboard_get_state(&st);
        kbd_cb(&st, NULL);
    }
}

void ui_status_hidden(bool h)
{
    hidden = h;
    valid = false;
}

static int wifi_bars(int rssi)
{
    if (rssi >= -55) return 4;
    if (rssi >= -66) return 3;
    if (rssi >= -77) return 2;
    return 1;
}

/* poll all sources (may block briefly, e.g. fuel gauge over I2C) */
static void poll(void)
{
    i64 now = cz_wallclock();
    if (now >= 1577836800) {          /* 2020-01-01: the clock is set */
        i64 local = now + (i64)cz_setting_get_int("time.tz_offset_min", cz_setting_get_int("time.tz_min", 0)) * 60;
        i64 day = ((local % 86400) + 86400) % 86400;
        cur.hh = (int)(day / 3600);
        cur.mm = (int)(day / 60 % 60);
        cur.ss = (int)(day % 60);
    } else {
        cur.hh = cur.mm = -1;
        cur.ss = 0;
    }
    cur.h24 = cz_setting_get_int("time.24h", 1) != 0;
    cur.secs = cz_setting_get_int("time.seconds", 0) != 0;
    if (!cur.secs)
        cur.ss = 0;                   /* no redraw every second when they are hidden */

    cz_battery_t b;
    cur.cv = -1;
    if (cz_battery_get(&b) == 0 && b.percent >= 0) {
        cur.bat = CZ_CLAMP(b.percent, 0, 100);
        cur.charging = b.charging;
        if (b.millivolts > 0 && cz_setting_get_int("ui.status_volts", 0))
            cur.cv = (b.millivolts + 5) / 10;      /* 10 mV: no redraw for every mV of noise */
    } else {
        cur.bat = -1;
        cur.charging = false;
    }

    cur.wifi = -1;
    cur.rssi = 0;
    if (UI_HAVE(cz_wifi_status)) {
        cz_wifi_status_t ws;
        memset(&ws, 0, sizeof(ws));
        if (cz_wifi_status(&ws) == 0) {
            switch (ws.state) {
            case CZ_WIFI_OFF: cur.wifi = -1; break;
            case CZ_WIFI_CONNECTED:
                cur.wifi = wifi_bars(ws.rssi);
                if (ws.rssi < 0 && cz_setting_get_int("ui.status_rssi", 0))
                    cur.rssi = ws.rssi;
                break;
            case CZ_WIFI_CONNECTING: cur.wifi = 5; break;
            default: cur.wifi = 0; break;
            }
        }
    }
    cur.wired = false;
    if (UI_HAVE(cz_net_info)) {
        cz_netinfo_t ni;
        cur.wired = cz_net_info(&ni) == 0 && ni.wired && ni.up && ni.has_ip;
    }
    cur.bt = 0;
    if (UI_HAVE(cz_bt_state) && cz_bt_state() != CZ_BT_OFF) {
        cur.bt = 1;
        if (UI_HAVE(cz_bt_audio_active) && cz_bt_audio_active())
            cur.bt = 2;
    }
    cur.play = CZ_PLAYER_STOPPED;
    if (UI_HAVE(cz_player_status)) {
        static cz_player_status_t ps;
        cz_player_status(&ps);
        cur.play = ps.state;
    }
}

static void gather_fast(void)
{
    const cz_theme_t *t = cz_theme();
    cur.unread = ui_notify_unread();
    cur.kbd = kbd_bits;
    cur.theme_fg = t->bar_fg;
    cur.theme_bg = t->bar_bg;
    cur.theme_acc = t->accent;
}

static int draw_tag(int xr, const char *txt, cz_color_t bg, cz_color_t fg)
{
    int w = cz_gfx_text_width(txt, &cz_font_5x7) + 4;
    int x = xr - w;
    cz_gfx_round_rect(x, 2, w, 9, 2, bg, true);
    cz_gfx_text(x + 2, 3, txt, &cz_font_5x7, fg, fg);
    return x;
}

static void draw(void)
{
    const cz_theme_t *t = cz_theme();
    const sb_t *s = &cur;
    cz_gfx_state_t st;
    cz_gfx_save(&st);
    cz_gfx_set_target(NULL);
    cz_gfx_set_limit(NULL);
    cz_rect_t bar = cz_rect_xywh(0, 0, CZ_LCD_WIDTH, CZ_UI_STATUSBAR_H);
    cz_gfx_set_clip(&bar);

    cz_color_t bg = t->bar_bg, fg = t->bar_fg;
    cz_color_t off = cz_color_blend(t->dim, bg, 110);
    cz_gfx_fill_rect(0, 0, CZ_LCD_WIDTH, CZ_UI_STATUSBAR_H - 1, bg);
    cz_gfx_hline(0, CZ_UI_STATUSBAR_H - 1, CZ_LCD_WIDTH, cz_color_blend(t->border, bg, 160));

    int x = CZ_LCD_WIDTH - 4;
    /* clock */
    char clk[12];
    int h12 = (s->hh + 11) % 12 + 1;
    if (s->hh < 0)
        strcpy(clk, s->secs ? "--:--:--" : "--:--");
    else if (s->secs && s->h24)
        snprintf(clk, sizeof(clk), "%02d:%02d:%02d", s->hh, s->mm, s->ss);
    else if (s->secs)
        snprintf(clk, sizeof(clk), "%d:%02d:%02d", h12, s->mm, s->ss);
    else if (s->h24)
        snprintf(clk, sizeof(clk), "%02d:%02d", s->hh, s->mm);
    else
        snprintf(clk, sizeof(clk), "%d:%02d", h12, s->mm);
    if (s->hh >= 0 && !s->h24)
        x = cz_gfx_text_right(x, 3, s->hh < 12 ? "AM" : "PM", &cz_font_5x7, t->dim, t->dim) - 2;
    x = cz_gfx_text_right(x, 2, clk, &cz_font_6x8, fg, fg) - 7;

    /* battery: [####]= 80% */
    if (s->bat >= 0) {
        cz_color_t bc = s->charging ? t->ok : (s->bat <= 15 ? t->warn : fg);
        int bx = x - 15;
        cz_gfx_rect(bx, 2, 13, 8, fg);
        cz_gfx_fill_rect(bx + 13, 4, 2, 4, fg);
        int fill = (9 * s->bat + 50) / 100;
        if (s->bat > 0 && fill == 0)
            fill = 1;
        cz_gfx_fill_rect(bx + 2, 4, fill, 4, bc);
        char pct[8];
        snprintf(pct, sizeof(pct), "%d%%", s->bat);
        x = cz_gfx_text_right(bx - 3, 3, pct, &cz_font_5x7, s->bat <= 15 && !s->charging ? t->warn : fg,
                              s->bat <= 15 && !s->charging ? t->warn : fg);
        if (s->charging) {
            x -= 6;
            cz_gfx_bitmap1(x, 2, 5, 8, ic_bolt, t->ok, bg, true);
        }
        if (s->cv >= 0) {
            char v[12];
            snprintf(v, sizeof(v), "%d.%02dV", s->cv / 100, s->cv % 100);
            x = cz_gfx_text_right(x - 4, 3, v, &cz_font_5x7, t->dim, t->dim);
        }
        x -= 7;
    }

    /* wifi bars */
    if (s->wifi >= 0) {
        int wx = x - 11;
        int on = s->wifi == 5 ? 1 : s->wifi;
        for (int i = 0; i < 4; i++) {
            int h = 2 + 2 * i;
            cz_gfx_fill_rect(wx + i * 3, 10 - h, 2, h, i < on ? (s->wifi == 5 ? t->dim : fg) : off);
        }
        x = wx - 6;
        if (s->rssi < 0) {
            char d[12];
            snprintf(d, sizeof(d), "%ddBm", s->rssi);
            x = cz_gfx_text_right(wx - 3, 3, d, &cz_font_5x7, t->dim, t->dim) - 6;
        }
    }
    /* wired LAN */
    if (s->wired) {
        cz_gfx_bitmap1(x - 11, 2, 11, 8, ic_lan, fg, bg, true);
        x -= 11 + 6;
    }
    /* bluetooth */
    if (s->bt) {
        cz_gfx_bitmap1(x - 5, 2, 5, 8, ic_bt, s->bt == 2 ? t->accent : fg, bg, true);
        x -= 5 + 6;
    }
    /* player */
    if (s->play == CZ_PLAYER_PLAYING) {
        cz_gfx_bitmap1(x - 4, 3, 4, 7, ic_play, t->accent, bg, true);
        x -= 4 + 6;
    } else if (s->play == CZ_PLAYER_PAUSED) {
        cz_gfx_bitmap1(x - 5, 3, 5, 7, ic_pause, t->dim, bg, true);
        x -= 5 + 6;
    }
    /* unread notifications */
    if (s->unread > 0) {
        cz_gfx_circle(x - 3, 6, 2, t->accent, true);
        x -= 5 + 5;
    }
    /* keyboard layers */
    if (s->kbd & KB_FN)
        x = draw_tag(x, "FN", (s->kbd & KB_FN_LOCK) ? t->accent : t->border,
                     (s->kbd & KB_FN_LOCK) ? CZ_BLACK : fg) - 3;
    if (s->kbd & KB_SYM)
        x = draw_tag(x, "SYM", (s->kbd & KB_SYM_LOCK) ? t->accent : t->border,
                     (s->kbd & KB_SYM_LOCK) ? CZ_BLACK : fg) - 3;
    if (s->kbd & KB_CAPS)
        x = draw_tag(x, "CAPS", t->accent, CZ_BLACK) - 3;
    else if (s->kbd & KB_SHIFT)
        x = draw_tag(x, "SHIFT", t->border, fg) - 3;

    /* title */
    if (s->title[0])
        cz_gfx_text_fit(4, 2, s->title, x - 8, &cz_font_6x8, fg, fg);

    cz_gfx_restore(&st);
}

static bool draw_if_changed(bool force)
{
    gather_fast();
    if (hidden)
        return false;
    if (!force && valid && memcmp(&cur, &drawn, sizeof(cur)) == 0)
        return false;
    draw();
    drawn = cur;
    valid = true;
    return true;
}

/* The status bar is on the LCD, whatever context the caller draws into
 * (an app in a desktop window calls this through cz_ui_set_fullscreen). */
static bool draw_lcd(bool force)
{
    cz_gfx_ctx_t *prev = cz_gfx_ctx_bind(NULL, NULL);
    bool r = draw_if_changed(force);
    cz_gfx_ctx_bind(NULL, prev);
    return r;
}

bool ui_status_refresh(bool force)
{
    poll();
    return draw_lcd(force);
}

void ui_status_get(ui_status_t *o)
{
    memset(o, 0, sizeof(*o));          /* the desktop memcmp()s it: no stray padding */
    o->hh = cur.hh;
    o->mm = cur.mm;
    o->ss = cur.ss;
    o->h24 = cur.h24;
    o->secs = cur.secs;
    o->bat = cur.bat;
    o->charging = cur.charging;
    o->cv = cur.cv;
    o->wifi = cur.wifi;
    o->rssi = cur.rssi;
    o->wired = cur.wired;
    o->bt = cur.bt;
    o->play = cur.play;
    o->unread = cur.unread;
    o->kbd = cur.kbd;
}

int ui_status_align_ms(void)
{
    if (!cur.secs || cur.hh < 0)
        return 0;
    i64 us = cz_wallclock_us();
    return (int)((1000000 - us % 1000000) / 1000) + 2;
}

void ui_status_set_title(const char *title)
{
    strlcpy(cur.title, title ? title : "", sizeof(cur.title));
    draw_lcd(false);
}

void cz_ui_statusbar_draw(void)
{
    ui_status_refresh(true);
}
