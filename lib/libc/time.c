/* <time.h>, <sys/time.h> and the sleeping functions of <unistd.h>.
 *
 * Calendar conversion uses the days-from-civil algorithms (proleptic
 * Gregorian, valid for the whole 64-bit time_t range that fits an int year).
 * Local time = UTC + setting "time.tz_offset_min" (minutes east of UTC). */
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <ctype.h>
#include <cz/kernel.h>
#include <cz/services.h>

/* ---- clocks ------------------------------------------------------------------ */
time_t time(time_t *t)
{
    time_t now = (time_t)cz_wallclock();
    if (t)
        *t = now;
    return now;
}

clock_t clock(void) { return (clock_t)cz_time_us(); }

double difftime(time_t a, time_t b) { return (double)a - (double)b; }

/* Realtime with microsecond resolution: cz_wallclock() only has whole
 * seconds, so the sub-second part is the monotonic time since we saw that
 * second begin.  tv_sec always equals cz_wallclock(). */
static i64 rt_base_s;
static u64 rt_base_us;
static bool rt_valid;

static void realtime_us(i64 *sec, long *usec)
{
    i64 w = cz_wallclock();
    u64 m = cz_time_us();
    if (rt_valid) {
        u64 el = m - rt_base_us;
        i64 cs = rt_base_s + (i64)(el / 1000000);
        if (cs == w) {
            *sec = w;
            *usec = (long)(el % 1000000);
            return;
        }
        if (cs > w) {           /* RTC is slower than the timer: stay at the end of w */
            rt_base_s = w;
            rt_base_us = m - 999999;
            *sec = w;
            *usec = 999999;
            return;
        }
    }
    /* first call, or the wall clock moved on: the second starts now */
    rt_valid = true;
    rt_base_s = w;
    rt_base_us = m;
    *sec = w;
    *usec = 0;
}

int clock_gettime(clockid_t id, struct timespec *ts)
{
    switch (id) {
    case CLOCK_REALTIME:
    case CLOCK_REALTIME_COARSE: {
        i64 s;
        long us;
        realtime_us(&s, &us);
        ts->tv_sec = (time_t)s;
        ts->tv_nsec = us * 1000;
        return 0;
    }
    case CLOCK_MONOTONIC:
    case CLOCK_MONOTONIC_RAW:
    case CLOCK_MONOTONIC_COARSE:
    case CLOCK_BOOTTIME:
    case CLOCK_PROCESS_CPUTIME_ID:
    case CLOCK_THREAD_CPUTIME_ID: {
        u64 us = cz_time_us();
        ts->tv_sec = (time_t)(us / 1000000);
        ts->tv_nsec = (long)(us % 1000000) * 1000;
        return 0;
    }
    default:
        errno = EINVAL;
        return -1;
    }
}

int clock_getres(clockid_t id, struct timespec *ts)
{
    if (id < 0 || id > CLOCK_BOOTTIME) {
        errno = EINVAL;
        return -1;
    }
    if (ts) {
        ts->tv_sec = 0;
        ts->tv_nsec = 1000;
    }
    return 0;
}

int clock_settime(clockid_t id, const struct timespec *ts)
{
    if (id != CLOCK_REALTIME || !ts) {
        errno = id != CLOCK_REALTIME ? EPERM : EINVAL;
        return -1;
    }
    cz_wallclock_set(ts->tv_sec);
    rt_valid = false;
    return 0;
}

int timespec_get(struct timespec *ts, int base)
{
    if (base != TIME_UTC)
        return 0;
    clock_gettime(CLOCK_REALTIME, ts);
    return base;
}

