/* CZ_ZCLAW uses a two-pane list with a status panel and Tab for Sora.
 * Classic home screen with a big clock, date, WiFi/IP + battery line and a
 * carousel of app tiles (owner: apps).
 *
 * Keys: Left/Right (also Up/Down, Tab) move, Enter/Space launches, a letter
 * jumps to the next app whose title starts with it (F Z X C arrive as arrows
 * without Fn, see cz_ui_set_text_input: Aa + letter jumps).  The selection survives
 * app switches (static state).  Redraws only what changed: the clock once a
 * minute (just the seconds once a second when Settings > Date & time > Show
 * seconds is on), the status line when its text changes (polled every 5 s).
 * Clock updates are timed to the wall-clock second, not to the poll.      */
#include <cz/kernel.h>
#include <cz/ui.h>
#ifdef CZ_OXIDE_SHELL
#include <cz/jsapp.h>
#endif
#include <cz/elfapp.h>
#include <cz/gfx.h>
#include <cz/hal.h>
#include <cz/net.h>
#include <cz/wireless.h>
#include <cz/wifi_manager.h>
#include <cz/services.h>
#include <string.h>
#include <stdio.h>
#include "appkit.h"
#include "assets.h"

#define MAX_APPS   80             /* built-in + ELF apps (cz_app_register allows 32) */
#define SLOT_W     64
#define TILE       44
#define TILE_SEL   52
#define CAR_Y      84          /* top of the carousel band */
#define CAR_H      60
#define CAR_CY     (CAR_Y + CAR_H / 2)
#define LABEL_Y    146
#define CLOCK_X    14
#define CLOCK_X_SEC 8          /* with seconds: room for them before INFO_X */
#define CLOCK_Y    18
#define INFO_X     156
#define STATUS_POLL_MS 5000

static const cz_app_t *apps[MAX_APPS];
static int napps;
static const cz_app_t *last_sel;       /* remembered across launches */

static struct {
    int  sel;
    char clock[12];                    /* drawn clock text */
    char ampm[4];
    char secs[4];                      /* "07" when seconds are shown, else "" */
    int  secs_x, secs_y;               /* where draw_clock put them */
    const cz_font_t *secs_font;
    char date1[32], date2[32];
    char net[64], bat[32];
    int  bars, bat_pct;
    bool bat_chg, net_on, wired;
    u64  next_status_ms;
} st;

static const cz_theme_t *T(void) { return cz_theme(); }

#ifdef CZ_ZCLAW
static bool split;
static int home_rank(const cz_app_t *a)
{
    static const char *const first[]={"tour","files","terminal","zcode","czgit","music","settings","about"};
    for (size_t i=0;i<CZ_ARRAY_SIZE(first);i++)
        if (!strcmp(a->id,first[i])) return (int)i;
    return (int)CZ_ARRAY_SIZE(first);
}
#endif

/* ----------------------------------------------------------- app list ---- */
static int app_cmp(const cz_app_t *a, const cz_app_t *b)
{
#ifdef CZ_ZCLAW
    if (split && home_rank(a)!=home_rank(b)) return home_rank(a)-home_rank(b);
#endif
    if (a->order != b->order)
        return a->order < b->order ? -1 : 1;
    return ak_natcmp(a->title ? a->title : a->id, b->title ? b->title : b->id);
}

static u32 apps_gen;                    /* cz_app_generation() of the list */

static void collect_apps(void)
{
    apps_gen = cz_app_generation();
    napps = 0;
    int n = cz_app_count();
    for (int i = 0; i < n && napps < MAX_APPS; i++) {
        const cz_app_t *a = cz_app_get(i);
        if (!cz_app_listed(a))
            continue;
        /* insertion sort by order, then title */
        int j = napps++;
        while (j > 0 && app_cmp(a, apps[j - 1]) < 0) {
            apps[j] = apps[j - 1];
            j--;
        }
        apps[j] = a;
    }
#ifdef CZ_OXIDE_SHELL
    /* Only scan names and stat main.js. Never run scripts at boot. */
    napps += cz_jsapp_scan(apps+napps,MAX_APPS-napps);
#endif
    st.sel = 0;
    for (int i = 0; i < napps; i++)
        if (apps[i] == last_sel)
            st.sel = i;
}

