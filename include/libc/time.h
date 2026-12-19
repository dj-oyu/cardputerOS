/* <time.h> (lib/libc/time.c).
 * time()/CLOCK_REALTIME come from cz_wallclock() (RTC / SNTP / host time),
 * clock()/CLOCK_MONOTONIC from cz_time_us() (monotonic since boot).
 * Local time = UTC + the "time.tz_offset_min" setting (minutes east of UTC,
 * default 0); there are no DST rules or zoneinfo. */
#ifndef _CZ_LIBC_TIME_H
#define _CZ_LIBC_TIME_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifndef _CZ_TIME_T_DEFINED
#define _CZ_TIME_T_DEFINED
typedef long time_t;
typedef long clock_t;
typedef int clockid_t;
#endif
#ifndef NULL
#define NULL ((void *)0)
#endif
#define CLOCKS_PER_SEC 1000000L      /* clock() is in microseconds since boot */

struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    long        tm_gmtoff;           /* seconds east of UTC (BSD/glibc extension) */
    const char *tm_zone;             /* "UTC" or "+hhmm" style abbreviation */
};
struct timespec { time_t tv_sec; long tv_nsec; };
struct timeval  { time_t tv_sec; long tv_usec; };

#define CLOCK_REALTIME           0
#define CLOCK_MONOTONIC          1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_MONOTONIC_RAW      4
#define CLOCK_REALTIME_COARSE    5
#define CLOCK_MONOTONIC_COARSE   6
#define CLOCK_BOOTTIME           7
#define TIME_UTC                 1

time_t  time(time_t *t);
clock_t clock(void);
double  difftime(time_t a, time_t b);
struct tm *gmtime_r(const time_t *t, struct tm *out);
struct tm *gmtime(const time_t *t);
struct tm *localtime_r(const time_t *t, struct tm *out);
struct tm *localtime(const time_t *t);
time_t  mktime(struct tm *tm);       /* local time -> time_t (normalises tm) */
time_t  timegm(struct tm *tm);       /* UTC -> time_t (normalises tm) */
time_t  timelocal(struct tm *tm);    /* = mktime */
size_t  strftime(char *s, size_t max, const char *fmt, const struct tm *tm);
char   *strptime(const char *s, const char *fmt, struct tm *tm);
char   *asctime(const struct tm *tm);
char   *asctime_r(const struct tm *tm, char *buf);   /* buf >= 26 bytes */
char   *ctime(const time_t *t);
char   *ctime_r(const time_t *t, char *buf);
int     clock_gettime(clockid_t id, struct timespec *ts);
int     clock_getres(clockid_t id, struct timespec *ts);
int     clock_settime(clockid_t id, const struct timespec *ts);   /* CLOCK_REALTIME only */
int     nanosleep(const struct timespec *req, struct timespec *rem);
int     timespec_get(struct timespec *ts, int base);
void    tzset(void);                 /* no-op: the offset is read on every localtime() */
#ifdef __cplusplus
}
#endif
#endif
