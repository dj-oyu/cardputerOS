/* The tray of the HDMI desktop's taskbar: what the LCD's status bar
 * (statusbar.c) shows, in the same order and colours, from the same poll
 * (ui_status_get): keyboard layers, unread notifications, the player,
 * Bluetooth, wired LAN, WiFi bars (+ dBm with ui.status_rssi), the
 * battery (+ charging bolt, + volts with ui.status_volts) and the clock
 * (+ seconds with time.seconds, AM / PM).  Bars, boxes and the battery are
 * rectangles; the bolt, the play mark and the Bluetooth rune are shapes
 * rasterised once per desktop scale (4x4 samples a pixel), so all of it
 * stays sharp at 1x, 2x or a fractional scale. */
#include "wm_tray.h"
#include <cz/gfx.h>
#include <cz/vfont.h>
#include <cz/mem.h>
#include <stdio.h>
#include <string.h>

#define GAP 12                    /* logical pixels between two items */

typedef struct {
    float x, y;
} pt_t;

typedef struct {
    const pt_t *poly;             /* filled (even-odd) */
    int np;
    const pt_t *line;             /* stroked, round ends */
    int nl;
    float lw;
    int w, h;                     /* its box, logical pixels */
} shape_t;

static const pt_t bolt_p[] = { { 4.5f, 0.5f }, { 9.5f, 0.5f }, { 6.3f, 5.6f }, { 9.6f, 5.6f },
                               { 2.6f, 14.6f }, { 4.4f, 8.1f }, { 1.0f, 8.1f } };
static const pt_t play_p[] = { { 1.0f, 0.5f }, { 10.5f, 6.5f }, { 1.0f, 12.5f } };
static const pt_t bt_l[] = { { 1.3f, 3.8f }, { 7.6f, 10.1f }, { 4.4f, 13.3f },
                             { 4.4f, 0.7f }, { 7.6f, 3.9f }, { 1.3f, 10.2f } };

enum { SH_BOLT, SH_PLAY, SH_BT, SH_N };
static const shape_t shapes[SH_N] = {
    [SH_BOLT] = { bolt_p, CZ_ARRAY_SIZE(bolt_p), NULL, 0, 0, 10, 15 },
    [SH_PLAY] = { play_p, CZ_ARRAY_SIZE(play_p), NULL, 0, 0, 11, 13 },
    [SH_BT] = { NULL, 0, bt_l, CZ_ARRAY_SIZE(bt_l), 1.7f, 9, 14 },
};
static u8 *masks[SH_N];
static int mask_d;

static bool in_poly(const pt_t *p, int n, float x, float y)
{
    bool in = false;
    for (int i = 0, j = n - 1; i < n; j = i++)
        if ((p[i].y > y) != (p[j].y > y) && x < (p[j].x - p[i].x) * (y - p[i].y) / (p[j].y - p[i].y) + p[i].x)
            in = !in;
    return in;
}

static bool on_line(const pt_t *l, int n, float hw, float x, float y)
{
    for (int i = 0; i + 1 < n; i++) {
        float dx = l[i + 1].x - l[i].x, dy = l[i + 1].y - l[i].y;
        float t = ((x - l[i].x) * dx + (y - l[i].y) * dy) / (dx * dx + dy * dy);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float ex = l[i].x + t * dx - x, ey = l[i].y + t * dy - y;
        if (ex * ex + ey * ey <= hw * hw)
            return true;
    }
    return false;
}

void wm_tray_free(void)
{
    for (int i = 0; i < SH_N; i++) {
        cz_free(masks[i]);
        masks[i] = NULL;
    }
    mask_d = 0;
}

/* the coverage of shape i at scale d: (w * d) x (h * d) bytes */
static const u8 *mask(int i, int d)
{
    if (mask_d != d)
        wm_tray_free();
    mask_d = d;
    if (masks[i])
        return masks[i];
    const shape_t *s = &shapes[i];
    int aw = s->w * d, ah = s->h * d;
    u8 *m = cz_malloc((size_t)aw * ah);
    if (!m)
        return NULL;
    for (int y = 0; y < ah; y++)
        for (int x = 0; x < aw; x++) {
            int n = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float fx = ((float)x + (sx + 0.5f) / 4) / d, fy = ((float)y + (sy + 0.5f) / 4) / d;
                    n += (s->np && in_poly(s->poly, s->np, fx, fy)) ||
                         (s->nl && on_line(s->line, s->nl, s->lw / 2, fx, fy));
                }
            m[y * aw + x] = (u8)(n * 255 / 16);
        }
    masks[i] = m;
    return m;
}