static const char *app_title(const cz_app_t *a)
{
    return a->title && a->title[0] ? a->title : a->id;
}

/* ------------------------------------------------------------- tiles ----- */
static cz_color_t tile_color(const cz_app_t *a)
{
    static const cz_color_t palette[] = {
        CZ_RGB(52, 120, 246), CZ_RGB(255, 149, 0), CZ_RGB(52, 199, 89), CZ_RGB(175, 82, 222),
        CZ_RGB(255, 59, 48), CZ_RGB(90, 200, 250), CZ_RGB(255, 204, 0), CZ_RGB(142, 142, 147),
    };
    if (a->color)
        return a->color;
    u32 h = 5381;
    for (const char *s = a->id; *s; s++)
        h = h * 33 + (u8)*s;
    return palette[h % CZ_ARRAY_SIZE(palette)];
}

static const u8 *builtin_icon(const char *id)
{
    static const struct { const char *alias, *icon; } aliases[] = {
        { "sshclient", "ssh" }, { "sshd", "ssh" }, { "term", "terminal" }, { "shell", "terminal" },
        { "player", "music" }, { "filemanager", "files" }, { "sysinfo", "system" }, { "monitor", "system" },
        { "bt", "bluetooth" }, { "net", "globe" }, { "browser", "globe" }, { "clock", "clock" },
        { "about", "system" }, { "games", "game" }, { "snake", "game" }, { "tetris", "game" },
    };
    const char *name = id;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(aliases); i++)
        if (!strcmp(id, aliases[i].alias)) {
            name = aliases[i].icon;
            break;
        }
    for (int i = 0; i < lx_icon_count; i++)
        if (!strcmp(lx_icons[i].name, name))
            return lx_icons[i].alpha;
    return NULL;
}

cz_color_t cz_app_tile_color(const cz_app_t *a) { return tile_color(a); }
const u8 *cz_app_icon_mask(const cz_app_t *a) { return a ? builtin_icon(a->id) : NULL; }

/* Glyph from a monospace font scaled by s (used when an app has no icon). */
static void big_glyph(int x, int y, char ch, int s, cz_color_t c)
{
    const cz_font_t *f = &cz_font_8x16;
    u32 cp = (u8)ch;
    const u8 *bits = NULL;
    u8 gw = f->width;
    if (f->glyph)
        bits = f->glyph(f, cp, &gw);
    else if (f->bitmap && cp >= f->first && cp <= f->last)
        bits = f->bitmap + (cp - f->first) * f->height * ((f->width + 7) / 8);
    if (!bits) {
        cz_gfx_glyph(x, y, cp, f, c, c);
        return;
    }
    int stride = (gw + 7) / 8;
    for (int r = 0; r < f->height; r++)
        for (int col = 0; col < gw; col++)
            if (bits[r * stride + col / 8] & (0x80 >> (col % 8)))
                cz_gfx_fill_rect(x + col * s, y + r * s, s, s, c);
}

static void draw_tile(const cz_app_t *a, int cx, int cy, bool sel, bool faded)
{
    const cz_theme_t *t = T();
    int sz = sel ? TILE_SEL : TILE;
    int x = cx - sz / 2, y = cy - sz / 2;
    cz_color_t col = tile_color(a);
    if (faded)
        col = ak_blend(col, t->bg, 120);
    if (sel)
        cz_gfx_round_rect(x - 3, y - 3, sz + 6, sz + 6, 14, t->accent, true);
    if (sel)
        cz_gfx_round_rect(x - 1, y - 1, sz + 2, sz + 2, 12, t->bg, true);
    cz_gfx_round_rect(x, y, sz, sz, 11, col, true);
    int ix = cx - LX_ICON_SIZE / 2, iy = cy - LX_ICON_SIZE / 2;
    const u8 *mask;
    cz_color_t fg = faded ? ak_blend(CZ_WHITE, col, 170) : CZ_WHITE;
    if (a->icon) {
        cz_gfx_blit_key(ix, iy, LX_ICON_SIZE, LX_ICON_SIZE, a->icon, 0xF81F);
    } else if ((mask = builtin_icon(a->id))) {
        ak_draw_alpha(ix, iy, LX_ICON_SIZE, LX_ICON_SIZE, mask, fg, col);
    } else {
        char g = a->glyph ? a->glyph : app_title(a)[0];
        if (g >= 'a' && g <= 'z')
            g -= 32;
        big_glyph(cx - 8, cy - 16, g, 2, fg);
    }
}

