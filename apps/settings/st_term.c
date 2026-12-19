/* Settings > Terminal: options of the terminal widget (gui/term), the
 * Terminal app and the SSH client.  Read by the apps when a session starts
 * (docs/modules/term.md), so changes apply to the next terminal/SSH session. */
#include "settings.h"
#include <stdio.h>
#include <limits.h>

enum { R_BLINK = 1, R_BOLD, R_SCROLL, R_H_FULL, R_TERM_FULL, R_SSH_FULL, R_NOTE };

static const st_opt_t scrolls[] = {
    { 0, "Off" }, { 200, "200 lines" }, { 500, "500 lines" }, { 1000, "1000 lines" },
    { 2000, "2000 lines" }, { 5000, "5000 lines" }, { 10000, "10000 lines" },
};

static int scrollback(void) { return CZ_CLAMP(cz_setting_get_int("term.scrollback", 1000), 0, 10000); }

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    ak_row_t *r = ak_row_add(p, AK_ROW_TOGGLE, R_BLINK, "Blinking cursor");
    r->on = cz_setting_get_int("term.cursor_blink", 0) != 0;
    r = ak_row_add(p, AK_ROW_TOGGLE, R_BOLD, "Bold text");
    r->on = cz_setting_get_int("term.bold", 1) != 0;
    r = ak_row_add(p, AK_ROW_CHOICE, R_SCROLL, "Scrollback");
    if (scrollback() == 0)
        ak_row_value(r, "Off");
    else
        ak_row_value(r, "%d lines", scrollback());
    ak_row_add(p, AK_ROW_HEADER, R_H_FULL, "FULL SCREEN (NO STATUS BAR)");
    r = ak_row_add(p, AK_ROW_TOGGLE, R_TERM_FULL, "Terminal app");
    r->on = cz_setting_get_int("term.fullscreen", 0) != 0;
    r = ak_row_add(p, AK_ROW_TOGGLE, R_SSH_FULL, "SSH sessions");
    r->on = cz_setting_get_int("ssh.client.fullscreen", 1) != 0;
    r = ak_row_add(p, AK_ROW_INFO, R_NOTE, "Applies to new sessions");
    r->disabled = true;
}

static const char *toggle_key(int id)
{
    switch (id) {
    case R_BLINK: return "term.cursor_blink";
    case R_BOLD: return "term.bold";
    case R_TERM_FULL: return "term.fullscreen";
    case R_SSH_FULL: return "ssh.client.fullscreen";
    default: return NULL;
    }
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    (void)p;
    if (r->id == R_SCROLL) {
        st_set_int("term.scrollback", st_opt_step(scrolls, CZ_ARRAY_SIZE(scrolls), scrollback(), dir ? dir : 1));
        return;
    }
    const char *k = toggle_key(r->id);
    if (k)
        st_set_int(k, dir == 0 ? !r->on : dir > 0);
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    (void)p;
    if (r->id == R_SCROLL) {
        int v = st_opt_menu("Scrollback", scrolls, CZ_ARRAY_SIZE(scrolls), scrollback());
        if (v != INT_MIN)
            st_set_int("term.scrollback", v);
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static ak_page_t page = {
    .title = "Terminal",
    .hint = ST_HINT_LIST,
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_term_run(void)
{
    return ak_page_run(&page);
}

void st_term_summary(char *out, size_t n)
{
    snprintf(out, n, "%s", cz_setting_get_int("term.cursor_blink", 0) ? "Blinking" : "Steady");
}
