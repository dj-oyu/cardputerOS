/* Calendar helpers (H. Hinnant's days_from_civil / civil_from_days) and the
 * RX8130 register encoding.  Portable: also built by tests/host/power. */
#include "rtc_util.h"

int64_t rtcu_days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;                                   /* [0, 399]   */
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;  /* [0, 365]   */
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;           /* [0, 146096] */
    return era * 146097 + doe - 719468;
}

void rtcu_civil_from_days(int64_t z, int *y, int *m, int *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t dd = doy - (153 * mp + 2) / 5 + 1;
    int64_t mm = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)(yy + (mm <= 2));
    *m = (int)mm;
    *d = (int)dd;
}

int rtcu_days_in_month(int y, int m)
{
    static const uint8_t dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12)
        return 0;
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
        return 29;
    return dim[m - 1];
}

bool rtcu_tm_valid(const rtcu_tm_t *tm)
{
    return tm->mon >= 1 && tm->mon <= 12 && tm->day >= 1 &&
           tm->day <= rtcu_days_in_month(tm->year, tm->mon) &&
           tm->hour >= 0 && tm->hour < 24 && tm->min >= 0 && tm->min < 60 &&
           tm->sec >= 0 && tm->sec < 60;
}

int64_t rtcu_tm_to_unix(const rtcu_tm_t *tm)
{
    return rtcu_days_from_civil(tm->year, tm->mon, tm->day) * 86400 +
           tm->hour * 3600 + tm->min * 60 + tm->sec;
}

void rtcu_unix_to_tm(int64_t t, rtcu_tm_t *tm)
{
    int64_t days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400);
    int64_t rem = t - days * 86400;
    rtcu_civil_from_days(days, &tm->year, &tm->mon, &tm->day);
    tm->hour = (int)(rem / 3600);
    tm->min = (int)(rem % 3600 / 60);
    tm->sec = (int)(rem % 60);
    int64_t w = (days + 4) % 7;   /* 1970-01-01 was a Thursday */
    tm->wday = (int)(w < 0 ? w + 7 : w);
}

void rtcu_rx8130_encode(int64_t unix_seconds, uint8_t regs[7])
{
    rtcu_tm_t tm;
    rtcu_unix_to_tm(unix_seconds, &tm);
    int yy = tm.year - 2000;
    if (yy < 0)
        yy = 0;
    if (yy > 99)
        yy = 99;
    regs[0] = rtcu_bin2bcd(tm.sec);
    regs[1] = rtcu_bin2bcd(tm.min);
    regs[2] = rtcu_bin2bcd(tm.hour);
    regs[3] = (uint8_t)(1u << tm.wday);   /* one-hot weekday, bit 0 = Sunday */
    regs[4] = rtcu_bin2bcd(tm.day);
    regs[5] = rtcu_bin2bcd(tm.mon);
    regs[6] = rtcu_bin2bcd(yy);
}

int rtcu_rx8130_decode(const uint8_t r[7], int64_t *unix_seconds)
{
    uint8_t sec = r[0] & 0x7F, min = r[1] & 0x7F, hour = r[2] & 0x3F;
    uint8_t day = r[4] & 0x3F, mon = r[5] & 0x1F, year = r[6];
    if (!rtcu_bcd_valid(sec) || !rtcu_bcd_valid(min) || !rtcu_bcd_valid(hour) ||
        !rtcu_bcd_valid(day) || !rtcu_bcd_valid(mon) || !rtcu_bcd_valid(year))
        return -1;
    rtcu_tm_t tm = {
        .year = 2000 + rtcu_bcd2bin(year), .mon = rtcu_bcd2bin(mon), .day = rtcu_bcd2bin(day),
        .hour = rtcu_bcd2bin(hour), .min = rtcu_bcd2bin(min), .sec = rtcu_bcd2bin(sec),
    };
    if (!rtcu_tm_valid(&tm))
        return -1;
    *unix_seconds = rtcu_tm_to_unix(&tm);
    return 0;
}