static void draw_carousel(void)
{
    const cz_theme_t *t = T();
    cz_gfx_fill_rect(0, CAR_Y - 4, CZ_LCD_WIDTH, CZ_LCD_HEIGHT - (CAR_Y - 4), t->bg);
    if (napps == 0) {
        cz_gfx_text_center(CAR_CY - 8, "No apps installed", &cz_font_8x16, t->dim, t->bg);
        return;
    }
    bool wrap = napps >= 5;
    for (int off = -2; off <= 2; off++) {
        int i = st.sel + off;
        if (wrap)
            i = ((i % napps) + napps) % napps;
        else if (i < 0 || i >= napps)
            continue;
        draw_tile(apps[i], CZ_LCD_WIDTH / 2 + off * SLOT_W, CAR_CY, off == 0, off < -1 || off > 1);
    }
    const char *title = app_title(apps[st.sel]);
    cz_gfx_text_center(LABEL_Y, title, &cz_font_8x16, t->fg, t->bg);
    /* position dots */
    if (napps > 1 && napps <= 24) {
        int dw = 6, x0 = (CZ_LCD_WIDTH - napps * dw) / 2;
        for (int i = 0; i < napps; i++)
            cz_gfx_fill_rect(x0 + i * dw + 2, 165, 2, 2, i == st.sel ? t->accent : ak_blend(t->dim, t->bg, 100));
    }
}

/* ---------------------------------------------------------- clock/info --- */
/* Clock glyph cells already contain their side bearings: place them edge to
 * edge.  Characters without a glyph are skipped. */
static const lx_glyph_t *big_glyph_of(char ch)
{
    for (int i = 0; i < lx_digit_count; i++)
        if (lx_digits[i].ch == ch)
            return &lx_digits[i];
    return NULL;
}

static void draw_big_text(int x, int y, const char *s, cz_color_t fg, cz_color_t bg)
{
    for (; *s; s++) {
        const lx_glyph_t *g = big_glyph_of(*s);
        if (g) {
            ak_draw_alpha(x, y, g->width, LX_DIGIT_H, g->alpha, fg, bg);
            x += g->width;
        }
    }
}

static int big_text_width(const char *s)
{
    int w = 0;
    for (; *s; s++) {
        const lx_glyph_t *g = big_glyph_of(*s);
        if (g)
            w += g->width;
    }
    return w;
}

/* Recompute the clock strings; returns what changed (CLK_*). */
enum { CLK_ALL = 1, CLK_SECS = 2 };

static int update_clock(void)
{
    char clock[12], ampm[4] = "", secs[4] = "", d1[32], d2[32];
    if (!ak_time_valid()) {
        snprintf(clock, sizeof clock, "--:--");
        snprintf(d1, sizeof d1, "Clock not set");
        snprintf(d2, sizeof d2, "Settings > Date & Time");
    } else {
        ak_tm_t tm;
        ak_time_split(ak_local_time(), &tm);
        if (ak_clock_24h()) {
            snprintf(clock, sizeof clock, "%02d:%02d", tm.hour, tm.min);
        } else {
            int h = tm.hour % 12;
            snprintf(clock, sizeof clock, "%d:%02d", h ? h : 12, tm.min);
            snprintf(ampm, sizeof ampm, "%s", tm.hour < 12 ? "AM" : "PM");
        }
        if (ak_clock_seconds())
            snprintf(secs, sizeof secs, "%02d", tm.sec);
        snprintf(d1, sizeof d1, "%s", ak_wday_name(tm.wday, true));
        snprintf(d2, sizeof d2, "%d %s %d", tm.mday, ak_month_name(tm.mon, true), tm.year);
    }
    int ch = 0;
    if (strcmp(clock, st.clock) || strcmp(ampm, st.ampm) || strcmp(d1, st.date1) || strcmp(d2, st.date2) ||
        !secs[0] != !st.secs[0])       /* seconds switched on/off: the layout changes */
        ch = CLK_ALL;
    else if (strcmp(secs, st.secs))
        ch = CLK_SECS;
    strcpy(st.clock, clock);
    strcpy(st.ampm, ampm);
    strcpy(st.secs, secs);
    strcpy(st.date1, d1);
    strcpy(st.date2, d2);
    return ch;
}