int gettimeofday(struct timeval *tv, void *tzp)
{
    if (tv) {
        i64 s;
        long us;
        realtime_us(&s, &us);
        tv->tv_sec = (time_t)s;
        tv->tv_usec = us;
    }
    if (tzp) {
        struct timezone *tz = tzp;
        tz->tz_minuteswest = -cz_setting_get_int("time.tz_offset_min", 0);
        tz->tz_dsttime = 0;
    }
    return 0;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    if (!req || req->tv_nsec < 0 || req->tv_nsec >= 1000000000L || req->tv_sec < 0) {
        errno = EINVAL;
        return -1;
    }
    u64 us = (u64)req->tv_sec * 1000000u + ((u64)req->tv_nsec + 999) / 1000;
    if (us)
        cz_sleep_us(us);
    if (rem) {
        rem->tv_sec = 0;
        rem->tv_nsec = 0;
    }
    return 0;
}

int usleep(useconds_t us)
{
    if (us)
        cz_sleep_us(us);
    return 0;
}

unsigned sleep(unsigned seconds)
{
    if (seconds)
        cz_sleep_us((u64)seconds * 1000000u);
    return 0;
}

void tzset(void) {}

/* ---- calendar ------------------------------------------------------------------- */
static long long floordiv(long long a, long long b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); }

/* days since 1970-01-01 of y-m-d (m 1..12) */
static long long days_from_civil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    long long era = floordiv(y, 400);
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

static void civil_from_days(long long z, long long *y, unsigned *m, unsigned *d)
{
    z += 719468;
    long long era = floordiv(z, 146097);
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (long long)yoe + era * 400 + (*m <= 2);
}

