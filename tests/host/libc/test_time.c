/* Host test: gmtime/timegm/localtime/mktime/strftime/strptime/asctime against
 * the host libc (TZ forced to UTC), clocks and sleeping via the shim. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <sys/time.h>
#include "czl.h"

extern int shim_tz_offset_min;
extern int64_t shim_wallclock;
extern uint64_t shim_slept_us;

static int fails;
static uint64_t rs = 0xabcdef0123456789ULL;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
#define FAIL(...) do { if (fails++ < 25) { printf("  FAIL "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int same_tm(const struct tm *h, const struct czl_tm *m)
{
    return h->tm_sec == m->tm_sec && h->tm_min == m->tm_min && h->tm_hour == m->tm_hour &&
           h->tm_mday == m->tm_mday && h->tm_mon == m->tm_mon && h->tm_year == m->tm_year &&
           h->tm_wday == m->tm_wday && h->tm_yday == m->tm_yday;
}

static void to_czl(const struct tm *h, struct czl_tm *m)
{
    memset(m, 0, sizeof *m);
    m->tm_sec = h->tm_sec; m->tm_min = h->tm_min; m->tm_hour = h->tm_hour; m->tm_mday = h->tm_mday;
    m->tm_mon = h->tm_mon; m->tm_year = h->tm_year; m->tm_wday = h->tm_wday; m->tm_yday = h->tm_yday;
    m->tm_gmtoff = h->tm_gmtoff; m->tm_zone = h->tm_zone;
}

int test_time(void)
{
    fails = 0;
    setenv("TZ", "UTC0", 1);
    tzset();
    shim_tz_offset_min = 0;

    /* gmtime_r over a wide range */
    for (int i = 0; i < 400000; i++) {
        time_t t;
        switch (i % 4) {
        case 0: t = (time_t)(int64_t)(rnd() % 8000000000ULL) - 2000000000LL; break;   /* ~1906..2223 */
        case 1: t = (time_t)((int64_t)rnd() >> 20); break;                         /* +-280000 years */
        case 2: t = (time_t)(i / 4) * 86399; break;
        default: t = (time_t)(int64_t)(rnd() % 400) * 31556952LL - 6000000000LL; break;
        }
        struct tm h;
        struct czl_tm m;
        long ct = (long)t;
        if (!gmtime_r(&t, &h)) continue;
        if (!czl_gmtime_r(&ct, &m) || !same_tm(&h, &m)) {
            FAIL("gmtime_r(%ld)", ct);
            continue;
        }
        /* timegm round trip with denormalised fields */
        struct czl_tm d = m;
        int ds = (int)(rnd() % 200000) - 100000, dmon = (int)(rnd() % 50) - 25, dday = (int)(rnd() % 1000) - 500;
        d.tm_sec += ds; d.tm_mon += dmon; d.tm_mday += dday;
        struct tm hd = h;
        hd.tm_sec += ds; hd.tm_mon += dmon; hd.tm_mday += dday;
        time_t ht = timegm(&hd);
        long mt = czl_timegm(&d);
        if (ht == -1) continue;   /* Apple's timegm gives up before 1901 */
        if (ht != mt || !same_tm(&hd, &d))
            FAIL("timegm(%ld %+d s %+d mon %+d day) host %ld ours %ld", ct, ds, dmon, dday, (long)ht, mt);
    }

    /* localtime / mktime with an offset setting */
    static const int offs[] = { 0, 60, -300, 330, 345, -720, 840 };
    for (size_t k = 0; k < sizeof offs / sizeof *offs; k++) {
        shim_tz_offset_min = offs[k];
        for (int i = 0; i < 2000; i++) {
            long t = (long)(rnd() % 4000000000ULL);
            time_t ht = t + offs[k] * 60;
            struct tm h;
            struct czl_tm m;
            gmtime_r(&ht, &h);
            if (!czl_localtime_r(&t, &m) || !same_tm(&h, &m) || m.tm_gmtoff != offs[k] * 60)
                FAIL("localtime_r(%ld) off %d", t, offs[k]);
            long back = czl_mktime(&m);
            if (back != t)
                FAIL("mktime round trip %ld -> %ld (off %d)", t, back, offs[k]);
        }
        struct czl_tm m;
        long t = 0;
        czl_localtime_r(&t, &m);
        char z[16];
        czl_strftime(z, sizeof z, "%z %Z", &m);
        char ez[16];
        int a = offs[k] < 0 ? -offs[k] : offs[k];
        if (offs[k]) snprintf(ez, sizeof ez, "%c%02d%02d %c%02d%02d", offs[k] < 0 ? '-' : '+', a / 60, a % 60,
                              offs[k] < 0 ? '-' : '+', a / 60, a % 60);
        else snprintf(ez, sizeof ez, "+0000 UTC");
        if (strcmp(z, ez)) FAIL("strftime %%z %%Z off %d: [%s] expected [%s]", offs[k], z, ez);
    }
    shim_tz_offset_min = 0;

    /* strftime: every specifier against the host */
    static const char *specs[] = { "%a", "%A", "%b", "%B", "%c", "%C", "%d", "%D", "%e", "%F", "%g", "%G", "%h",
                                   "%H", "%I", "%j", "%k", "%l", "%m", "%M", "%n", "%p", "%r", "%R", "%s", "%S",
                                   "%t", "%T", "%u", "%U", "%V", "%w", "%W", "%x", "%X", "%y", "%Y", "%z", "%Z",
                                   "%%", "%Y-%m-%dT%H:%M:%S%z", "[%-d %-m %-H]", "[%_d %_m]", "%+" };
    for (int i = 0; i < 30000; i++) {
        time_t t = (time_t)(int64_t)(rnd() % 4102444800ULL);   /* 1970..2100 */
        if (i < 400) t = (time_t)(i * 86400LL * 3 + 946684800LL - 86400LL * 600);   /* around new years */
        struct tm h;
        gmtime_r(&t, &h);
        struct czl_tm m;
        to_czl(&h, &m);
        for (size_t s = 0; s < sizeof specs / sizeof *specs; s++) {
            char e[128], g[128];
            size_t en = strftime(e, sizeof e, specs[s], &h);
            size_t gn = czl_strftime(g, sizeof g, specs[s], &m);
            if (en != gn || strcmp(e, g))
                FAIL("strftime(\"%s\", %ld) host [%s] ours [%s]", specs[s], (long)t, e, g);
        }
        if (i < 2000) {
            char e[64], g[64];
            asctime_r(&h, e);
            czl_asctime_r(&m, g);
            if (strcmp(e, g)) FAIL("asctime_r(%ld) host [%s] ours [%s]", (long)t, e, g);
        }
    }
    {   /* too small buffer -> 0 */
        struct czl_tm m;
        long t = 0;
        czl_gmtime_r(&t, &m);
        char b[5];
        if (czl_strftime(b, sizeof b, "%Y-%m", &m) != 0) FAIL("strftime overflow must return 0");
        if (czl_strftime(b, sizeof b, "%Y", &m) != 4 || strcmp(b, "1970")) FAIL("strftime exact fit");
    }

    /* strptime round trip */
    for (int i = 0; i < 5000; i++) {
        long t = (long)(rnd() % 4102444800ULL);
        struct czl_tm m, p;
        czl_gmtime_r(&t, &m);
        char b[64];
        czl_strftime(b, sizeof b, (i & 1) ? "%Y-%m-%d %H:%M:%S" : "%a, %d %b %Y %T", &m);
        memset(&p, 0, sizeof p);
        char *end = czl_strptime(b, (i & 1) ? "%Y-%m-%d %H:%M:%S" : "%a, %d %b %Y %T", &p);
        if (!end || *end || czl_timegm(&p) != t) FAIL("strptime(\"%s\")", b);
    }
    {
        struct czl_tm p;
        memset(&p, 0, sizeof p);
        char *e = czl_strptime("12/31/99 11:59 PM", "%D %I:%M %p", &p);
        if (!e || p.tm_year != 99 || p.tm_mon != 11 || p.tm_mday != 31 || p.tm_hour != 23 || p.tm_min != 59)
            FAIL("strptime %%D %%I %%p");
    }

    /* clocks */
    shim_wallclock = 1700000000;
    if (czl_time(NULL) != 1700000000) FAIL("time()");
    struct { long s, ns; } ts;
    if (czl_clock_gettime(0, &ts) != 0 || ts.s != 1700000000 || ts.ns < 0 || ts.ns >= 1000000000) FAIL("clock_gettime(REALTIME)");
    shim_wallclock++;
    struct { long s; long us; } tv;
    czl_gettimeofday(&tv, NULL);
    if (tv.s != 1700000001 || tv.us != 0) FAIL("gettimeofday after second tick: %ld.%06ld", tv.s, tv.us);
    if (czl_clock_gettime(1, &ts) != 0) FAIL("clock_gettime(MONOTONIC)");
    if (czl_clock_gettime(99, &ts) != -1) FAIL("clock_gettime(bad id)");
    shim_slept_us = 0;
    struct { long s, ns; } req = { 1, 500000001 };
    czl_nanosleep(&req, NULL);
    czl_usleep(250);
    if (shim_slept_us != 1500001 + 250) FAIL("nanosleep/usleep slept %llu us", (unsigned long long)shim_slept_us);
    {
        char b[32];
        long t = 0;
        czl_ctime_r(&t, b);
        if (strcmp(b, "Thu Jan  1 00:00:00 1970\n")) FAIL("ctime_r [%s]", b);
    }

    printf("time: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails;
}