/* shape i with its box's left edge at x, centred on row cy */
static void shape(int i, int x, int cy, int d, cz_color_t c)
{
    const shape_t *s = &shapes[i];
    const u8 *m = mask(i, d);
    if (m)
        cz_gfx_alpha_mask_scaled(x, cy - s->h / 2, s->w, s->h, m, s->w * d, s->h * d, c);
}

/* a keyboard layer tag ("FN", "SYM", ...) ending at xr; returns its left edge */
static int tag(int xr, int cy, const char *txt, cz_color_t bg, cz_color_t fg, bool draw)
{
    int w = cz_gfx_vtext_width(txt, CZ_VFONT_SANS_BOLD, 10) + 10;
    int x = xr - w;
    if (draw) {
        int th = cz_gfx_vtext_height(CZ_VFONT_SANS_BOLD, 10);
        cz_gfx_round_rect(x, cy - 8, w, 16, 4, bg, true);
        cz_gfx_vtext(x + 5, cy - th / 2, txt, CZ_VFONT_SANS_BOLD, 10, fg);
    }
    return x;
}

int wm_tray(int xr, int y, int h, const ui_status_t *s, int d, bool draw)
{
    const cz_theme_t *t = cz_theme();
    cz_color_t fg = t->bar_fg, bg = t->bar_bg;
    cz_color_t off = cz_color_blend(t->dim, bg, 110);
    int cy = y + h / 2;                              /* everything is centred on it */
    int ty = cy - cz_gfx_vtext_height(CZ_VFONT_SANS, 13) / 2;
    int ts = cy - cz_gfx_vtext_height(CZ_VFONT_SANS, 11) / 2 + 1;
    char b[24];
    int x = xr;

    /* clock; AM / PM smaller and dim at its right */
    if (s->hh >= 0 && !s->h24) {
        const char *ap = s->hh < 12 ? "AM" : "PM";
        x -= cz_gfx_vtext_width(ap, CZ_VFONT_SANS, 11);
        if (draw)
            cz_gfx_vtext(x, ts, ap, CZ_VFONT_SANS, 11, t->dim);
        x -= 4;
    }
    int h12 = (s->hh + 11) % 12 + 1;
    if (s->hh < 0)
        strcpy(b, s->secs ? "--:--:--" : "--:--");
    else if (s->secs && s->h24)
        snprintf(b, sizeof b, "%02d:%02d:%02d", s->hh, s->mm, s->ss);
    else if (s->secs)
        snprintf(b, sizeof b, "%d:%02d:%02d", h12, s->mm, s->ss);
    else if (s->h24)
        snprintf(b, sizeof b, "%02d:%02d", s->hh, s->mm);
    else
        snprintf(b, sizeof b, "%d:%02d", h12, s->mm);
    x -= cz_gfx_vtext_width(b, CZ_VFONT_SANS_BOLD, 13);
    if (draw)
        cz_gfx_vtext(x, ty, b, CZ_VFONT_SANS_BOLD, 13, fg);

    /* battery: (volts) (bolt) 80% [####]= */
    if (s->bat >= 0) {
        x -= GAP + 2;
        int bw = 22, bh = 12, bx = x - bw, by = cy - bh / 2;
        if (draw) {
            cz_color_t bc = s->charging ? t->ok : (s->bat <= 15 ? t->warn : fg);
            cz_gfx_rect(bx, by, bw, bh, fg);
            cz_gfx_fill_rect(bx + bw, by + 3, 2, bh - 6, fg);
            int fill = ((bw - 4) * s->bat + 50) / 100;
            if (s->bat > 0 && fill == 0)
                fill = 1;
            cz_gfx_fill_rect(bx + 2, by + 2, fill, bh - 4, bc);
        }
        x = bx - 5;
        snprintf(b, sizeof b, "%d%%", s->bat);
        x -= cz_gfx_vtext_width(b, CZ_VFONT_SANS, 13);
        if (draw)
            cz_gfx_vtext(x, ty, b, CZ_VFONT_SANS, 13, s->bat <= 15 && !s->charging ? t->warn : fg);
        if (s->charging) {
            x -= 3 + shapes[SH_BOLT].w;
            if (draw)
                shape(SH_BOLT, x, cy, d, t->ok);
        }
        if (s->cv >= 0) {
            snprintf(b, sizeof b, "%d.%02dV", s->cv / 100, s->cv % 100);
            x -= 6 + cz_gfx_vtext_width(b, CZ_VFONT_SANS, 11);
            if (draw)
                cz_gfx_vtext(x, ts, b, CZ_VFONT_SANS, 11, t->dim);
        }
    }

    /* WiFi: (dBm) bars; connecting: the first bar dim */
    if (s->wifi >= 0) {
        x -= GAP + 18;
        if (draw) {
            int on = s->wifi == 5 ? 1 : s->wifi;
            for (int i = 0; i < 4; i++) {
                int bh = 3 + 3 * i;
                cz_gfx_fill_rect(x + i * 5, cy + 6 - bh, 3, bh, i < on ? (s->wifi == 5 ? t->dim : fg) : off);
            }
        }
        if (s->rssi < 0) {
            snprintf(b, sizeof b, "%ddBm", s->rssi);
            x -= 5 + cz_gfx_vtext_width(b, CZ_VFONT_SANS, 11);
            if (draw)
                cz_gfx_vtext(x, ts, b, CZ_VFONT_SANS, 11, t->dim);
        }
    }

    /* wired LAN: one box over two */
    if (s->wired) {
        x -= GAP + 15;
        if (draw) {
            int iy = cy - 6;
            cz_gfx_fill_rect(x + 5, iy, 5, 4, fg);
            cz_gfx_fill_rect(x + 7, iy + 4, 1, 2, fg);
            cz_gfx_fill_rect(x + 2, iy + 6, 11, 1, fg);
            cz_gfx_fill_rect(x + 2, iy + 7, 1, 1, fg);
            cz_gfx_fill_rect(x + 12, iy + 7, 1, 1, fg);
            cz_gfx_fill_rect(x, iy + 8, 5, 4, fg);
            cz_gfx_fill_rect(x + 10, iy + 8, 5, 4, fg);
        }
    }

    /* Bluetooth: the accent while audio is connected */
    if (s->bt) {
        x -= GAP + shapes[SH_BT].w;
        if (draw)
            shape(SH_BT, x, cy, d, s->bt == 2 ? t->accent : fg);
    }

    /* the player */
    if (s->play == CZ_PLAYER_PLAYING) {
        x -= GAP + shapes[SH_PLAY].w;
        if (draw)
            shape(SH_PLAY, x, cy, d, t->accent);
    } else if (s->play == CZ_PLAYER_PAUSED) {
        x -= GAP + 9;
        if (draw) {
            cz_gfx_fill_rect(x, cy - 6, 3, 12, t->dim);
            cz_gfx_fill_rect(x + 6, cy - 6, 3, 12, t->dim);
        }
    }

    /* unread notifications */
    if (s->unread > 0) {
        x -= GAP + 7;
        if (draw)
            cz_gfx_circle(x + 3, cy, 3, t->accent, true);
    }

    /* keyboard layers: FN, SYM, CAPS or SHIFT (locked ones in the accent) */
    int k = s->kbd;
    if (k & (UI_KB_FN | UI_KB_SYM | UI_KB_CAPS | UI_KB_SHIFT))
        x -= GAP;
    if (k & UI_KB_FN)
        x = tag(x, cy, "FN", (k & UI_KB_FN_LOCK) ? t->accent : t->border, (k & UI_KB_FN_LOCK) ? CZ_BLACK : fg,
                draw) - 5;
    if (k & UI_KB_SYM)
        x = tag(x, cy, "SYM", (k & UI_KB_SYM_LOCK) ? t->accent : t->border, (k & UI_KB_SYM_LOCK) ? CZ_BLACK : fg,
                draw) - 5;
    if (k & UI_KB_CAPS)
        x = tag(x, cy, "CAPS", t->accent, CZ_BLACK, draw) - 5;
    else if (k & UI_KB_SHIFT)
        x = tag(x, cy, "SHIFT", t->border, fg, draw) - 5;
    if (k & (UI_KB_FN | UI_KB_SYM | UI_KB_CAPS | UI_KB_SHIFT))
        x += 5;
    return x;
}
