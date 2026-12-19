/* Paravirtual battery + RTC backends (CZ_PLATFORM_EMU): the emulator bridge
 * publishes battery state in struct czpv_power and the host wall clock in
 * czpv_header.host_unix_time. */
#include "board_priv.h"
#include <cz/hal.h>
#include <cz/pv_guest.h>
#include <cz/board_power.h>
#include <string.h>

static int pv_bat_info(cz_battery_info_t *i)
{
    volatile struct czpv_power *p = CZ_PV_POWER;
    memset(i, 0, sizeof(*i));
    u32 pct = p->battery_pct, mv = p->battery_mv;
    i->source = "pv";
    i->valid = true;
    i->percent = pct > 100 ? 100 : (int)pct;
    i->millivolts = mv ? (int)mv : -1;
    i->charging = p->charging != 0;
    i->external_power = i->charging;
    i->full = i->percent >= 100;
    i->current_ma = i->avg_current_ma = i->temp_dc = CZ_BAT_UNKNOWN;
    i->time_to_empty_min = i->time_to_full_min = -1;
    i->remaining_mah = i->full_mah = -1;
    i->design_mah = 1750;
    i->cycle_count = i->health_pct = -1;
    return 0;
}

static int pv_bat_get(cz_battery_t *b)
{
    cz_battery_info_t i;
    pv_bat_info(&i);
    b->percent = i.percent;
    b->millivolts = i.millivolts;
    b->charging = i.charging;
    b->external_power = i.external_power;
    return 0;
}

static int pv_rtc_get(i64 *t)
{
    u64 host = CZ_PV_HDR->host_unix_time;
    if (host < 1600000000ULL)
        return -CZ_EINVAL;
    *t = (i64)host;
    return 0;
}

static int pv_rtc_set(i64 t)
{
    /* The host clock is authoritative (drivers/pv re-syncs the wall clock to
     * it every second); accept only values that already agree with it. */
    i64 host;
    if (pv_rtc_get(&host) == 0 && t - host <= 2 && host - t <= 2)
        return 0;
    return -CZ_EPERM;
}

static const cz_battery_ops_t pv_bat_ops = { .get = pv_bat_get };
static const cz_rtc_ops_t pv_rtc_ops = { .get = pv_rtc_get, .set = pv_rtc_set };

static int board4_pv_init(void)
{
    if (!cz_pv_present())
        return 0;
    cz_pv_set_feature(CZPV_F_POWER);
    cz_battery_register_backend(&pv_bat_ops);
    cz_battery_register_info(pv_bat_info);
    cz_rtc_info_t ri = { .name = "pv", .present = true, .valid = CZ_PV_HDR->host_unix_time > 1600000000ULL };
    cz_rtc_set_info(&ri);
    cz_rtc_register_backend(&pv_rtc_ops);
    CZ_LOGI("battery", "pv battery %u%% %u mV%s", (unsigned)CZ_PV_POWER->battery_pct,
            (unsigned)CZ_PV_POWER->battery_mv, CZ_PV_POWER->charging ? " charging" : "");
    return 0;
}
CZ_INIT(board4_pv_init, CZ_INIT_BOARD);
