/* Settings > Date & time: clock display, time zone, 24h, seconds in the
 * clocks (home screen + status bar), NTP sync, manual setting. */
#include "settings.h"
#include <cz/net.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

enum { R_DATE = 1, R_TIME, R_TZ, R_24H, R_SECS, R_SYNC, R_SERVER, R_AUTO, R_SET, R_LAST };

static const st_opt_t zones[] = {
    { -720, "UTC-12:00  Baker Island" }, { -660, "UTC-11:00  Pago Pago" }, { -600, "UTC-10:00  Honolulu" },
    { -570, "UTC-09:30  Marquesas" }, { -540, "UTC-09:00  Anchorage" }, { -480, "UTC-08:00  Los Angeles" },
    { -420, "UTC-07:00  Denver" }, { -360, "UTC-06:00  Chicago, Mexico" }, { -300, "UTC-05:00  New York" },
    { -240, "UTC-04:00  Halifax, Santiago" }, { -210, "UTC-03:30  St. John's" },
    { -180, "UTC-03:00  Sao Paulo" }, { -120, "UTC-02:00  South Georgia" }, { -60, "UTC-01:00  Azores" },
    { 0, "UTC        London, Lisbon" }, { 60, "UTC+01:00  Berlin, Paris" }, { 120, "UTC+02:00  Athens, Cairo" },
    { 180, "UTC+03:00  Moscow, Istanbul" }, { 210, "UTC+03:30  Tehran" }, { 240, "UTC+04:00  Dubai" },
    { 270, "UTC+04:30  Kabul" }, { 300, "UTC+05:00  Karachi" }, { 330, "UTC+05:30  India" },
    { 345, "UTC+05:45  Kathmandu" }, { 360, "UTC+06:00  Dhaka" }, { 390, "UTC+06:30  Yangon" },
    { 420, "UTC+07:00  Bangkok, Jakarta" }, { 480, "UTC+08:00  Beijing, Singapore" },
    { 525, "UTC+08:45  Eucla" }, { 540, "UTC+09:00  Tokyo, Seoul" }, { 570, "UTC+09:30  Adelaide" },
    { 600, "UTC+10:00  Sydney" }, { 630, "UTC+10:30  Lord Howe" }, { 660, "UTC+11:00  Noumea" },
    { 720, "UTC+12:00  Auckland" }, { 765, "UTC+12:45  Chatham" }, { 780, "UTC+13:00  Tonga" },
    { 840, "UTC+14:00  Kiritimati" },
};

static i64 last_sync;    /* wall clock of the last successful sync from this page */

static const char *ntp_server(void)
{
    const char *s = cz_setting_get("net.ntp_server", "pool.ntp.org");
    return s && *s ? s : "pool.ntp.org";
}

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    ak_tm_t tm;
    bool valid = ak_time_valid();
    ak_time_split(ak_local_time(), &tm);
    ak_row_t *r = ak_row_add(p, AK_ROW_INFO, R_DATE, "Date");
    if (valid)
        ak_row_value(r, "%s %d %s %d", ak_wday_name(tm.wday, false), tm.mday, ak_month_name(tm.mon, false), tm.year);
    else
        ak_row_value(r, "not set");
    r = ak_row_add(p, AK_ROW_INFO, R_TIME, "Time");
    if (valid)
        ak_fmt_clock(r->value, sizeof r->value, &tm, true);
    else
        ak_row_value(r, "--:--:--");
    r = ak_row_add(p, AK_ROW_CHOICE, R_TZ, "Time zone");
    ak_fmt_tz(r->value, sizeof r->value, ak_tz_minutes());
    r = ak_row_add(p, AK_ROW_TOGGLE, R_24H, "24-hour clock");
    r->on = ak_clock_24h();
    r = ak_row_add(p, AK_ROW_TOGGLE, R_SECS, "Show seconds");
    r->on = ak_clock_seconds();
    r = ak_row_add(p, AK_ROW_ACTION, R_SYNC, "Sync time now");
    if (!AK_HAVE(cz_sntp_sync)) {
        r->disabled = true;
        ak_row_value(r, "n/a");
    } else if (last_sync) {
        r->on = true;
    }
    r = ak_row_add(p, AK_ROW_TOGGLE, R_AUTO, "Sync automatically");
    r->on = cz_setting_get_int("net.ntp_auto", 1) != 0;
    r = ak_row_add(p, AK_ROW_ACTION, R_SERVER, "Time server");
    ak_row_value(r, "%s", ntp_server());
    ak_row_add(p, AK_ROW_ACTION, R_SET, "Set date & time manually");
}

