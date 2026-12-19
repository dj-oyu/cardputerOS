/* Board power sensing extras: fuel gauge details, RTC status, power-fail
 * (owner: drivers/board).  The basic APIs are cz_battery_get() and
 * cz_rtc_get()/cz_rtc_set() in cz/hal.h.                                   */
#pragma once
#include <cz/types.h>

/* ---- battery (BQ27220 on hardware, PV in the emulator) ------------------- */
typedef struct {
    const char *source;      /* "bq27220", "pv" */
    bool valid;              /* a battery was measured */
    int  percent;            /* RelativeStateOfCharge 0..100, -1 unknown */
    int  millivolts;         /* -1 unknown */
    int  current_ma;         /* + charging / - discharging; CZ_BAT_UNKNOWN if n/a */
    int  avg_current_ma;     /* CZ_BAT_UNKNOWN if n/a */
    int  time_to_empty_min;  /* -1 n/a (not discharging / unknown) */
    int  time_to_full_min;   /* -1 n/a */
    int  temp_dc;            /* battery temperature in 0.1 degC; CZ_BAT_UNKNOWN */
    int  remaining_mah, full_mah, design_mah;   /* -1 unknown */
    int  cycle_count;        /* -1 unknown */
    int  health_pct;         /* StateOfHealth, -1 unknown */
    u16  flags;              /* gauge BatteryStatus() raw, 0 if n/a */
    bool charging;
    bool external_power;
    bool full;
    bool shutdown_requested; /* gauge says: shut down now (SYSDWN / FD) */
} cz_battery_info_t;
#define CZ_BAT_UNKNOWN (-100000)
int  cz_battery_info(cz_battery_info_t *out);   /* 0 or -CZ_ENODEV / -CZ_EIO */
/* BQ27220 data memory configuration (hardware only).  The gauge forgets its
 * configuration on a power-on reset of its own (new/disconnected/deeply
 * discharged pack); it is reprogrammed at boot like M5Stack's Linux driver
 * does (1750 mAh pack, CEDV profile) when DesignCapacity() != 1750.
 * cz_battery_gauge_configure(): thread context, blocks up to ~10 s; returns
 * 0 already configured, 1 programmed, <0 error.  force = rewrite all values. */
enum { CZ_BAT_CFG_NOT_RUN = 1, CZ_BAT_CFG_RUNNING = 2, CZ_BAT_CFG_OK = 3, CZ_BAT_CFG_PROGRAMMED = 4 };
int  cz_battery_gauge_configure(bool force);
int  cz_battery_gauge_config_state(void);       /* CZ_BAT_CFG_* or <0 = last error */
/* Backend registration (drivers/board internal) */
typedef int (*cz_battery_info_fn)(cz_battery_info_t *out);
void cz_battery_register_info(cz_battery_info_fn fn);

/* ---- RTC ------------------------------------------------------------------ */
typedef struct {
    const char *name;        /* "rx8130", "pv", NULL if none */
    bool present;
    bool valid;              /* holds a valid time (no power loss since last set) */
    bool lost_power;         /* VLF was set at boot: time was lost */
    u32  writes;             /* times the RTC was written since boot */
} cz_rtc_info_t;
void cz_rtc_info(cz_rtc_info_t *out);
/* Write cz_wallclock() into the RTC if it differs by more than 2 s (or the
 * RTC is invalid) and the wall clock looks sane (>= 2024).  Returns 1 if
 * written, 0 if not needed, <0 error.  Called at shutdown; network time code
 * may call it after an SNTP sync. */
int  cz_rtc_sync_from_wallclock(void);
void cz_rtc_set_info(const cz_rtc_info_t *info);   /* backend internal */

/* ---- power-fail input (GPIO6, hardware only) --------------------------------- */
bool cz_powerfail_armed(void);