static int is_leap(long long y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static struct tm *secs_to_tm(long long t, struct tm *tm)
{
    long long days = floordiv(t, 86400);
    long long secs = t - days * 86400;
    long long y;
    unsigned m, d;
    civil_from_days(days, &y, &m, &d);
    if (y - 1900 > INT_MAX || y - 1900 < INT_MIN) {
        errno = EOVERFLOW;
        return NULL;
    }
    tm->tm_year = (int)(y - 1900);
    tm->tm_mon = (int)m - 1;
    tm->tm_mday = (int)d;
    tm->tm_hour = (int)(secs / 3600);
    tm->tm_min = (int)(secs / 60 % 60);
    tm->tm_sec = (int)(secs % 60);
    tm->tm_wday = (int)((days % 7 + 11) % 7);   /* 1970-01-01 was a Thursday */
    tm->tm_yday = (int)(days - days_from_civil(y, 1, 1));
    tm->tm_isdst = 0;
    tm->tm_gmtoff = 0;
    tm->tm_zone = "UTC";
    return tm;
}

/* struct tm (any field out of range) -> seconds since the epoch, as UTC */
static long long tm_to_secs(const struct tm *tm)
{
    long long year = (long long)tm->tm_year + 1900;
    long long mon = tm->tm_mon;
    year += floordiv(mon, 12);
    mon -= floordiv(mon, 12) * 12;
    long long days = days_from_civil(year, (unsigned)mon + 1, 1) + (tm->tm_mday - 1);
    return days * 86400 + (long long)tm->tm_hour * 3600 + (long long)tm->tm_min * 60 + tm->tm_sec;
}

static long tz_offset(void)
{
    int m = cz_setting_get_int("time.tz_offset_min", 0);
    if (m < -24 * 60 || m > 24 * 60)
        m = 0;
    return (long)m * 60;
}

static const char *zone_name(long off, char *buf)
{
    if (!off)
        return "UTC";
    long a = off < 0 ? -off : off;
    buf[0] = off < 0 ? '-' : '+';
    buf[1] = (char)('0' + a / 36000);
    buf[2] = (char)('0' + a / 3600 % 10);
    buf[3] = (char)('0' + a / 600 % 6);
    buf[4] = (char)('0' + a / 60 % 10);
    buf[5] = 0;
    return buf;
}

struct tm *gmtime_r(const time_t *t, struct tm *out) { return secs_to_tm(*t, out); }

struct tm *gmtime(const time_t *t)
{
    static struct tm tm;
    return gmtime_r(t, &tm);
}

static char zone_buf[8];

struct tm *localtime_r(const time_t *t, struct tm *out)
{
    long off = tz_offset();
    if (!secs_to_tm((long long)*t + off, out))
        return NULL;
    out->tm_gmtoff = off;
    out->tm_zone = zone_name(off, zone_buf);
    return out;
}

struct tm *localtime(const time_t *t)
{
    static struct tm tm;
    return localtime_r(t, &tm);
}

time_t timegm(struct tm *tm)
{
    long long t = tm_to_secs(tm);
    struct tm n;
    if (!secs_to_tm(t, &n)) {
        errno = EOVERFLOW;
        return -1;
    }
    *tm = n;
    return (time_t)t;
}

time_t mktime(struct tm *tm)
{
    long off = tz_offset();
    long long t = tm_to_secs(tm) - off;
    struct tm n;
    if (!secs_to_tm(t + off, &n)) {
        errno = EOVERFLOW;
        return -1;
    }
    n.tm_gmtoff = off;
    n.tm_zone = zone_name(off, zone_buf);
    *tm = n;
    return (time_t)t;
}

time_t timelocal(struct tm *tm) { return mktime(tm); }

/* ---- text ---------------------------------------------------------------------- */
static const char *const wday_name[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const mon_name[] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };

char *asctime_r(const struct tm *tm, char *buf)
{
    const char *wd = (unsigned)tm->tm_wday < 7 ? wday_name[tm->tm_wday] : "???";
    const char *mn = (unsigned)tm->tm_mon < 12 ? mon_name[tm->tm_mon] : "???";
    snprintf(buf, 26, "%.3s %.3s%3d %.2d:%.2d:%.2d %d\n", wd, mn, tm->tm_mday, tm->tm_hour,
             tm->tm_min, tm->tm_sec, tm->tm_year + 1900);
    return buf;
}

char *asctime(const struct tm *tm)
{
    static char buf[32];
    return asctime_r(tm, buf);
}

char *ctime_r(const time_t *t, char *buf)
{
    struct tm tm;
    if (!localtime_r(t, &tm))
        return NULL;
    return asctime_r(&tm, buf);
}

char *ctime(const time_t *t)
{
    static char buf[32];
    return ctime_r(t, buf);
}

/* ISO 8601 week-based year and week number */
static int iso_week(const struct tm *tm, long long *iso_year)
{
    long long year = (long long)tm->tm_year + 1900;
    int wday = (tm->tm_wday + 6) % 7;              /* Monday = 0 */
    int week = (tm->tm_yday - wday + 10) / 7;
    if (week < 1) {
        year--;
        int pyday = tm->tm_yday + 365 + is_leap(year);
        week = (pyday - wday + 10) / 7;
    } else {
        int ydays = 365 + is_leap(year);
        if (tm->tm_yday - wday + 3 >= ydays)       /* Thursday of this week is next year */
            week = 1, year++;
    }
    *iso_year = year;
    return week;
}

typedef struct { char *s; size_t max, n; } sbuf_t;

static void sb_put(sbuf_t *b, const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++, b->n++)
        if (b->n < b->max)
            b->s[b->n] = s[i];
}

/* number with glibc style padding flags: pad '0' (default) / '_' (space) / '-' (none) */
static void sb_num(sbuf_t *b, long long v, int width, int flag)
{
    char tmp[32];
    int n = 0, neg = v < 0;
    unsigned long long u = neg ? 0ULL - (unsigned long long)v : (unsigned long long)v;
    do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    int digits = n + neg;
    char out[48];
    int o = 0;
    if (flag != '-') {
        char pc = flag == '_' ? ' ' : '0';
        if (pc == ' ')
            for (; digits < width; digits++) out[o++] = ' ';
        if (neg) out[o++] = '-';
        if (pc == '0')
            for (; digits < width; digits++) out[o++] = '0';
    } else if (neg) {
        out[o++] = '-';
    }
    while (n) out[o++] = tmp[--n];
    sb_put(b, out, (size_t)o);
}