/* Only the seconds (once a second): a few hundred pixels, not the clock. */
static void draw_secs(void)
{
    const cz_theme_t *t = T();
    const cz_font_t *f = st.secs_font;
    cz_gfx_fill_rect(st.secs_x, st.secs_y, cz_gfx_text_width("00", f), f->height, t->bg);
    cz_gfx_text(st.secs_x, st.secs_y, st.secs, f, t->dim, t->bg);
}

/* First row of the capitals in a font's cell (Spleen 2, ProggyClean 3). */
static int cap_top(const cz_font_t *f)
{
    cz_glyph_t g;
    if (cz_font_lookup(f, 'H', &g) && g.bits) {
        int stride = (g.w + 7) / 8;
        for (int r = 0; r < g.h; r++)
            for (int b = 0; b < stride; b++)
                if (g.bits[r * stride + b])
                    return r + g.dy;
    }
    return 2;
}

static void draw_clock(void)
{
    const cz_theme_t *t = T();
    int right = INFO_X - 4;
    int x = st.secs[0] ? CLOCK_X_SEC : CLOCK_X;
    int base = CLOCK_Y + LX_DIGIT_BASE;          /* baseline of the digits */
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, right, CAR_Y - 4 - CZ_UI_APP_Y, t->bg);
    draw_big_text(x, CLOCK_Y, st.clock, t->fg, t->bg);
    /* Right of the digits: AM/PM on their baseline, or with seconds the
     * seconds on the baseline and AM/PM level with the top of the digits
     * (the clock glyphs are 40 px tall, on rows 2..41; the font's capitals
     * start at cap_top()).  The small font if the UI font does not fit. */
    int ax = x + big_text_width(st.clock) + 3;
    const cz_font_t *f = &cz_font_8x16;
    int w = CZ_MAX(cz_gfx_text_width(st.ampm, f), st.secs[0] ? cz_gfx_text_width("00", f) : 0);
    if (ax + w > right)
        f = &cz_font_6x8;
    if (st.secs[0]) {
        st.secs_font = f;
        st.secs_x = ax;
        st.secs_y = base - f->baseline;
        draw_secs();
        if (st.ampm[0])
            cz_gfx_text(ax, base - 40 - cap_top(f), st.ampm, f, t->dim, t->bg);
    } else if (st.ampm[0]) {
        cz_gfx_text(ax, base - f->baseline, st.ampm, f, t->dim, t->bg);
    }
    cz_gfx_fill_rect(INFO_X, CZ_UI_APP_Y, CZ_LCD_WIDTH - INFO_X, 40, t->bg);
    ak_text_fit(INFO_X, 18, st.date1, CZ_LCD_WIDTH - INFO_X - 6, &cz_font_8x16, t->fg, t->bg);
    ak_text_fit(INFO_X, 36, st.date2, CZ_LCD_WIDTH - INFO_X - 6, &cz_font_8x16, t->dim, t->bg);
}

/* The network line (draw_status): icon, then text in the 6x8 font. */
#define NET_TX (INFO_X + 27)
#define NET_W  (CZ_LCD_WIDTH - NET_TX - 4)

static bool net_fits(const char *label, const char *ip)
{
    const cz_font_t *f = &cz_font_6x8;
    return cz_gfx_text_width(label, f) + cz_gfx_text_width("  ", f) + cz_gfx_text_width(ip, f) <= NET_W;
}

