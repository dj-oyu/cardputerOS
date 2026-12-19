/* Portable calendar / BCD helpers for the RX8130 RTC driver (host tested). */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    int year;    /* e.g. 2026 */
    int mon;     /* 1..12 */
    int day;     /* 1..31 */
    int hour, min, sec;
    int wday;    /* 0 = Sunday */
} rtcu_tm_t;

static inline uint8_t rtcu_bin2bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static inline int rtcu_bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static inline bool rtcu_bcd_valid(uint8_t v) { return (v & 0x0F) <= 9 && (v >> 4) <= 9; }

int64_t rtcu_days_from_civil(int y, int m, int d);
void    rtcu_civil_from_days(int64_t z, int *y, int *m, int *d);
int64_t rtcu_tm_to_unix(const rtcu_tm_t *tm);
void    rtcu_unix_to_tm(int64_t t, rtcu_tm_t *tm);
int     rtcu_days_in_month(int y, int m);
bool    rtcu_tm_valid(const rtcu_tm_t *tm);

/* RX8130 time registers 0x10..0x16: sec min hour week(one-hot) day month year(00-99, 2000+) */
void rtcu_rx8130_encode(int64_t unix_seconds, uint8_t regs[7]);
/* Returns 0 and the unix time, or -1 if the register contents are not a valid date. */
int  rtcu_rx8130_decode(const uint8_t regs[7], int64_t *unix_seconds);
