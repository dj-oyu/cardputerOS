/* Settings > Power & battery: battery state, CPU policy/clock/temperature,
 * reboot / power off. */
#include "settings.h"
#include <cz/power_pm.h>
#include <stdio.h>
#include <limits.h>

enum { R_BAT = 1, R_VOLT, R_STATE, R_POLICY, R_CLOCK, R_TEMP, R_REBOOT, R_OFF, R_H_BAT, R_H_CPU, R_H_SYS };

static const st_opt_t policies[] = {
    { 0, "Power save" }, { 1, "Balanced (on demand)" }, { 2, "Performance" },
};
static const char *const policy_short[] = { "Power save", "Balanced", "Performance" };

static int policy(void)
{
    if (AK_HAVE(cz_pm_get_cpu_policy))
        return CZ_CLAMP(cz_pm_get_cpu_policy(), 0, 2);
    return CZ_CLAMP(cz_setting_get_int("power.cpu_policy", 1), 0, 2);
}

static void set_policy(int v)
{
    st_set_int("power.cpu_policy", v);    /* pm reads it at boot; the setter does not save */
    if (AK_HAVE(cz_pm_set_cpu_policy))
        cz_pm_set_cpu_policy(v);
}

static bool battery(cz_battery_t *b)
{
    b->percent = -1;
    b->millivolts = -1;
    b->charging = b->external_power = false;
    return AK_HAVE(cz_battery_get) && cz_battery_get(b) >= 0;
}

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    cz_battery_t b;
    bool hb = battery(&b);
    ak_row_add(p, AK_ROW_HEADER, R_H_BAT, "BATTERY");
    ak_row_t *r = ak_row_add(p, AK_ROW_METER, R_BAT, "Charge");
    if (hb && b.percent >= 0) {
        r->pct = (i16)b.percent;
        r->meter = b.charging ? AK_METER_CHARGING : AK_METER_LEVEL;   /* full is good */
        ak_row_value(r, "%d%%", b.percent);
    } else {
        r->kind = AK_ROW_INFO;
        ak_row_value(r, "unknown");
    }
    if (hb && b.millivolts > 0) {
        r = ak_row_add(p, AK_ROW_INFO, R_VOLT, "Voltage");
        ak_row_value(r, "%d.%02d V", b.millivolts / 1000, b.millivolts % 1000 / 10);
    }
    r = ak_row_add(p, AK_ROW_INFO, R_STATE, "Power source");
    if (!hb)
        ak_row_value(r, "unknown");
    else if (b.charging)
        ak_row_value(r, "USB, charging");
    else if (b.external_power)
        ak_row_value(r, b.percent >= 98 ? "USB, full" : "USB");
    else
        ak_row_value(r, "Battery");

    ak_row_add(p, AK_ROW_HEADER, R_H_CPU, "PROCESSOR");
    r = ak_row_add(p, AK_ROW_CHOICE, R_POLICY, "CPU mode");
    ak_row_value(r, "%s", policy_short[policy()]);
    r->disabled = !AK_HAVE(cz_pm_set_cpu_policy);
    int mhz = ak_cpu_mhz();
    r = ak_row_add(p, AK_ROW_INFO, R_CLOCK, "Clock");
    if (mhz > 0)
        ak_row_value(r, "%d MHz", mhz);
    else
        ak_row_value(r, "unknown");
    int mc = ak_cpu_temp_mc();
    if (mc != INT_MIN) {
        r = ak_row_add(p, AK_ROW_INFO, R_TEMP, "Temperature");
        ak_row_value(r, "%d.%d C", mc / 1000, (mc % 1000) / 100);
    }

    ak_row_add(p, AK_ROW_HEADER, R_H_SYS, "SYSTEM");
    ak_row_add(p, AK_ROW_ACTION, R_REBOOT, "Restart");
    ak_row_add(p, AK_ROW_ACTION, R_OFF, "Power off");
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    if (r->id == R_POLICY)
        set_policy(CZ_CLAMP(policy() + (dir ? dir : 1), 0, 2));
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    switch (r->id) {
    case R_POLICY: {
        int v = st_opt_menu("CPU mode", policies, CZ_ARRAY_SIZE(policies), policy());
        if (v != INT_MIN)
            set_policy(v);
        break;
    }
    case R_REBOOT:
        if (ak_confirm("Restart", "Restart CardputerOS now?")) {
            cz_settings_save();
            ak_busy("Restart", "Restarting...", -1, 0);
            cz_sleep_ms(200);
            cz_reboot();
        }
        break;
    case R_OFF:
        if (ak_confirm("Power off", "Turn the device off?")) {
            cz_settings_save();
            ak_busy("Power off", "Shutting down...", -1, 0);
            cz_sleep_ms(200);
            cz_poweroff();
        }
        break;
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static ak_page_t page = {
    .title = "Power & battery",
    .hint = ST_HINT_LIST,
    .tick_ms = 2000,
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_power_run(void)
{
    return ak_page_run(&page);
}

void st_power_summary(char *out, size_t n)
{
    cz_battery_t b;
    if (battery(&b) && b.percent >= 0)
        snprintf(out, n, "%d%%%s", b.percent, b.charging ? " +" : "");
    else
        snprintf(out, n, "%s", policy_short[policy()]);
}