/* "label  address": shorten the label (a long SSID), never the address. */
static void net_text(char *out, size_t n, const char *label, const char *ip)
{
    char lb[40];
    const char *l = label;
    for (int chars = (int)strlen(label) - 1; !net_fits(l, ip); chars--) {
        if (chars < 4) {
            snprintf(out, n, "%s", ip);
            return;
        }
        ak_fit(lb, sizeof lb, label, chars);
        l = lb;
    }
    snprintf(out, n, "%s  %s", l, ip);
}

static bool update_status(void)
{
    char net[64], bat[32];
    int bars = -1, pct = -1;
    bool chg = false, on = false;
    /* WiFi / IP */
    char ip[AK_IP_STR];
    bool have_ip = ak_ip_string(ip, sizeof ip);
    if (have_ip && strchr(ip, ':'))          /* too long for the line */
        strlcpy(ip, "IPv6", sizeof ip);
    cz_wifi_status_t ws = { 0 };
    bool have_wifi = false;
    if (AK_HAVE(cz_wifi_has_backend) && !cz_wifi_has_backend()) {
        have_wifi = false;
    } else if (AK_HAVE(cz_wifi_status)) {
        have_wifi = cz_wifi_status(&ws) >= 0;   /* never blocks (wifi_manager) */
    }
    bool wired = have_ip && ak_net_wired();
    if (wired) {                      /* the default route: see cz_net_info */
        on = true;
        bars = 4;
        net_text(net, sizeof net, net_fits("Wired LAN", ip) ? "Wired LAN" : "Wired", ip);
    } else if (have_wifi && ws.state == CZ_WIFI_CONNECTED) {
        on = true;
        bars = ak_rssi_bars(ws.rssi);
#ifdef CZ_ZCLAW
        /* The split panel scrolls the complete name. net_text() reserves
         * space for an IP address on the classic home screen. */
        if (split && ws.ssid[0])
            strlcpy(net, ws.ssid, sizeof net);
        else
#endif
        if (have_ip)
            net_text(net, sizeof net, ws.ssid, ip);
        else
            snprintf(net, sizeof net, "%s  (no IP yet)", ws.ssid);
    } else if (have_ip) {
        on = true;
        bars = 4;
        net_text(net, sizeof net, "Network", ip);
    } else if (have_wifi && ws.state == CZ_WIFI_CONNECTING) {
        bars = 0;
        snprintf(net, sizeof net, "Connecting...");
    } else if (have_wifi && ws.state != CZ_WIFI_OFF) {
        bars = 0;
        snprintf(net, sizeof net, "WiFi not connected");
    } else {
        bars = 0;
        snprintf(net, sizeof net, have_wifi ? "WiFi off" : "No network");
    }
    /* battery */
    cz_battery_t b = { .percent = -1, .millivolts = -1 };
    if (AK_HAVE(cz_battery_get) && cz_battery_get(&b) >= 0 && b.percent >= 0) {
        pct = b.percent;
        chg = b.charging;
        if (b.charging)
            snprintf(bat, sizeof bat, "%d%%  charging", b.percent);
        else if (b.external_power)
            snprintf(bat, sizeof bat, "%d%%  plugged in", b.percent);
        else
            snprintf(bat, sizeof bat, "%d%%", b.percent);
    } else {
        snprintf(bat, sizeof bat, "Battery n/a");
    }
    bool ch = strcmp(net, st.net) || strcmp(bat, st.bat) || bars != st.bars || pct != st.bat_pct ||
              chg != st.bat_chg || on != st.net_on || wired != st.wired;
    strcpy(st.net, net);
    strcpy(st.bat, bat);
    st.bars = bars;
    st.bat_pct = pct;
    st.bat_chg = chg;
    st.net_on = on;
    st.wired = wired;
    return ch;
}