static void sb_str(sbuf_t *b, const char *s, size_t len, int upper)
{
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (upper) c = (char)toupper((unsigned char)c);
        sb_put(b, &c, 1);
    }
}

static void do_strftime(sbuf_t *b, const char *fmt, const struct tm *tm)
{
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            sb_put(b, p, 1);
            continue;
        }
        p++;
        int flag = 0, upper = 0, width = -1;
        for (;; p++) {
            if (*p == '-' || *p == '_' || *p == '0') flag = *p;
            else if (*p == '^') upper = 1;
            else if (*p == '#') {}
            else if (*p == '+' && ((p[1] >= '0' && p[1] <= '9') || p[1] == 'Y' || p[1] == 'C' || p[1] == 'G')) {}
            else break;   /* a lone "%+" is the BSD date(1) format */
        }
        if (*p >= '1' && *p <= '9') {
            width = 0;
            while (*p >= '0' && *p <= '9') width = width * 10 + (*p++ - '0');
        }
        if (*p == 'E' || *p == 'O')
            p++;
#define NUM(v, w, defpad) sb_num(b, (v), width >= 0 ? width : (w), flag ? flag : (defpad))
        const char *s;
        long long iy;
        switch (*p) {
        case 0: return;
        case 'a': s = (unsigned)tm->tm_wday < 7 ? wday_name[tm->tm_wday] : "?"; sb_str(b, s, 3, upper); break;
        case 'A': s = (unsigned)tm->tm_wday < 7 ? wday_name[tm->tm_wday] : "?"; sb_str(b, s, strlen(s), upper); break;
        case 'b': case 'h':
            s = (unsigned)tm->tm_mon < 12 ? mon_name[tm->tm_mon] : "?"; sb_str(b, s, 3, upper); break;
        case 'B': s = (unsigned)tm->tm_mon < 12 ? mon_name[tm->tm_mon] : "?"; sb_str(b, s, strlen(s), upper); break;
        case 'c': do_strftime(b, "%a %b %e %H:%M:%S %Y", tm); break;
        case 'C': NUM(floordiv((long long)tm->tm_year + 1900, 100), 2, '0'); break;
        case 'd': NUM(tm->tm_mday, 2, '0'); break;
        case 'D': do_strftime(b, "%m/%d/%y", tm); break;
        case 'e': NUM(tm->tm_mday, 2, '_'); break;
        case 'F': do_strftime(b, "%Y-%m-%d", tm); break;
        case 'g': iso_week(tm, &iy); NUM(((iy % 100) + 100) % 100, 2, '0'); break;
        case 'G': iso_week(tm, &iy); NUM(iy, 4, '0'); break;
        case 'H': NUM(tm->tm_hour, 2, '0'); break;
        case 'I': NUM(tm->tm_hour % 12 ? tm->tm_hour % 12 : 12, 2, '0'); break;
        case 'j': NUM(tm->tm_yday + 1, 3, '0'); break;
        case 'k': NUM(tm->tm_hour, 2, '_'); break;
        case 'l': NUM(tm->tm_hour % 12 ? tm->tm_hour % 12 : 12, 2, '_'); break;
        case 'm': NUM(tm->tm_mon + 1, 2, '0'); break;
        case 'M': NUM(tm->tm_min, 2, '0'); break;
        case 'n': sb_put(b, "\n", 1); break;
        case 'p': sb_str(b, tm->tm_hour < 12 ? "AM" : "PM", 2, 0); break;
        case 'P': sb_str(b, tm->tm_hour < 12 ? "am" : "pm", 2, 0); break;
        case 'r': do_strftime(b, "%I:%M:%S %p", tm); break;
        case 'R': do_strftime(b, "%H:%M", tm); break;
        case 's': {
            struct tm c = *tm;
            NUM(tm_to_secs(&c) - c.tm_gmtoff, 1, '-');
            break;
        }
        case 'S': NUM(tm->tm_sec, 2, '0'); break;
        case 't': sb_put(b, "\t", 1); break;
        case 'T': do_strftime(b, "%H:%M:%S", tm); break;
        case 'u': NUM(tm->tm_wday ? tm->tm_wday : 7, 1, '0'); break;
        case 'U': NUM((tm->tm_yday + 7 - tm->tm_wday) / 7, 2, '0'); break;
        case 'V': NUM(iso_week(tm, &iy), 2, '0'); break;
        case 'w': NUM(tm->tm_wday, 1, '0'); break;
        case 'W': NUM((tm->tm_yday + 7 - (tm->tm_wday + 6) % 7) / 7, 2, '0'); break;
        case 'x': do_strftime(b, "%m/%d/%y", tm); break;
        case 'X': do_strftime(b, "%H:%M:%S", tm); break;
        case 'y': NUM((((long long)tm->tm_year + 1900) % 100 + 100) % 100, 2, '0'); break;
        case 'Y': NUM((long long)tm->tm_year + 1900, 1, '0'); break;
        case 'z': {
            long off = tm->tm_gmtoff;
            char z[8];
            long a = off < 0 ? -off : off;
            snprintf(z, sizeof z, "%c%02ld%02ld", off < 0 ? '-' : '+', a / 3600, a / 60 % 60);
            sb_put(b, z, strlen(z));
            break;
        }
        case 'Z': s = tm->tm_zone ? tm->tm_zone : ""; sb_str(b, s, strlen(s), upper); break;
        case '+': do_strftime(b, "%a %b %e %H:%M:%S %Z %Y", tm); break;
        case '%': sb_put(b, "%", 1); break;
        default:  /* unknown: copy literally */
            sb_put(b, "%", 1);
            sb_put(b, p, 1);
            break;
        }
