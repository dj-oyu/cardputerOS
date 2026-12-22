/* Settings app: main menu, shared helpers and boot-time application of the
 * persisted settings (owner: apps).                                         */
#include "settings.h"
#include <cz/net.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

/* ------------------------------------------------------------ helpers ---- */
int st_opt_index(const st_opt_t *o, int n, int value)
{
    for (int i = 0; i < n; i++)
        if (o[i].value >= value)
            return i;
    return n - 1;
}

int st_opt_step(const st_opt_t *o, int n, int value, int dir)
{
    int i = st_opt_index(o, n, value);
    if (o[i].value != value && dir > 0)
        return o[i].value;           /* value between options: snap upward */
    i = CZ_CLAMP(i + dir, 0, n - 1);
    return o[i].value;
}

int st_opt_menu(const char *title, const st_opt_t *o, int n, int value)
{
    const char *items[64];
    if (n > 64)
        n = 64;
    for (int i = 0; i < n; i++)
        items[i] = o[i].label;
    int r = ak_menu(title, items, n, st_opt_index(o, n, value));
    return r < 0 ? INT_MIN : o[r].value;
}

void st_set_int(const char *key, int v)
{
    if (cz_setting_set_int(key, v) < 0)
        CZ_LOGW("settings", "cannot store %s", key);
}

void st_set_str(const char *key, const char *v)
{
    if (cz_setting_set(key, v) < 0)
        CZ_LOGW("settings", "cannot store %s", key);
}

/* ---------------------------------------------------------- main menu ---- */
enum { M_DISPLAY = 1, M_WIFI, M_BT, M_SOUND, M_KEYBOARD, M_TERM, M_SSH, M_POWER, M_TIME, M_STORAGE, M_UPDATE, M_PERMS, M_ABOUT };

static const struct {
    int id, icon;
    const char *label;
    int (*run)(void);
    void (*summary)(char *, size_t);
} entries[] = {
    { M_DISPLAY, AK_IC_DISPLAY, "Display", st_display_run, st_display_summary },
    { M_WIFI, AK_IC_WIFI, "WiFi", st_wifi_run, st_wifi_summary },
    { M_BT, AK_IC_BT, "Bluetooth", st_bt_run, st_bt_summary },
    { M_SOUND, AK_IC_SOUND, "Sound", st_sound_run, st_sound_summary },
    { M_KEYBOARD, AK_IC_KEYBOARD, "Keyboard", st_keyboard_run, st_keyboard_summary },
    { M_TERM, AK_IC_SSH, "Terminal", st_term_run, st_term_summary },
    { M_SSH, AK_IC_KEY, "SSH server", st_ssh_run, st_ssh_summary },
    { M_POWER, AK_IC_POWER, "Power & battery", st_power_run, st_power_summary },
    { M_TIME, AK_IC_CLOCK, "Date & time", st_time_run, st_time_summary },
    { M_STORAGE, AK_IC_STORAGE, "Storage", st_storage_run, st_storage_summary },
    { M_UPDATE, AK_IC_UP, "Software update", st_update_run, st_update_summary },
    { M_PERMS, AK_IC_KEY, "App permissions", st_perms_run, st_perms_summary },
    { M_ABOUT, AK_IC_INFO, "About", st_about_run, st_about_summary },
};

static void main_build(ak_page_t *p)
{
    ak_page_clear(p);
    for (size_t i = 0; i < CZ_ARRAY_SIZE(entries); i++) {
        ak_row_t *r = ak_row_add(p, AK_ROW_NAV, entries[i].id, entries[i].label);
        r->icon = (u8)entries[i].icon;
        entries[i].summary(r->value, sizeof r->value);
    }
}

static int main_enter(ak_page_t *p, ak_row_t *r)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(entries); i++)
        if (entries[i].id == r->id) {
            int res = entries[i].run();
            return res == AK_QUIT ? AK_QUIT : AK_STAY;
        }
    return AK_STAY;
}

static ak_page_t main_page = {
    .title = "Settings",
    .hint = "Enter: open   Esc: exit   letter: jump",
    .tick_ms = 2000,
    .build = main_build,
    .on_enter = main_enter,
};

static void settings_main(void *arg)
{
    (void)arg;
    ak_page_run(&main_page);
}

CZ_APP(settings, .title = "Settings", .main = settings_main, .glyph = 'S', .color = CZ_RGB(100, 110, 128),
       .order = 80);