static void draw_status(void)
{
    const cz_theme_t *t = T();
    int y = 57;
    int tx = NET_TX;
    cz_gfx_fill_rect(INFO_X, y - 2, CZ_LCD_WIDTH - INFO_X, 28, t->bg);
    cz_color_t off = ak_blend(t->dim, t->bg, 90);
    if (st.wired)
        ak_draw_wired(INFO_X + 2, y - 1, t->accent);
    else
        ak_draw_bars(INFO_X + 3, y - 1, st.bars < 0 ? 0 : st.bars, st.net_on ? t->accent : t->dim, off);
    ak_text_fit(tx, y + 1, st.net, NET_W, &cz_font_6x8, st.net_on ? t->fg : t->dim, t->bg);
    ak_draw_battery(INFO_X, y + 13, st.bat_pct, st.bat_chg, st.bat_pct >= 0 ? t->fg : t->dim, t->bg);
    ak_text_fit(tx, y + 15, st.bat, CZ_LCD_WIDTH - tx - 4, &cz_font_6x8, st.bat_pct >= 0 ? t->fg : t->dim,
                t->bg);
}

#ifdef CZ_ZCLAW
#include <cz/zclaw.h>
#include "home_panel.h"
#include "companion.h"

static const char *localized(const cz_app_t *a)
{
    static const struct { const char *id, *title; } names[] = {
        {"files","ファイル"}, {"terminal","ターミナル"}, {"music","音楽"},
        {"settings","設定"}, {"about","システム"}, {"tour","できること"}, {"sshclient","SSH接続"}
    };
    for (size_t i=0;i<CZ_ARRAY_SIZE(names);i++)
        if (!strcmp(a->id,names[i].id)) return names[i].title;
    return app_title(a);
}

static void draw_list(void)
{
    char count[24];
    cz_gfx_fill_rect(0, 0, 132, 152, NAVY);
    cz_gfx_text(9, 2, "アプリ", &cz_font_8x16, ICE, NAVY);
    snprintf(count, sizeof count, "%02d / %02d", napps ? st.sel+1 : 0, napps);
    cz_gfx_text_right(123, 7, count, SMALL, SOFT, NAVY);
    int start = CZ_CLAMP(st.sel-3, 0, CZ_MAX(0,napps-7)), y = 21;
    for (int i=start; i<napps && i<start+7; i++) {
        const cz_app_t *a = apps[i];
        if (i != st.sel) {
            cz_gfx_fill_rect(12,y+7,3,3,CZ_RGB(86,103,139));
            ak_text_fit(23,y,localized(a),102,&cz_font_8x16,SOFT,NAVY);
            y += 16;
            continue;
        }
        cz_gfx_round_rect(5,y,122,30,5,ICE,true);
        u16 col = tile_color(a);
        cz_gfx_round_rect(9,y+3,24,24,5,col,true);
        const u8 *mask = builtin_icon(a->id);
        if (mask || a->icon) {
            u16 icon[20*20];
            for (int j=0; j<400; j++) {
                int k = (j/20*32/20)*32 + (j%20)*32/20;
                icon[j] = a->icon ? a->icon[k] : cz_color_blend(CZ_WHITE,col,mask[k]);
            }
            cz_gfx_blit_key(11,y+5,20,20,icon,0xf81f);
        } else {
            char g[2] = {a->glyph ? a->glyph : app_title(a)[0],0};
            cz_gfx_text(18,y+7,g,&cz_font_8x16,CZ_WHITE,col);
        }
        ak_text_fit(38,y+7,localized(a),74,&cz_font_8x16,NAVY,ICE);
        cz_gfx_text(115,y+7,">",&cz_font_8x16,NAVY,ICE);
        y += 32;
    }
}

static bool update_panel(bool refresh)
{
    home_status_t status = {
        .date1=st.date1, .clock=st.clock, .secs=st.secs, .ampm=st.ampm,
        .net=st.net, .bars=st.bars, .bat_pct=st.bat_pct,
        .bat_chg=st.bat_chg, .net_on=st.net_on,
    };
    return home_panel_update(&status,refresh);
}
#endif

static void draw_all(void)
{
    cz_ui_set_title("Home");
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, T()->bg);
    update_clock();
    update_status();
#ifdef CZ_ZCLAW
    if (split) {
        draw_list();
        update_panel(true);
        cz_gfx_present();
        return;
    }
#endif
    draw_clock();
    draw_status();
    draw_carousel();
    cz_gfx_present();
}

