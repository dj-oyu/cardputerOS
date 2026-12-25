/* Power manager extras (owner: services/power).  The core API (cz_pm_state,
 * cz_pm_activity, cz_pm_set_timeouts, cz_pm_hold/release, cz_pm_cpu_mhz,
 * cz_pm_set_cpu_policy, cz_pm_request_boost) is in cz/services.h.
 *
 * States: ACTIVE -> DIM (backlight ~20 %, after power.dim_s, default 20 s)
 *         -> SLEEP (backlight off + panel sleep, after power.sleep_s, default 60 s).
 * Timeouts are measured from the last key press / cz_pm_activity(); 0 = never.
 * Any key wakes from SLEEP and that key is consumed (not delivered to apps).
 * The power button (PV button / CZ_KEY_POWER) toggles sleep; holding
 * CZ_KEY_POWER >= 1.5 s asks for power-off confirmation (Enter = yes).
 * CPU: firmware ARM clock via the mailbox; policies powersave (min clock),
 * ondemand (250 ms load samples: >70 % -> max, <30 % -> min), performance.
 * Settings: power.dim_s, power.sleep_s, power.cpu_policy (0/1/2),
 *           power.critical_pct (auto power-off level, default 2, 0 = off),
 *           power.trim (boot power trimming of unused SoC blocks: 0 off,
 *           1 default = USB + domains reported on except HDMI/VEC, 2 = also HDMI/VEC).
 */
#pragma once
#include <cz/types.h>
#include <cz/services.h>

typedef struct {
    int  state;                 /* CZ_PM_* */
    int  dim_s, sleep_s;        /* configured timeouts, 0 = never */
    int  next_transition_ms;    /* until the next timeout transition, -1 none */
    int  hold_cpu, hold_display;
    int  policy;                /* CZ_PM_POLICY_* */
    int  cpu_mhz, min_mhz, max_mhz;
    bool cpu_clock_simulated;   /* emulator: the mailbox ignores clock changes */
    int  load_permille;         /* busy ratio of the last governor sample */
    int  idle_permille;         /* idle ratio over the last >= 1 s window */
    int  sample_ms;             /* current governor sampling period (0 = not sampling) */
    int  boost_ms_left;
    u32  freq_changes;          /* mailbox clock changes since boot */
    u32  transitions;           /* display state changes since boot */
    u64  idle_us;               /* total WFI time */
    u64  uptime_ms;
    bool confirm_pending;       /* power-off prompt waiting for a key */
} cz_pm_info_t;
void cz_pm_get_info(cz_pm_info_t *out);
int  cz_pm_get_cpu_policy(void);
const char *cz_pm_state_name(int state);
const char *cz_pm_policy_name(int policy);

void cz_pm_sleep_now(void);          /* display off now (like a power-button press) */
void cz_pm_wake(void);               /* same as cz_pm_activity() */
void cz_pm_power_button(void);       /* short press: toggle sleep */
/* Ask the user to confirm power off on screen: the next key press decides
 * (Enter / y = power off, anything else or 8 s timeout = cancel). */
void cz_pm_request_poweroff(void);

/* State change listeners, called from the "pm" thread after the display was
 * switched (e.g. WiFi power save while the screen is off). Max 8. */
typedef void (*cz_pm_listener_t)(int old_state, int new_state);
int  cz_pm_add_listener(cz_pm_listener_t fn);

/* Shutdown hooks: run in registration order by cz_poweroff()/cz_reboot()
 * (and on power fail / empty battery) BEFORE settings are saved and the block
 * devices are synced.  Use them to close files, flush FatFs, mute the amp,
 * power down radios.  Thread context, keep them short (< 200 ms). Max 16. */
enum { CZ_SHUTDOWN_POWEROFF = 0, CZ_SHUTDOWN_REBOOT = 1, CZ_SHUTDOWN_POWERFAIL = 2,
       CZ_SHUTDOWN_BATTERY = 3 };
typedef void (*cz_shutdown_hook_t)(int reason);
int  cz_pm_add_shutdown_hook(cz_shutdown_hook_t fn);
/* Common path of cz_poweroff()/cz_reboot(): hooks, settings save, RTC write
 * back, block device sync, display off, board rails off, PV state, firmware
 * watchdog reboot/poweroff. */
CZ_NORETURN void cz_pm_shutdown(int reason);

/* Boot power trimming results (for `power trim`). */
typedef struct {
    int usb_off;             /* 0 ok, <0 error, 1 skipped */
    int domains_off;         /* firmware power domains switched off by us */
    int domains_failed;
    int domains_already_off; /* reported off by GET_DOMAIN_STATE: nothing sent */
    int domains_kept;        /* on, but possibly used by the firmware (HDMI/VEC) */
    int domains_unknown;     /* state query not supported: nothing sent */
    bool done;
} cz_pm_trim_info_t;
void cz_pm_trim_info(cz_pm_trim_info_t *out);
/* A device begins to work after a rest: the governor looks after 50 ms, then every 250 ms,
 * without a boost and without counting as activity of the user. */
void cz_pm_work_starts(void);