#undef NUM
    }
}

size_t strftime(char *s, size_t max, const char *fmt, const struct tm *tm)
{
    sbuf_t b = { s, max, 0 };
    do_strftime(&b, fmt, tm);
    if (b.n >= max) {
        if (max)
            s[0] = 0;
        return 0;
    }
    s[b.n] = 0;
    return b.n;
}

/* ---- strptime (common subset) ------------------------------------------------- */
static const char *get_num(const char *s, int min, int max, int maxdig, int *out)
{
    int v = 0, n = 0, neg = 0;
    while (isspace((unsigned char)*s)) s++;
    if (*s == '-' && min < 0) { neg = 1; s++; }
    else if (*s == '+') s++;
    while (n < maxdig && *s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); n++; }
    if (!n) return NULL;
    if (neg) v = -v;
    if (v < min || v > max) return NULL;
    *out = v;
    return s;
}

static const char *get_name(const char *s, const char *const *names, int count, int *out)
{
    while (isspace((unsigned char)*s)) s++;
    for (int i = 0; i < count; i++) {
        size_t full = strlen(names[i]);
        if (strncasecmp(s, names[i], full) == 0) { *out = i; return s + full; }
        if (strncasecmp(s, names[i], 3) == 0) { *out = i; return s + 3; }
    }
    return NULL;
}