/* ------------------------------------------------------------- input ----- */
static void move(int dir)
{
    if (napps == 0)
        return;
    st.sel = ((st.sel + dir) % napps + napps) % napps;
    last_sel = apps[st.sel];
#ifdef CZ_ZCLAW
    if (split) draw_list();
    else
#endif
    draw_carousel();
    cz_gfx_present();
}

static void jump_letter(u32 ch)
{
    if (ch >= 'A' && ch <= 'Z')
        ch += 32;
    for (int n = 1; n <= napps; n++) {
        int i = (st.sel + n) % napps;
        u32 c = (u8)app_title(apps[i])[0];
        if (c >= 'A' && c <= 'Z')
            c += 32;
        if (c == ch) {
            move(i - st.sel);
            return;
        }
    }
}

static void launch_selected(void)
{
    if (napps == 0)
        return;
    const cz_app_t *a = apps[st.sel];
    last_sel = a;
    int rc;
#ifdef CZ_OXIDE_SHELL
    if (a->id[0] == '/') rc = cz_jsapp_launch(a->id);
    else
#endif
        rc = cz_app_launch(a->id, NULL);
    if (rc < 0) {
        char msg[64];
        snprintf(msg, sizeof msg, "Cannot start %s", app_title(a));
        cz_ui_toast(msg, 1500);
    }
}

/* The carousel slot (-2..2 from the middle) under (x, y), or 99. */
static int tile_at(int x, int y)
{
    if (napps == 0 || y < CAR_Y - 4 || y >= LABEL_Y + 16)
        return 99;
    int off = (x - CZ_LCD_WIDTH / 2 + SLOT_W / 2 + 2 * SLOT_W) / SLOT_W - 2;
    if (x < CZ_LCD_WIDTH / 2 - SLOT_W / 2 - 2 * SLOT_W || off > 2)
        return 99;
    if (napps < 5 && (st.sel + off < 0 || st.sel + off >= napps))
        return 99;                     /* no tile drawn there */
    return off;
}

/* The mouse: the wheel turns the carousel; a click on a side tile brings it
 * to the middle, a click on the middle one starts the app. */
static void pointer(const cz_ui_pointer_t *p)
{
    static int down = 99;
    if (p->wheel || p->pan) {
        move(p->wheel ? (p->wheel > 0 ? -1 : 1) : (p->pan > 0 ? 1 : -1));
        return;
    }
    int off = tile_at(p->x, p->y);
    if (p->pressed == CZ_PTR_LEFT) {
        down = off;
    } else if (p->released == CZ_PTR_LEFT) {
        if (off != 99 && off == down) {
            if (off == 0)
                launch_selected();
            else
                move(off);
        }
        down = 99;
    }
}

static int next_timeout(void)
{
    /* Display off: nothing to refresh.  The UI posts CZ_UI_EV_REDRAW on
     * wake, so sleep until an event arrives (no periodic wakeups: battery). */
    if (!cz_display_is_on())
        return -1;
    u64 now = cz_time_ms();
    int to = STATUS_POLL_MS;
    if (st.next_status_ms > now)
        to = (int)(st.next_status_ms - now);
    else
        to = 0;
    if (ak_time_valid()) {
        int to_clk = ak_ms_to_next(ak_clock_seconds() ? 1 : 60);
        if (to_clk < to)
            to = to_clk;
    } else if (to > 1000) {
        to = 1000;                     /* clock may get set any moment (NTP/RTC) */
    }
#ifdef CZ_ZCLAW
    if (split) to=home_panel_timeout(now,to);
#endif
    return to < 20 ? 20 : to;
}

