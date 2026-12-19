/* Board power sensing registry: extended battery info and RTC status shared
 * by the hardware (BQ27220 / RX8130) and paravirtual backends. */
#include "board_priv.h"
#include <cz/hal.h>
#include <cz/board_power.h>
#include <string.h>

static cz_battery_info_fn bat_info_fn;
static cz_rtc_info_t rtc_info;

void cz_battery_register_info(cz_battery_info_fn fn) { bat_info_fn = fn; }

int cz_battery_info(cz_battery_info_t *out)
{
    if (bat_info_fn)
        return bat_info_fn(out);
    /* Fall back to the basic HAL view (or "unknown"). */
    memset(out, 0, sizeof(*out));
    cz_battery_t b;
    int r = cz_battery_get(&b);
    out->source = r == 0 ? "hal" : "none";
    out->valid = r == 0;
    out->percent = b.percent;
    out->millivolts = b.millivolts;
    out->charging = b.charging;
    out->external_power = b.external_power;
    out->current_ma = out->avg_current_ma = out->temp_dc = CZ_BAT_UNKNOWN;
    out->time_to_empty_min = out->time_to_full_min = -1;
    out->remaining_mah = out->full_mah = out->design_mah = -1;
    out->cycle_count = out->health_pct = -1;
    return r;
}

void cz_rtc_set_info(const cz_rtc_info_t *info) { rtc_info = *info; }
void cz_rtc_info(cz_rtc_info_t *out) { *out = rtc_info; }

#define SANE_WALLCLOCK 1704067200LL   /* 2024-01-01 */

int cz_rtc_sync_from_wallclock(void)
{
    if (!rtc_info.present)
        return -CZ_ENODEV;
    i64 now = cz_wallclock();
    if (now < SANE_WALLCLOCK)
        return 0;                     /* wall clock never set: nothing to save */
    i64 t;
    int r = cz_rtc_get(&t);
    if (r == 0 && t - now <= 2 && now - t <= 2)
        return 0;
    r = cz_rtc_set(cz_wallclock());
    if (r == 0)
        CZ_LOGI("rtc", "RTC updated from the wall clock");
    return r ? r : 1;
}