char *strptime(const char *s, const char *fmt, struct tm *tm)
{
    int v, pm = -1, have_yday = 0, century = -1, yy = -1;
    for (const char *p = fmt; *p && s; p++) {
        if (isspace((unsigned char)*p)) {
            while (isspace((unsigned char)*s)) s++;
            continue;
        }
        if (*p != '%') {
            if (*s++ != *p) return NULL;
            continue;
        }
        p++;
        if (*p == 'E' || *p == 'O') p++;
        switch (*p) {
        case 'a': case 'A': s = get_name(s, wday_name, 7, &tm->tm_wday); break;
        case 'b': case 'B': case 'h': s = get_name(s, mon_name, 12, &tm->tm_mon); break;
        case 'c': s = strptime(s, "%a %b %e %H:%M:%S %Y", tm); break;
        case 'C': if ((s = get_num(s, 0, 99, 2, &v))) century = v; break;
        case 'd': case 'e': s = get_num(s, 1, 31, 2, &tm->tm_mday); break;
        case 'D': case 'x': s = strptime(s, "%m/%d/%y", tm); break;
        case 'F': s = strptime(s, "%Y-%m-%d", tm); break;
        case 'H': case 'k': s = get_num(s, 0, 23, 2, &tm->tm_hour); break;
        case 'I': case 'l': if ((s = get_num(s, 1, 12, 2, &v))) tm->tm_hour = v % 12; break;
        case 'j': if ((s = get_num(s, 1, 366, 3, &v))) { tm->tm_yday = v - 1; have_yday = 1; } break;
        case 'm': if ((s = get_num(s, 1, 12, 2, &v))) tm->tm_mon = v - 1; break;
        case 'M': s = get_num(s, 0, 59, 2, &tm->tm_min); break;
        case 'n': case 't': while (isspace((unsigned char)*s)) s++; break;
        case 'p': case 'P':
            while (isspace((unsigned char)*s)) s++;
            if (strncasecmp(s, "am", 2) == 0) pm = 0;
            else if (strncasecmp(s, "pm", 2) == 0) pm = 1;
            else return NULL;
            s += 2;
            break;
        case 'r': s = strptime(s, "%I:%M:%S %p", tm); break;
        case 'R': s = strptime(s, "%H:%M", tm); break;
        case 's': {
            char *e;
            long long t = strtoll(s, &e, 10);
            if (e == s) return NULL;
            time_t tt = (time_t)t;
            if (!localtime_r(&tt, tm)) return NULL;
            s = e;
            break;
        }
        case 'S': s = get_num(s, 0, 61, 2, &tm->tm_sec); break;
        case 'T': case 'X': s = strptime(s, "%H:%M:%S", tm); break;
        case 'u': if ((s = get_num(s, 1, 7, 1, &v))) tm->tm_wday = v % 7; break;
        case 'w': s = get_num(s, 0, 6, 1, &tm->tm_wday); break;
        case 'y': if ((s = get_num(s, 0, 99, 2, &v))) yy = v; break;
        case 'Y': if ((s = get_num(s, -9999, 99999, 5, &v))) tm->tm_year = v - 1900; break;
        case 'z': {
            while (isspace((unsigned char)*s)) s++;
            if (*s == 'Z') { s++; tm->tm_gmtoff = 0; break; }
            int sign = *s == '-' ? -1 : 1;
            if (*s != '+' && *s != '-') return NULL;
            s++;
            int hh, mm = 0;
            if (!(s = get_num(s, 0, 24, 2, &hh))) return NULL;
            if (*s == ':') s++;
            if (*s >= '0' && *s <= '9' && !(s = get_num(s, 0, 59, 2, &mm))) return NULL;
            tm->tm_gmtoff = sign * (hh * 3600L + mm * 60L);
            break;
        }
        case 'Z': while (isalpha((unsigned char)*s)) s++; break;
        case '%': if (*s++ != '%') return NULL; break;
        default: return NULL;
        }
    }
    if (!s)
        return NULL;
    if (pm == 1 && tm->tm_hour < 12) tm->tm_hour += 12;
    if (pm == 0 && tm->tm_hour == 12) tm->tm_hour = 0;
    if (yy >= 0)
        tm->tm_year = century >= 0 ? century * 100 + yy - 1900 : (yy < 69 ? yy + 100 : yy);
    else if (century >= 0)
        tm->tm_year = century * 100 - 1900;
    (void)have_yday;
    return (char *)s;
}