static void launcher_main(void *arg)
{
    (void)arg;
#ifdef CZ_ZCLAW
    split=cz_zclaw_home();
    if (split) {
        home_panel_init();
        cz_ui_set_fullscreen(true);
    }
#endif
    collect_apps();
    memset(st.clock, 0, sizeof st.clock);
    st.bat_pct = -2;
    cz_ui_set_pointer(true);
    draw_all();
    /* apps copied to /sd/apps since the last time show up now: a changed list
     * comes back as CZ_UI_EV_REDRAW. */
    cz_elfapp_scan();
    st.next_status_ms = cz_time_ms() + STATUS_POLL_MS;
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, next_timeout());
        if (type == CZ_UI_EV_QUIT || cz_ui_should_quit())
            return;
        if (type == CZ_UI_EV_REDRAW) {
            if (apps_gen != cz_app_generation()) {
                if (napps)
                    last_sel = apps[st.sel];         /* keep the selection */
                collect_apps();
            }
            draw_all();
            continue;
        }
        bool dirty = false;
        int clk = update_clock();
#ifdef CZ_ZCLAW
        if (split) {
            bool tick=cz_time_ms()>=st.next_status_ms;
            if (tick) {
                st.next_status_ms=cz_time_ms()+STATUS_POLL_MS;
                update_status();
            }
            if (cz_display_is_on() && update_panel(tick || clk)) {
                cz_gfx_present();
            }
        } else {
#endif
        if (clk == CLK_ALL)
            draw_clock();
        else if (clk == CLK_SECS)
            draw_secs();
        dirty = clk != 0;
        if (cz_time_ms() >= st.next_status_ms) {
            st.next_status_ms = cz_time_ms() + STATUS_POLL_MS;
            if (update_status()) {
                draw_status();
                dirty = true;
            }
        }
        if (dirty)
            cz_gfx_present();
#ifdef CZ_ZCLAW
        }
#endif
        if (type == CZ_UI_EV_POINTER) {
            pointer(&ev.ptr);
            continue;
        }
        if (!ak_key_down(&ev))
            continue;
        const cz_key_event_t *k = &ev.key;
#ifdef CZ_ZCLAW
        if (split) {
            if (k->code==CZ_KEY_TAB) {
                if (k->action==CZ_KEY_PRESSED) cz_app_launch("zclaw",NULL);
                continue;
            }
            if (k->code==CZ_KEY_ESC && k->action==CZ_KEY_PRESSED && cz_sora_stop()) { cz_ui_request_redraw(); continue; }
            if (k->code==CZ_KEY_F5 && k->action==CZ_KEY_PRESSED) { cz_sora_play(); cz_ui_request_redraw(); continue; }
            if ((k->mods & CZ_MOD_CTRL) && k->action==CZ_KEY_PRESSED) {
                if (k->code==CZ_KEY_H) { if (cz_sora_history()) return; cz_ui_request_redraw(); continue; }
                if (k->code==CZ_KEY_O) { cz_sora_open_file(); continue; }
                if (k->code==CZ_KEY_K) { cz_sora_review(); continue; }
            }
            if (k->code==CZ_KEY_PAGEUP || k->code==CZ_KEY_PAGEDOWN) {
                if (companion_scroll(k->code==CZ_KEY_PAGEUP?-1:1)) cz_gfx_present();
                continue;
            }
        }
#endif
        switch (k->code) {
        case CZ_KEY_LEFT:
        case CZ_KEY_UP:
            move(-1);
            break;
        case CZ_KEY_RIGHT:
        case CZ_KEY_DOWN:
        case CZ_KEY_TAB:
            move(1);
            break;
        case CZ_KEY_HOME:
            move(-st.sel);
            break;
        case CZ_KEY_END:
            move(napps - 1 - st.sel);
            break;
        case CZ_KEY_ENTER:
            if (k->action == CZ_KEY_PRESSED)
                launch_selected();
            break;
        default:
            if (k->code == CZ_KEY_SPACE && k->action == CZ_KEY_PRESSED) {
                launch_selected();
            } else if (k->ch && !(k->mods & (CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_FN)) &&
                       ((k->ch >= 'a' && k->ch <= 'z') || (k->ch >= 'A' && k->ch <= 'Z') ||
                        (k->ch >= '0' && k->ch <= '9'))) {
                jump_letter(k->ch);
            }
            break;
        }
    }
}

CZ_APP(launcher, .title = "Home", .main = launcher_main, .flags = CZ_APP_F_HIDDEN, .glyph = 'H',
       .order = -100);
