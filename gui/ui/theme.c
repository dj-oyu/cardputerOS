/* Themes: dark (default) and high contrast, with a selectable accent colour.
 * Settings: ui.theme (0 dark, 1 high contrast), ui.accent (index). */
#include "ui_priv.h"

static const struct {
    const char *name;
    cz_color_t c;
    cz_color_t sel;      /* darker variant for selection backgrounds (white text) */
} accents[] = {
    { "Azure",   CZ_RGB(40, 160, 255),  CZ_RGB(16, 100, 200) },
    { "Orange",  CZ_RGB(255, 150, 40),  CZ_RGB(190, 90, 10) },
    { "Green",   CZ_RGB(60, 210, 120),  CZ_RGB(20, 130, 70) },
    { "Magenta", CZ_RGB(235, 90, 200),  CZ_RGB(160, 40, 140) },
    { "Red",     CZ_RGB(255, 84, 84),   CZ_RGB(180, 30, 40) },
    { "Yellow",  CZ_RGB(250, 210, 50),  CZ_RGB(150, 120, 0) },
    { "Teal",    CZ_RGB(40, 210, 200),  CZ_RGB(0, 120, 120) },
    { "Violet",  CZ_RGB(150, 120, 255), CZ_RGB(90, 60, 200) },
};

static cz_theme_t cur;
static int cur_id = CZ_THEME_DARK;
static int cur_accent = 0;

static void build(void)
{
    cz_color_t a = accents[cur_accent].c, as = accents[cur_accent].sel;
    if (cur_id == CZ_THEME_CONTRAST) {
        cur = (cz_theme_t){
            .bg = CZ_BLACK, .fg = CZ_WHITE, .accent = CZ_RGB(255, 230, 0), .dim = CZ_RGB(200, 200, 200),
            .sel_bg = CZ_RGB(255, 230, 0), .sel_fg = CZ_BLACK, .bar_bg = CZ_BLACK, .bar_fg = CZ_WHITE,
            .warn = CZ_RGB(255, 60, 60), .panel = CZ_BLACK, .border = CZ_WHITE, .ok = CZ_RGB(0, 255, 120),
        };
        return;
    }
    cur = (cz_theme_t){
        .bg = CZ_RGB(14, 16, 22),
        .fg = CZ_RGB(232, 234, 240),
        .accent = a,
        .dim = CZ_RGB(128, 136, 154),
        .sel_bg = as,
        .sel_fg = CZ_WHITE,
        .bar_bg = CZ_RGB(0, 0, 0),
        .bar_fg = CZ_RGB(210, 214, 224),
        .warn = CZ_RGB(255, 90, 70),
        .panel = CZ_RGB(30, 34, 44),
        .border = CZ_RGB(70, 78, 96),
        .ok = CZ_RGB(70, 215, 120),
    };
}

const cz_theme_t *cz_theme(void)
{
    if (!cur.fg)
        build();
    return &cur;
}

void ui_theme_load(void)
{
    cur_id = CZ_CLAMP(cz_setting_get_int("ui.theme", CZ_THEME_DARK), 0, CZ_THEME_COUNT - 1);
    cur_accent = CZ_CLAMP(cz_setting_get_int("ui.accent", 0), 0, (int)CZ_ARRAY_SIZE(accents) - 1);
    build();
}

static void changed(void)
{
    build();
    wm_theme_changed();
    ui_status_refresh(true);
    cz_ui_request_redraw();
    ui_post(UI_MF_PRESENT);
}

void cz_theme_select(int id)
{
    cur_id = CZ_CLAMP(id, 0, CZ_THEME_COUNT - 1);
    cz_setting_set_int("ui.theme", cur_id);
    changed();
}

int cz_theme_current(void) { return cur_id; }

void cz_theme_set_accent(int index)
{
    cur_accent = CZ_CLAMP(index, 0, (int)CZ_ARRAY_SIZE(accents) - 1);
    cz_setting_set_int("ui.accent", cur_accent);
    changed();
}

int cz_theme_accent_count(void) { return (int)CZ_ARRAY_SIZE(accents); }

cz_color_t cz_theme_accent(int index)
{
    return accents[CZ_CLAMP(index, 0, (int)CZ_ARRAY_SIZE(accents) - 1)].c;
}

const char *cz_theme_accent_name(int index)
{
    return accents[CZ_CLAMP(index, 0, (int)CZ_ARRAY_SIZE(accents) - 1)].name;
}