static void set_tz(int v)
{
    ak_set_tz_minutes(v);
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    if (r->id == R_TZ) {
        int i = st_opt_index(zones, CZ_ARRAY_SIZE(zones), ak_tz_minutes());
        i = CZ_CLAMP(i + (dir ? dir : 1), 0, (int)CZ_ARRAY_SIZE(zones) - 1);
        set_tz(zones[i].value);
    } else if (r->id == R_24H) {
        st_set_int("time.24h", dir == 0 ? !r->on : dir > 0);
    } else if (r->id == R_SECS) {
        st_set_int("time.seconds", dir == 0 ? !r->on : dir > 0);
    } else if (r->id == R_AUTO) {
        st_set_int("net.ntp_auto", dir == 0 ? !r->on : dir > 0);
    }
}

static int sync_job(void *arg)
{
    char ip[AK_IP_STR];
    if (!ak_ip_string(ip, sizeof ip))
        return -CZ_ENOTCONN;
    return cz_sntp_sync(ntp_server(), 8000);
}

static void sync_now(void)
{
    int r = ak_job_run("Date & time", "Contacting time server...", sync_job, NULL, 1500);
    if (r >= 0) {
        last_sync = cz_wallclock();       /* cz_sntp_sync also updates the RTC */
        ak_toast("Time synchronised");
    } else if (r == -CZ_ENOTCONN) {
        ak_message("Date & time", "No network connection. Connect to WiFi first.");
    } else {
        char m[80];
        snprintf(m, sizeof m, "Time sync failed (%d).", r);
        ak_message("Date & time", m);
    }
}

static void set_manually(void)
{
    ak_tm_t tm;
    char buf[32];
    if (ak_time_valid()) {
        ak_time_split(ak_local_time(), &tm);
    } else {
        memset(&tm, 0, sizeof tm);
        tm.year = 2026;
        tm.mon = tm.mday = 1;
    }
    snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d", tm.year, tm.mon, tm.mday, tm.hour, tm.min);
    for (;;) {
        if (ak_input("Set date & time", "YYYY-MM-DD HH:MM (local)", buf, sizeof buf, false) < 0)
            return;
        if (ak_parse_datetime(buf, &tm) == 0)
            break;
        ak_message("Date & time", "Please use the format 2026-12-31 23:59");
        if (cz_ui_should_quit())
            return;
    }
    i64 utc = ak_time_make(&tm) - (i64)ak_tz_minutes() * 60;
    cz_wallclock_set(utc);
    cz_rtc_set(utc);
    ak_toast("Clock set");
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    switch (r->id) {
    case R_TZ: {
        int v = st_opt_menu("Time zone", zones, CZ_ARRAY_SIZE(zones), ak_tz_minutes());
        if (v != INT_MIN)
            set_tz(v);
        break;
    }
    case R_SYNC:
        sync_now();
        break;
    case R_SERVER: {
        char s[64];
        snprintf(s, sizeof s, "%s", ntp_server());
        if (ak_input("Time server", "NTP server name", s, sizeof s, false) > 0)
            st_set_str("net.ntp_server", s);
        break;
    }
    case R_SET:
        set_manually();
        break;
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static ak_page_t page = {
    .title = "Date & time",
    .hint = ST_HINT_LIST,
    .tick_ms = 1000,
    .tick_on_second = true,            /* the Time row changes with the status bar */
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_time_run(void)
{
    return ak_page_run(&page);
}

void st_time_summary(char *out, size_t n)
{
    if (!ak_time_valid()) {
        snprintf(out, n, "not set");
        return;
    }
    ak_tm_t tm;
    ak_time_split(ak_local_time(), &tm);
    ak_fmt_clock(out, n, &tm, false);
}
