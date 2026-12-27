/* Settings > Display: brightness, dim/sleep timeouts, theme and accent
 * colour (gui theme: ui.theme / ui.accent, applied immediately), what
 * the status bar shows besides the icons (ui.status_rssi: WiFi signal in
 * dBm, ui.status_volts: battery voltage; it re-reads them every second),
 * and the HDMI desktop: on/off (wm.enable), its scale (wm.scale: HiDPI,
 * integer or fractional),
 * half-resolution rendering (wm.lowres), the LCD mirror (wm.lcd) and the
 * number of workspaces (wm.workspaces), all applied at once
 * (cz_ui_desktop_apply). */
#include "settings.h"
#include <stdio.h>
#include <limits.h>

enum {
    R_BRIGHT = 1, R_DIM, R_SLEEP, R_INFO, R_THEME, R_ACCENT, R_H_BAR, R_RSSI, R_VOLTS,
    R_H_DESK, R_DESK_ON, R_DESK_SCALE, R_DESK_SIZE, R_DESK_LOWRES, R_DESK_LCD, R_DESK_WS,
};

static const char *const theme_names[] = { "Dark", "High contrast" };

static bool have_theme(void)
{
    return AK_HAVE(cz_theme_select) && AK_HAVE(cz_theme_current);
}

static bool have_accent(void)
{
    return AK_HAVE(cz_theme_set_accent) && AK_HAVE(cz_theme_accent_count) && AK_HAVE(cz_theme_accent_name)
        && cz_theme_accent_count() > 0;
}

static int accent(void)
{
    return CZ_CLAMP(cz_setting_get_int("ui.accent", 0), 0, cz_theme_accent_count() - 1);
}

static const st_opt_t dim_opts[] = {
    { 0, "Never" }, { 10, "10 seconds" }, { 15, "15 seconds" }, { 20, "20 seconds" }, { 30, "30 seconds" },
    { 60, "1 minute" }, { 120, "2 minutes" }, { 300, "5 minutes" },
};
static const st_opt_t ws_opts[] = {
    { 1, "1 (none)" }, { 2, "2" }, { 3, "3" }, { 4, "4" }, { 5, "5" }, { 6, "6" }, { 7, "7" }, { 8, "8" }, { 9, "9" },
};
static int workspaces(void) { return CZ_CLAMP(cz_setting_get_int("wm.workspaces", 4), 1, 9); }

static const st_opt_t sleep_opts[] = {
    { 0, "Never" }, { 30, "30 seconds" }, { 60, "1 minute" }, { 120, "2 minutes" }, { 300, "5 minutes" },
    { 600, "10 minutes" }, { 1800, "30 minutes" },
};

static int brightness(void)
{
    return CZ_CLAMP(cz_setting_get_int("display.brightness", cz_display_get_backlight()), 5, 100);
}
static int dim_s(void) { return cz_setting_get_int("power.dim_s", 20); }
static int sleep_s(void) { return cz_setting_get_int("power.sleep_s", 60); }

static void fmt_timeout(char *out, size_t n, int s)
{
    if (s <= 0)
        snprintf(out, n, "Never");
    else if (s < 60)
        snprintf(out, n, "%d s", s);
    else
        snprintf(out, n, "%d min", s / 60);
}

static bool have_desktop(void)
{
    return AK_HAVE(cz_ui_desktop_info) && AK_HAVE(cz_ui_desktop_apply) && AK_HAVE(cz_ui_desktop_set_scale);
}

/* the scales offered, in hundredths (0: automatic); wm.scale takes others too */
static const int desk_pcts[] = { 0, 100, 125, 150, 175, 200, 250, 300, 400 };

/* how many of desk_pcts fit this monitor */
static int desk_count(const cz_ui_desktop_t *d)
{
    int n = 0;
    while (n < (int)CZ_ARRAY_SIZE(desk_pcts) && (!d->monitor || desk_pcts[n] <= d->max_pct))
        n++;
    return n;
}

/* the scale the desktop gets with this setting on this monitor */
static int desk_pct(const cz_ui_desktop_t *d, int setting)
{
    if (!d->monitor)
        return setting;
    return setting <= 0 ? d->auto_pct : CZ_MIN(setting, d->max_pct);
}

static void fmt_x(char *out, size_t n, int pct)
{
    if (pct % 100 == 0)
        snprintf(out, n, "%dx", pct / 100);
    else if (pct % 10 == 0)
        snprintf(out, n, "%d.%dx", pct / 100, pct % 100 / 10);
    else
        snprintf(out, n, "%d.%02dx", pct / 100, pct % 100);
}

static void fmt_scale(char *out, size_t n, const cz_ui_desktop_t *d, int setting, bool sizes)
{
    int k = desk_pct(d, setting);
    char x[12], size[24] = "";
    fmt_x(x, sizeof x, k);
    if (sizes && d->monitor && k > 0)
        snprintf(size, sizeof size, "  %dx%d", d->mode_w * 100 / k, d->mode_h * 100 / k);
    if (setting <= 0 && d->monitor)
        snprintf(out, n, "Auto (%s)%s", x, size);
    else if (setting <= 0)
        snprintf(out, n, "Auto");
    else
        snprintf(out, n, "%s%s", x, size);
}

