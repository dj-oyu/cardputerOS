/* appkit: system information helpers (time zone, clock, IP, CPU). */
#include "appkit.h"
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/net.h>
#include <cz/soc.h>
#include <stdio.h>
#include <limits.h>

/* libc localtime() reads "time.tz_offset_min"; the status bar historically
 * used "time.tz_min".  Settings writes both (see ak_set_tz_minutes). */
int ak_tz_minutes(void)
{
    int tz = cz_setting_get_int("time.tz_offset_min", cz_setting_get_int("time.tz_min", 0));
    return CZ_CLAMP(tz, -12 * 60, 14 * 60);
}

void ak_set_tz_minutes(int tz)
{
    tz = CZ_CLAMP(tz, -12 * 60, 14 * 60);
    cz_setting_set_int("time.tz_offset_min", tz);
    cz_setting_set_int("time.tz_min", tz);
}

bool ak_clock_24h(void)
{
    return cz_setting_get_int("time.24h", 1) != 0;
}

bool ak_clock_seconds(void)
{
    return cz_setting_get_int("time.seconds", 0) != 0;
}

int ak_ms_to_next(int period_s)
{
    i64 p = (i64)period_s * 1000000;
    i64 us = cz_wallclock_us();
    i64 rem = p - ((us % p) + p) % p;       /* time zones are whole minutes */
    return (int)(rem / 1000) + 2;
}

i64 ak_local_time(void)
{
    return cz_wallclock() + (i64)ak_tz_minutes() * 60;
}

bool ak_time_valid(void)
{
    return cz_wallclock() >= 1577836800;     /* 2020-01-01 */
}

void ak_fmt_clock(char *out, size_t n, const ak_tm_t *tm, bool sec)
{
    if (ak_clock_24h()) {
        if (sec)
            snprintf(out, n, "%02d:%02d:%02d", tm->hour, tm->min, tm->sec);
        else
            snprintf(out, n, "%02d:%02d", tm->hour, tm->min);
        return;
    }
    int h = tm->hour % 12;
    if (h == 0)
        h = 12;
    if (sec)
        snprintf(out, n, "%d:%02d:%02d %s", h, tm->min, tm->sec, tm->hour < 12 ? "AM" : "PM");
    else
        snprintf(out, n, "%d:%02d %s", h, tm->min, tm->hour < 12 ? "AM" : "PM");
}

bool ak_ip_string(char *out, size_t n)
{
    out[0] = 0;
    if (!AK_HAVE(cz_net_info))
        return false;
    cz_netinfo_t ni = { 0 };
    if (cz_net_info(&ni) < 0 || !ni.up)   /* lwIP keeps the address after link down */
        return false;
    if (!ni.has_ip) {                     /* an IPv6-only network */
        cz_netinfo6_t n6;
        char s[CZ_IPADDR_STRLEN];
        if (n < AK_IP_STR || !AK_HAVE(cz_net_info6) || cz_net_info6(&n6) < 0 || !n6.has_ip6 || n6.naddr < 1)
            return false;
        snprintf(out, n, "%s", cz_ipaddr_to_str(&n6.addr[0], s));
        return true;
    }
    const u8 *b = (const u8 *)&ni.ip;     /* network byte order = memory order */
    snprintf(out, n, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return true;
}

bool ak_net_wired(void)
{
    if (!AK_HAVE(cz_net_info))
        return false;
    cz_netinfo_t ni = { 0 };
    return cz_net_info(&ni) >= 0 && ni.wired && ni.up && ni.has_ip;
}

int ak_cpu_mhz(void)
{
    if (AK_HAVE(cz_pm_cpu_mhz)) {
        int m = cz_pm_cpu_mhz();
        if (m > 0)
            return m;
    }
    if (AK_HAVE(cz_mbox_get_clock_rate)) {
        u32 hz = 0;
        if (cz_mbox_get_clock_rate(CZ_CLK_ARM, &hz) >= 0 && hz)
            return (int)(hz / 1000000);
    }
    return -1;
}

int ak_cpu_temp_mc(void)
{
    if (AK_HAVE(cz_mbox_get_temperature)) {
        u32 mc = 0;
        if (cz_mbox_get_temperature(&mc) >= 0 && mc)
            return (int)mc;
    }
    return INT_MIN;
}
