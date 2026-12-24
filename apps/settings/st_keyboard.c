/* Settings > Keyboard: key repeat delay / rate (read by the keyboard driver
 * within ~2 s), key click (shared with Sound), arrows without Fn (F Z X C as
 * arrow keys where no text is typed; read by the UI at every key press), the
 * layout of USB keyboards (input.ext_layout: 0 auto, 1 US, 2 Japanese). */
#include "settings.h"
#include <stdio.h>
#include <limits.h>

enum { R_DELAY = 1, R_RATE, R_CLICK, R_NAV, R_LAYOUT, R_TEST };

static const st_opt_t delays[] = {
    { 0, "Off (no repeat)" }, { 200, "200 ms" }, { 250, "250 ms" }, { 300, "300 ms" }, { 400, "400 ms" },
    { 500, "500 ms" }, { 600, "600 ms" }, { 800, "800 ms" }, { 1000, "1 second" },
};
static const st_opt_t rates[] = {
    { 25, "Very fast (40/s)" }, { 33, "Fast (30/s)" }, { 40, "25 per second" }, { 50, "20 per second" },
    { 60, "Normal (16/s)" }, { 80, "12 per second" }, { 100, "Slow (10/s)" }, { 150, "Very slow (6/s)" },
};

static const st_opt_t layouts[] = {
    { 0, "Auto" }, { 1, "US" }, { 2, "Japanese (JIS)" },
};

static int layout(void) { return CZ_CLAMP(cz_setting_get_int("input.ext_layout", 0), 0, 2); }

static int delay(void) { return CZ_CLAMP(cz_setting_get_int("input.repeat_delay_ms", 400), 0, 2000); }
static int rate(void) { return CZ_CLAMP(cz_setting_get_int("input.repeat_rate_ms", 60), 10, 1000); }

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    ak_row_t *r = ak_row_add(p, AK_ROW_CHOICE, R_DELAY, "Repeat delay");
    if (delay() == 0)
        ak_row_value(r, "Off");
    else
        ak_row_value(r, "%d ms", delay());
    r = ak_row_add(p, AK_ROW_CHOICE, R_RATE, "Repeat rate");
    ak_row_value(r, "%d/s", 1000 / rate());
    r->disabled = delay() == 0;
    r = ak_row_add(p, AK_ROW_TOGGLE, R_CLICK, "Key click");
    r->on = cz_setting_get_int("audio.keyclick", 0) != 0;
    r = ak_row_add(p, AK_ROW_TOGGLE, R_NAV, "Arrows without Fn");
    r->on = cz_setting_get_int("input.nav_keys", 1) != 0;
    r = ak_row_add(p, AK_ROW_CHOICE, R_LAYOUT, "USB keyboard layout");
    ak_row_value(r, "%s", layout() == 2 ? "Japanese" : layouts[layout()].label);
    r = ak_row_add(p, AK_ROW_ACTION, R_TEST, "Test typing");
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    if (r->id == R_DELAY)
        st_set_int("input.repeat_delay_ms", st_opt_step(delays, CZ_ARRAY_SIZE(delays), delay(), dir ? dir : 1));
    else if (r->id == R_RATE)
        /* "right" = faster = shorter period */
        st_set_int("input.repeat_rate_ms", st_opt_step(rates, CZ_ARRAY_SIZE(rates), rate(), dir ? -dir : -1));
    else if (r->id == R_CLICK)
        st_set_int("audio.keyclick", dir == 0 ? !r->on : dir > 0);
    else if (r->id == R_NAV)
        st_set_int("input.nav_keys", dir == 0 ? !r->on : dir > 0);
    else if (r->id == R_LAYOUT)
        st_set_int("input.ext_layout", st_opt_step(layouts, CZ_ARRAY_SIZE(layouts), layout(), dir ? dir : 1));
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    int v;
    if (r->id == R_DELAY) {
        v = st_opt_menu("Repeat delay", delays, CZ_ARRAY_SIZE(delays), delay());
        if (v != INT_MIN)
            st_set_int("input.repeat_delay_ms", v);
    } else if (r->id == R_RATE) {
        v = st_opt_menu("Repeat rate", rates, CZ_ARRAY_SIZE(rates), rate());
        if (v != INT_MIN)
            st_set_int("input.repeat_rate_ms", v);
    } else if (r->id == R_LAYOUT) {
        v = st_opt_menu("USB keyboard layout", layouts, CZ_ARRAY_SIZE(layouts), layout());
        if (v != INT_MIN)
            st_set_int("input.ext_layout", v);
    } else if (r->id == R_TEST) {
        char buf[64] = "";
        ak_input("Keyboard", "Type here to try the settings", buf, sizeof buf, false);
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static ak_page_t page = {
    .title = "Keyboard",
    .hint = ST_HINT_LIST,
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_keyboard_run(void)
{
    return ak_page_run(&page);
}

void st_keyboard_summary(char *out, size_t n)
{
    if (delay() == 0)
        snprintf(out, n, "No repeat");
    else
        snprintf(out, n, "%d ms, %d/s", delay(), 1000 / rate());
}