static void desk_apply(void)
{
    cz_ui_desktop_apply();
}

static void apply_timeouts(void)
{
    if (AK_HAVE(cz_pm_set_timeouts))
        cz_pm_set_timeouts(dim_s(), sleep_s());
}

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    ak_row_t *r = ak_row_add(p, AK_ROW_RANGE, R_BRIGHT, "Brightness");
    r->pct = (i16)brightness();
    ak_row_value(r, "%d%%", r->pct);
    r = ak_row_add(p, AK_ROW_CHOICE, R_DIM, "Dim after");
    fmt_timeout(r->value, sizeof r->value, dim_s());
    r = ak_row_add(p, AK_ROW_CHOICE, R_SLEEP, "Screen off after");
    fmt_timeout(r->value, sizeof r->value, sleep_s());
    if (have_theme()) {
        r = ak_row_add(p, AK_ROW_CHOICE, R_THEME, "Theme");
        int t = cz_theme_current();
        ak_row_value(r, "%s", t >= 0 && t < (int)CZ_ARRAY_SIZE(theme_names) ? theme_names[t] : "?");
    }
    if (have_accent()) {
        r = ak_row_add(p, AK_ROW_CHOICE, R_ACCENT, "Accent colour");
        ak_row_value(r, "%s", cz_theme_accent_name(accent()));
    }
    if (!AK_HAVE(cz_pm_set_timeouts)) {
        r = ak_row_add(p, AK_ROW_INFO, R_INFO, "Power manager");
        ak_row_value(r, "not available");
        r->disabled = true;
    }
    ak_row_add(p, AK_ROW_HEADER, R_H_BAR, "STATUS BAR");
    r = ak_row_add(p, AK_ROW_TOGGLE, R_RSSI, "WiFi signal in dBm");
    r->on = cz_setting_get_int("ui.status_rssi", 0) != 0;
    r = ak_row_add(p, AK_ROW_TOGGLE, R_VOLTS, "Battery voltage");
    r->on = cz_setting_get_int("ui.status_volts", 0) != 0;
    if (have_desktop()) {
        cz_ui_desktop_t d;
        cz_ui_desktop_info(&d);
        int k = desk_pct(&d, d.setting_pct);
        ak_row_add(p, AK_ROW_HEADER, R_H_DESK, "HDMI DESKTOP");
        r = ak_row_add(p, AK_ROW_TOGGLE, R_DESK_ON, "Desktop on HDMI");
        r->on = cz_setting_get_int("wm.enable", 1) != 0;
        r = ak_row_add(p, AK_ROW_CHOICE, R_DESK_SCALE, "Scale (HiDPI)");
        fmt_scale(r->value, sizeof r->value, &d, d.setting_pct, false);
        r = ak_row_add(p, AK_ROW_INFO, R_DESK_SIZE, "Desktop size");
        if (d.monitor)
            ak_row_value(r, "%dx%d", d.mode_w * 100 / k, d.mode_h * 100 / k);
        else
            ak_row_value(r, "no monitor");
        r = ak_row_add(p, AK_ROW_TOGGLE, R_DESK_LOWRES, "Half resolution");
        r->on = cz_setting_get_int("wm.lowres", 0) != 0;
        /* the firmware planes scale the half-size desktop up by 2: 2x or 4x */
        r->disabled = d.monitor && (!d.lowres_ok || k % 200);
        r = ak_row_add(p, AK_ROW_TOGGLE, R_DESK_LCD, "Mirror window on LCD");
        r->on = cz_setting_get_int("wm.lcd", 1) != 0;
        r = ak_row_add(p, AK_ROW_CHOICE, R_DESK_WS, "Workspaces");
        ak_row_value(r, "%s", ws_opts[workspaces() - 1].label);
    }
}

static void set_desk_scale(int pct)
{
    cz_ui_desktop_set_scale(pct);    /* saves wm.scale ("1.5") and applies it */
}

static void set_dim(int v)
{
    st_set_int("power.dim_s", v);
    /* the screen must dim before it switches off */
    if (v > 0 && sleep_s() > 0 && v > sleep_s())
        st_set_int("power.sleep_s", v);
    apply_timeouts();
}

static void set_sleep(int v)
{
    st_set_int("power.sleep_s", v);
    if (v > 0 && dim_s() > v)
        st_set_int("power.dim_s", v);
    apply_timeouts();
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    switch (r->id) {
    case R_BRIGHT: {
        int b = CZ_CLAMP(brightness() + (dir ? dir : 1) * 5, 5, 100);
        b = b / 5 * 5;
        if (b < 5)
            b = 5;
        st_set_int("display.brightness", b);
        cz_display_set_backlight(b);
        break;
    }
    case R_DIM:
        set_dim(st_opt_step(dim_opts, CZ_ARRAY_SIZE(dim_opts), dim_s(), dir ? dir : 1));
        break;
    case R_SLEEP:
        set_sleep(st_opt_step(sleep_opts, CZ_ARRAY_SIZE(sleep_opts), sleep_s(), dir ? dir : 1));
        break;
    case R_THEME: {
        int n = CZ_MIN(CZ_THEME_COUNT, (int)CZ_ARRAY_SIZE(theme_names));
        cz_theme_select((cz_theme_current() + (dir < 0 ? n - 1 : 1)) % n);   /* saves ui.theme */
        ak_page_invalidate(p);
        break;
    }
    case R_ACCENT: {
        int n = cz_theme_accent_count();
        cz_theme_set_accent((accent() + (dir < 0 ? n - 1 : 1)) % n);         /* saves ui.accent */
        ak_page_invalidate(p);
        break;
    }
    case R_RSSI:
        st_set_int("ui.status_rssi", dir == 0 ? !r->on : dir > 0);
        cz_ui_statusbar_draw();
        break;
    case R_VOLTS:
        st_set_int("ui.status_volts", dir == 0 ? !r->on : dir > 0);
        cz_ui_statusbar_draw();
        break;
    case R_DESK_ON:
        st_set_int("wm.enable", dir == 0 ? !r->on : dir > 0);
        desk_apply();
        break;
    case R_DESK_SCALE: {
        cz_ui_desktop_t d;
        cz_ui_desktop_info(&d);
        int n = desk_count(&d), i = 0;
        while (i < n - 1 && desk_pcts[i] < d.setting_pct)  /* the offered scale at or above it */
            i++;
        if (desk_pcts[i] != d.setting_pct && (dir ? dir : 1) > 0)
            i--;                                           /* between two: Right takes the upper */
        i += dir ? dir : 1;
        set_desk_scale(desk_pcts[(i + n) % n]);            /* Auto, 1x .. the largest, around */
        break;
    }
    case R_DESK_LOWRES:
        st_set_int("wm.lowres", dir == 0 ? !r->on : dir > 0);
        desk_apply();
        break;
    case R_DESK_LCD:
        st_set_int("wm.lcd", dir == 0 ? !r->on : dir > 0);
        desk_apply();
        break;
    case R_DESK_WS:
        st_set_int("wm.workspaces", st_opt_step(ws_opts, CZ_ARRAY_SIZE(ws_opts), workspaces(), dir ? dir : 1));
        desk_apply();
        break;
    }
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    int v;
    switch (r->id) {
    case R_DIM:
        v = st_opt_menu("Dim after", dim_opts, CZ_ARRAY_SIZE(dim_opts), dim_s());
        if (v != INT_MIN)
            set_dim(v);
        break;
    case R_SLEEP:
        v = st_opt_menu("Screen off after", sleep_opts, CZ_ARRAY_SIZE(sleep_opts), sleep_s());
        if (v != INT_MIN)
            set_sleep(v);
        break;
    case R_THEME:
        v = ak_menu("Theme", theme_names, CZ_MIN(CZ_THEME_COUNT, (int)CZ_ARRAY_SIZE(theme_names)),
                    cz_theme_current());
        if (v >= 0)
            cz_theme_select(v);
        break;
    case R_DESK_SCALE: {
        cz_ui_desktop_t d;
        cz_ui_desktop_info(&d);
        int n = desk_count(&d);
        static char labels[CZ_ARRAY_SIZE(desk_pcts)][32];
        st_opt_t o[CZ_ARRAY_SIZE(desk_pcts)];
        for (int i = 0; i < n; i++) {
            fmt_scale(labels[i], sizeof labels[i], &d, desk_pcts[i], true);
            o[i] = (st_opt_t){ desk_pcts[i], labels[i] };
        }
        v = st_opt_menu("Desktop scale", o, n, d.setting_pct);
        if (v != INT_MIN && v != d.setting_pct)
            set_desk_scale(v);
        break;
    }
    case R_DESK_WS:
        v = st_opt_menu("Workspaces", ws_opts, CZ_ARRAY_SIZE(ws_opts), workspaces());
        if (v != INT_MIN && v != workspaces()) {
            st_set_int("wm.workspaces", v);
            desk_apply();
        }
        break;
    case R_ACCENT: {
        const char *names[16];
        int n = CZ_MIN(cz_theme_accent_count(), 16);
        for (int i = 0; i < n; i++)
            names[i] = cz_theme_accent_name(i);
        v = ak_menu("Accent colour", names, n, accent());
        if (v >= 0)
            cz_theme_set_accent(v);
        break;
    }
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static ak_page_t page = {
    .title = "Display",
    .hint = ST_HINT_LIST,
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_display_run(void)
{
    return ak_page_run(&page);
}

void st_display_summary(char *out, size_t n)
{
    snprintf(out, n, "%d%%", brightness());
}
