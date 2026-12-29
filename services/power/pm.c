/* Power manager: display state machine (ACTIVE -> DIM -> SLEEP), CPU
 * frequency governor, power button, battery monitor.  See cz/power_pm.h.
 *
 * Threading: the decision logic (pm_core.c) runs wherever an event happens
 * (input hook in the UI thread, cz_timer callbacks in the timer thread, API
 * calls) — it never blocks.  Everything that blocks (display power/backlight
 * which talk SPI/I2C, mailbox clock changes, battery I2C reads, shutdown)
 * runs in the "pm" thread, woken through pm_post().  No polling: one-shot
 * cz_timers are armed for the next timeout / governor sample only. */
#include "pm_priv.h"
#ifdef CZ_CLOCK_BENCH
#include <cz/pm.h>
#endif
#include <cz/hal.h>
#include <cz/keys.h>
#include <cz/ui.h>
#include <cz/smp.h>
#include <cz/pv_guest.h>
#include <cz/board_power.h>
#include <string.h>
#include <stdio.h>

#define TAG                 "power"
#define DEF_DIM_S           20
#define DEF_SLEEP_S         60
#define SIM_MIN_MHZ         600     /* emulator: QEMU ignores clock changes */
#define SIM_MAX_MHZ         1000
#define POWER_LONG_MS       1500
#define CONFIRM_TIMEOUT_MS  8000
#define BAT_PERIOD_MS       60000
#define BAT_RECHECK_MS      10000
#define CORES_LOW_PCT       10      /* one core below this charge: the peak current of four pulls the voltage down */
#define CORES_HOT_MC        75000   /* the firmware throttles at 80-85 C */
#define CORES_HOT           2
#define BTN_DEDUP_MS        300     /* PV counter vs CZ_KEY_POWER of the same press */
#define WAKE_BOOST_MS       300
#define MAX_LISTENERS       8

u64 cz_v3d_busy_us(void) __attribute__((weak));     /* drivers/vc/v3d.c */

static struct {
    bool ready;
    pmc_sm_t  sm;
    pmc_gov_t gov;
    int  dim_s, sleep_s;
    bool external;
    int  hold_cpu;
    int  early_policy;
    int  applied_state;
    int  user_backlight;
    u32  applied_mhz;
    bool clock_sim;
    bool clock_err_logged;
    bool clock_locked;              /* core clock moved with the ARM clock: pinned to min */
    u32  core_hz;                   /* VPU core clock at boot (hardware) */
    u32  freq_changes;
    u32  gov_armed_ms;              /* period the governor timer was armed with, 0 = off */
    cz_timer_t idle_timer, gov_timer, bat_timer, bat_recheck, pwrkey_timer, confirm_timer;
    cz_waitq_t wq;
    volatile u32 events;
    /* input */
    u16  swallow_code;
    bool pwrkey_down, pwrkey_long;
    u64  pwrkey_ms, pv_btn_ms;
    volatile bool confirm_pending;
    u64  hook_seen_ms;
    /* idle statistics window (>= 1 s) */
    u64  win_t_us, win_idle_us;
    int  idle_permille;
    /* PV */
    u32  pv_btn_seen, pv_bat_seen, pv_chg_seen;
    bool host_off;                  /* PV host asked for shutdown */
    /* battery */
    int  bat_last_pct;
    int  bat_warned;
    int  bat_critical_hits;
    int  cores;                  /* limit given to cz_smp_set_limit(), 0: not yet */
    cz_pm_listener_t listeners[MAX_LISTENERS];
    int  nlisteners;
} pm = { .applied_state = CZ_PM_ACTIVE, .bat_warned = 101, .bat_last_pct = -1, .early_policy = -1 };

/* ======================================================================== */
void pm_post(u32 ev)
{
    cz_irqflags_t f = cz_irq_save();
    pm.events |= ev;
    cz_irq_restore(f);
    cz_waitq_wake_one(&pm.wq);
}

static void stats_update(u64 now_us)
{
    if (now_us - pm.win_t_us < 1000000)
        return;
    u64 idle = cz_idle_time_us();
    u64 dt = now_us - pm.win_t_us, di = idle - pm.win_idle_us;
    if (di > dt)
        di = dt;
    pm.idle_permille = (int)(di * 1000 / dt);
    pm.win_t_us = now_us;
    pm.win_idle_us = idle;
    if (cz_pv_present())
        CZ_PV_POWER->idle_permille = (u32)pm.idle_permille;
}

/* ---- governor timer --------------------------------------------------------- */
static void gov_timer_cb(cz_timer_t *t, void *arg);

static void gov_arm(u32 ms)
{
    pm.gov_armed_ms = ms;
    cz_timer_start(&pm.gov_timer, ms, 0, gov_timer_cb, NULL);
}

static void gov_rearm(void)
{
    if (pmc_gov_needs_sampling(&pm.gov, cz_time_us()))
        gov_arm(pm.gov.period_ms);
    else {
        cz_timer_stop(&pm.gov_timer);
        pm.gov_armed_ms = 0;
    }
}

/* Work that core 0 waits for and does not see in its own load: the GPU's, and that of cores that were lent out. */
static u64 gpu_time_us(void)
{
    return (PM_HAVE(cz_v3d_busy_us) ? cz_v3d_busy_us() : 0) + (PM_HAVE(cz_res_busy_us) ? cz_res_busy_us() : 0);
}

static void gov_timer_cb(cz_timer_t *t, void *arg)
{
    u64 now = cz_time_us();
    bool relaxed = pm.sm.state == PMC_SLEEP && pm.hold_cpu == 0;
    u32 want = pmc_gov_sample(&pm.gov, now, pmc_gov_idle(&pm.gov, cz_idle_time_us(), gpu_time_us()), relaxed);
    stats_update(now);
    if (want != pm.applied_mhz)
        pm_post(PM_EV_CLOCK);
    gov_rearm();
}

/* Activity / boost / hold: sample at the fast rate again. */
static void gov_kick(void)
{
    pmc_gov_kick(&pm.gov);
    if (pmc_gov_needs_sampling(&pm.gov, cz_time_us()) &&
        (pm.gov_armed_ms == 0 || pm.gov_armed_ms > PMC_GOV_PERIOD_MS))
        gov_arm(PMC_GOV_PERIOD_MS);
}

void cz_pm_work_starts(void)
{
    /* at the high clock already: the running period decides */
    if (!pm.ready || !pmc_gov_needs_sampling(&pm.gov, cz_time_us()) || pm.gov.cur_mhz == pm.gov.max_mhz)
        return;
    const cz_irqflags_t f = cz_irq_save();        /* the sampling timer */
    pmc_gov_start(&pm.gov, cz_time_us(), cz_idle_time_us(), gpu_time_us());
    cz_irq_restore(f);
    gov_arm(PMC_GOV_START_MS);
}

/* ---- display state ----------------------------------------------------------- */
static void idle_timer_cb(cz_timer_t *t, void *arg);

static void idle_rearm(void)
{
    i64 ms = pmc_sm_next_ms(&pm.sm, cz_time_ms());
    if (ms < 0)
        cz_timer_stop(&pm.idle_timer);
    else
        cz_timer_start(&pm.idle_timer, (u32)ms + 1, 0, idle_timer_cb, NULL);
}

static void state_changed(int old)
{
    if (pm.sm.state == old)
        return;
    pm_post(PM_EV_APPLY);
    idle_rearm();
    if (old == PMC_SLEEP) {
        pmc_gov_boost(&pm.gov, cz_time_us(), WAKE_BOOST_MS);   /* snappy wake-up */
        if (pmc_gov_target(&pm.gov, cz_time_us()) != pm.applied_mhz)
            pm_post(PM_EV_CLOCK);
        gov_kick();
    }
}

static void idle_timer_cb(cz_timer_t *t, void *arg)
{
    u64 now = cz_time_ms();
    /* key activity the input hook has not seen yet (events still queued or
     * no UI consumer) still counts as activity */
    u64 la = cz_input_last_activity_ms();
    if (la > pm.sm.last_activity_ms && pm.sm.state != PMC_SLEEP)
        pmc_sm_touch(&pm.sm, la);
    int old = pm.sm.state;
    pmc_sm_update(&pm.sm, now);
    if (pm.sm.state != old)
        state_changed(old);
    else
        idle_rearm();
}

static void apply_state(void)
{
    while (pm.applied_state != pm.sm.state) {
        int s = pm.sm.state, old = pm.applied_state;
        if (old == PMC_ACTIVE) {
            int bl = cz_display_get_backlight();
            if (bl > 0)
                pm.user_backlight = bl;
        }
        if (pm.user_backlight <= 0)
            pm.user_backlight = CZ_CLAMP(cz_setting_get_int("display.brightness", 60), 5, 100);
        switch (s) {
        case PMC_ACTIVE:
            if (!cz_display_is_on())
                cz_display_set_power(true);
            cz_display_set_backlight(pm.user_backlight);
            break;
        case PMC_DIM:
            if (!cz_display_is_on())
                cz_display_set_power(true);
            cz_display_set_backlight(pmc_dim_level(pm.user_backlight));
            break;
        case PMC_SLEEP:
            cz_display_set_backlight(0);
            cz_display_set_power(false);
            break;
        }
        pm.applied_state = s;
        cz_pv_set_state(s == PMC_SLEEP ? CZPV_STATE_SLEEP : CZPV_STATE_RUNNING);
        CZ_LOGI(TAG, "display %s -> %s (backlight %d%%)", pmc_state_name(old), pmc_state_name(s),
                cz_display_get_backlight());
        for (int i = 0; i < pm.nlisteners; i++)
            pm.listeners[i](old, s);
    }
}

/* ---- CPU clock ------------------------------------------------------------------ */
/* ARM clock changes go through the firmware with turbo handling ON
 * (skip_turbo = false), exactly like Linux' clk-raspberrypi.c ("we enable it
 * by default as turbo mode will alter multiple clocks at once").  Above
 * arm_freq_min the firmware switches to its turbo operating point, which
 * also raises the core voltage (over_voltage, default 1.35 V upper limit)
 * and the SDRAM clock; at the minimum it drops back to over_voltage_min.
 * With skip_turbo = true the ARM would run at arm_freq on the idle voltage,
 * a combination the firmware never uses (crash risk under load).
 * Turbo also moves the VPU core clock unless core_freq == core_freq_min
 * (config.txt pins both to 250 MHz: SPI/I2C dividers are derived from it).
 * Guard: on hardware the core clock is re-read after each change; if it
 * moved, the ARM clock is pinned to the minimum (= non-turbo point) for the
 * rest of the session. */
static void check_core_clock(void)
{
    u32 core = 0;
    if (cz_platform() != CZ_PLATFORM_HW || pm.clock_sim || !pm.core_hz || pm.clock_locked ||
        !PM_HAVE(cz_mbox_get_clock_rate) || cz_mbox_get_clock_rate(CZ_CLK_CORE, &core) < 0 ||
        core == pm.core_hz)
        return;
    CZ_LOGE(TAG, "VPU core clock changed with the ARM clock (%u -> %u MHz): set core_freq_min = "
            "core_freq in config.txt; CPU pinned to %u MHz", (unsigned)(pm.core_hz / 1000000u),
            (unsigned)(core / 1000000u), (unsigned)pm.gov.min_mhz);
    pm.clock_locked = true;
    pm.gov.max_mhz = pm.gov.min_mhz;
    pm.gov.cur_mhz = pm.gov.min_mhz;
    cz_mbox_set_clock_rate(CZ_CLK_ARM, pm.gov.min_mhz * 1000000u, false);
    pm.applied_mhz = pm.gov.min_mhz;
    if (cz_mbox_get_clock_rate(CZ_CLK_CORE, &core) == 0 && core != pm.core_hz)
        CZ_LOGE(TAG, "VPU core clock still %u MHz", (unsigned)(core / 1000000u));
}

#ifdef CZ_CLOCK_BENCH
/* A one-shot expiry also works under a fixed user policy with no governor
 * samples. Only the PM thread performs mailbox writes. The governor keeps
 * tracking demand so release follows the current policy and load. */
#define PM_EV_BENCH (1u << 8)
static struct {
    cz_mutex_t request;
    cz_sem_t done;
    cz_timer_t expiry;
    unsigned seconds;
    bool low, pending;
    u32 saved_v3d;
    int result;
} bench;

static void bench_expire(cz_timer_t *timer, void *arg)
{
    pm_post(PM_EV_BENCH);
}

static int bench_request(unsigned seconds, bool low)
{
    if (seconds > 600) return -CZ_EINVAL;
    if (!pm.ready || pm.clock_sim || cz_platform() != CZ_PLATFORM_HW || !pm.core_hz ||
        !PM_HAVE(cz_mbox_set_clock_rate) || !PM_HAVE(cz_mbox_get_clock_rate))
        return -CZ_ENODEV;
    cz_mutex_lock(&bench.request);
    bench.seconds = seconds;
    bench.low = low;
    bench.pending = true;
    pm_post(PM_EV_BENCH);
    int rc = cz_sem_wait(&bench.done, -1);
    if (!rc) rc = bench.result;
    cz_mutex_unlock(&bench.request);
    return rc;
}

int cz_pm_bench_clock(unsigned seconds) { return bench_request(seconds, false); }
int cz_pm_bench_low(unsigned seconds) { return bench_request(seconds, true); }

static int bench_change(unsigned seconds, bool low)
{
    cz_timer_stop(&bench.expiry);
    int rc = 0;
    if (bench.saved_v3d) {
        rc = cz_mbox_set_clock_rate(CZ_CLK_V3D, bench.saved_v3d, true);
        bench.saved_v3d = 0;
        check_core_clock();
    }
    if (pm.clock_locked) return -CZ_EIO;
    if (!seconds || rc < 0) return rc;
    u32 mhz = low ? pm.gov.min_mhz : pm.gov.max_mhz;
    rc = cz_mbox_set_clock_rate(CZ_CLK_ARM, mhz * 1000000u, false);
    if (rc < 0) return rc;
    check_core_clock();
    if (pm.clock_locked) return -CZ_EIO;
    if (mhz != pm.applied_mhz) pm.freq_changes++;
    pm.applied_mhz = mhz;
    u32 hz = 0;
    rc = cz_mbox_get_clock_rate(CZ_CLK_V3D, &hz);
    if (rc < 0 || !hz) return rc < 0 ? rc : -CZ_EIO;
    bench.saved_v3d = hz;
    cz_timer_start(&bench.expiry, seconds * 1000u, 0, bench_expire, NULL);
    return 0;
}
#endif

static void apply_clock(void)
{
#ifdef CZ_CLOCK_BENCH
    if (bench.saved_v3d) return;
#endif
    u32 want = pm.gov.cur_mhz;
    if (!want || want == pm.applied_mhz)
        return;
    int r = 0;
    if (PM_HAVE(cz_mbox_set_clock_rate))
        r = cz_mbox_set_clock_rate(CZ_CLK_ARM, want * 1000000u, false);
    else if (!pm.clock_sim)
        r = -CZ_ENOSYS;
    if (r < 0 && !pm.clock_sim && !pm.clock_err_logged) {
        CZ_LOGW(TAG, "setting ARM clock to %u MHz failed: %d", (unsigned)want, r);
        pm.clock_err_logged = true;
    }
    if (r >= 0)
        check_core_clock();
    if (pm.clock_locked)
        return;
    CZ_LOGD(TAG, "cpu %u -> %u MHz (load %d.%d%%)", (unsigned)pm.applied_mhz, (unsigned)want,
            pm.gov.load_permille / 10, pm.gov.load_permille % 10);
    pm.applied_mhz = want;
    pm.freq_changes++;
    if (cz_pv_present())
        CZ_PV_POWER->cpu_mhz = want;
}

static void clocks_init(u32 *min_mhz, u32 *max_mhz)
{
    u32 lo = 0, hi = 0, cur = 0;
    if (cz_platform() == CZ_PLATFORM_HW && PM_HAVE(cz_mbox_get_max_clock_rate) &&
        PM_HAVE(cz_mbox_get_min_clock_rate)) {
        if (cz_mbox_get_max_clock_rate(CZ_CLK_ARM, &hi) < 0)
            hi = 0;
        if (cz_mbox_get_min_clock_rate(CZ_CLK_ARM, &lo) < 0)
            lo = 0;
        if (PM_HAVE(cz_mbox_get_clock_rate) && cz_mbox_get_clock_rate(CZ_CLK_ARM, &cur) < 0)
            cur = 0;
    }
    if (hi && lo && hi >= lo) {
        *min_mhz = lo / 1000000u;
        *max_mhz = hi / 1000000u;
        pm.clock_sim = false;
        pm.applied_mhz = cur / 1000000u;
        if (PM_HAVE(cz_mbox_get_clock_rate) && cz_mbox_get_clock_rate(CZ_CLK_CORE, &pm.core_hz) < 0)
            pm.core_hz = 0;
    } else {
        /* QEMU's firmware model reports 700 MHz for everything and ignores
         * SET_CLOCK_RATE: simulate the CM0's 600..1000 MHz range so the
         * governor (and the emulator's CPU display) behave like hardware. */
        *min_mhz = SIM_MIN_MHZ;
        *max_mhz = SIM_MAX_MHZ;
        pm.clock_sim = true;
        pm.applied_mhz = 0;
    }
}

/* ---- power button / confirmation ------------------------------------------------ */
static void power_button_press(u64 now)
{
    int old = pm.sm.state;
    pmc_sm_toggle(&pm.sm, now);
    CZ_LOGI(TAG, "power button: %s", pm.sm.state == PMC_SLEEP ? "sleep" : "wake");
    state_changed(old);
}

static void confirm_timeout_cb(cz_timer_t *t, void *arg)
{
    if (pm.confirm_pending) {
        pm.confirm_pending = false;
        pm_post(PM_EV_CANCEL);
    }
}

void cz_pm_request_poweroff(void)
{
    if (!pm.ready || pm.confirm_pending)
        return;
    int old = pm.sm.state;
    pmc_sm_activity(&pm.sm, cz_time_ms());     /* the prompt must be visible */
    state_changed(old);
    pm.confirm_pending = true;
    cz_timer_start(&pm.confirm_timer, CONFIRM_TIMEOUT_MS, 0, confirm_timeout_cb, NULL);
    pm_post(PM_EV_CONFIRM);
}

static void pwrkey_long_cb(cz_timer_t *t, void *arg)
{
    if (pm.pwrkey_down) {
        pm.pwrkey_long = true;
        cz_pm_request_poweroff();
    }
}

static void handle_power_key(const cz_key_event_t *ev, u64 now)
{
    if (ev->action == CZ_KEY_PRESSED) {
        if (pm.pwrkey_down)
            return;
        pm.pwrkey_down = true;
        pm.pwrkey_long = false;
        cz_timer_start(&pm.pwrkey_timer, POWER_LONG_MS, 0, pwrkey_long_cb, NULL);
    } else if (ev->action == CZ_KEY_RELEASED && pm.pwrkey_down) {
        pm.pwrkey_down = false;
        cz_timer_stop(&pm.pwrkey_timer);
        if (!pm.pwrkey_long && now - pm.pv_btn_ms >= BTN_DEDUP_MS) {
            pm.pwrkey_ms = now;
            power_button_press(now);
        }
    }
}

/* ---- input hook (UI thread, before the event reaches the app) ------------------- */
static bool pm_input_hook(const cz_key_event_t *ev)
{
    if (!pm.ready)
        return false;
    u64 now = cz_time_ms();
    pm.hook_seen_ms = now;

    if (pm.confirm_pending) {               /* power-off prompt: next press decides */
        if (ev->action == CZ_KEY_PRESSED && ev->code != CZ_KEY_POWER) {
            bool yes = ev->code == CZ_KEY_ENTER || ev->ch == 'y' || ev->ch == 'Y';
            pm.confirm_pending = false;
            cz_timer_stop(&pm.confirm_timer);
            pm.swallow_code = ev->code;
            pm_post(yes ? PM_EV_POWEROFF : PM_EV_CANCEL);
        }
        if (ev->code == CZ_KEY_POWER && ev->action == CZ_KEY_RELEASED)
            pm.pwrkey_down = false;
        return true;
    }
    if (ev->code == CZ_KEY_POWER) {
        handle_power_key(ev, now);
        return true;
    }
    if (pm.swallow_code && ev->code == pm.swallow_code && ev->action != CZ_KEY_PRESSED) {
        if (ev->action == CZ_KEY_RELEASED)
            pm.swallow_code = 0;
        pmc_sm_touch(&pm.sm, now);
        return true;
    }
    if (ev->action != CZ_KEY_PRESSED) {      /* release / repeat */
        if (pm.sm.state == PMC_SLEEP)
            return true;
        pmc_sm_touch(&pm.sm, now);
        return false;
    }
    int old = pm.sm.state;
    bool consume = pmc_sm_activity(&pm.sm, now);
    state_changed(old);
    gov_kick();
    if (consume) {
        pm.swallow_code = ev->code;
        CZ_LOGD(TAG, "wake key %u consumed", ev->code);
    }
    return consume;
}

/* ---- PV (emulator) poller: power button, battery changes, stats --------------- */
static void pm_pv_poll(void)
{
    volatile struct czpv_power *p = CZ_PV_POWER;
    u64 now = cz_time_ms();
    /* emulator window closed: acknowledge at once (the host waits 1.5 s for the
     * ack, then 1 s for guest_state POWEROFF) and power off from the pm thread */
    if (CZ_PV_HDR->host_request == CZPV_REQ_SHUTDOWN) {
        CZ_PV_HDR->host_request = CZPV_REQ_NONE;
        if (!pm.host_off) {
            pm.host_off = true;
            pm_post(PM_EV_HOSTOFF);
        }
    }
    u32 c = p->power_btn_count;
    if (c != pm.pv_btn_seen) {
        u32 n = c - pm.pv_btn_seen;
        pm.pv_btn_seen = c;
        if (now - pm.pwrkey_ms >= BTN_DEDUP_MS) {
            pm.pv_btn_ms = now;
            for (u32 i = 0; i < (n & 1); i++)
                power_button_press(now);
        }
    }
    if (p->battery_pct != pm.pv_bat_seen || p->charging != pm.pv_chg_seen) {
        pm.pv_bat_seen = p->battery_pct;
        pm.pv_chg_seen = p->charging;
        pm_post(PM_EV_BATTERY);
    }
    /* Fallback when no UI thread consumes input: a key pushed while asleep
     * that the hook did not see within 150 ms still wakes the display. */
    u64 la = cz_input_last_activity_ms();
    if (pm.sm.state == PMC_SLEEP && la > pm.sm.state_since_ms && la > pm.hook_seen_ms &&
        now - la > 150) {
        int old = pm.sm.state;
        pmc_sm_activity(&pm.sm, la);
        CZ_LOGD(TAG, "wake by unconsumed key activity");
        state_changed(old);
    }
    stats_update(cz_time_us());
}

/* ---- worker cores (cz/smp.h) ----------------------------------------------------- */
/* How many cores computations may use: power.cores, but one with the powersave
 * policy or a nearly empty battery, and two when the SoC is hot.  Checked with the battery, once
 * a minute, and when the policy changes. */
static void cores_update(bool low_battery)
{
    int n = CZ_CLAMP(cz_setting_get_int("power.cores", CZ_MAX_CORES), 1, CZ_MAX_CORES);
    u32 mc;
    if (n > CORES_HOT && PM_HAVE(cz_mbox_get_temperature) && cz_platform() == CZ_PLATFORM_HW &&
        cz_mbox_get_temperature(&mc) == 0 && mc >= CORES_HOT_MC)
        n = CORES_HOT;
    if (low_battery || pm.gov.policy == CZ_PM_POLICY_POWERSAVE)
        n = 1;
    if (n == pm.cores)
        return;
    pm.cores = n;
    cz_smp_set_limit(n);
    CZ_LOGI(TAG, "computations use up to %d cores", n);
}

/* ---- battery monitor -------------------------------------------------------------- */
static void bat_timer_cb(cz_timer_t *t, void *arg) { pm_post(PM_EV_BATTERY); }

static u32 display_sleep_ms(void)
{
    int floor_s = CZ_CLAMP(cz_setting_get_int("power.external_sleep_s", 10800), 0, 86400);
    return pmc_sleep_ms(pm.sleep_s, floor_s, pm.external);
}

static void battery_check(void)
{
    cz_battery_info_t b;
    bool valid = cz_battery_info(&b) == 0;
    pm.external = valid && (b.charging || b.external_power);
    u32 timeout = display_sleep_ms();
    if (timeout != pm.sm.sleep_ms) {
        /* A cable change is not activity. Preserve dim, manual sleep and idle age. */
        pm.sm.sleep_ms = timeout;
        idle_rearm();
        CZ_LOGI(TAG, "auto sleep %u s (%s)", timeout / 1000u, pm.external ? "external" : "battery");
    }
    if (!valid || b.percent < 0) {
        cores_update(false);
        return;
    }
    cores_update(b.percent <= CORES_LOW_PCT && !b.charging && !b.external_power);
    if (b.percent != pm.bat_last_pct) {
        CZ_LOGI(TAG, "battery %d%%%s%s", b.percent, b.charging ? " charging" : "",
                b.external_power && !b.charging ? " (external power)" : "");
        pm.bat_last_pct = b.percent;
    }
    if (b.charging || b.external_power) {
        pm.bat_warned = 101;
        pm.bat_critical_hits = 0;
        return;
    }
    int crit = cz_setting_get_int("power.critical_pct", 2);
    if ((crit > 0 && b.percent <= crit) || b.shutdown_requested) {
        pm.bat_critical_hits++;
        CZ_LOGW(TAG, "battery critical: %d%% (check %d/2)", b.percent, pm.bat_critical_hits);
        if (pm.bat_critical_hits >= 2) {
            cz_ui_notify("Battery", "Battery empty: powering off");
            cz_sleep_ms(1000);
            cz_pm_shutdown(CZ_SHUTDOWN_BATTERY);
        }
        cz_timer_start(&pm.bat_recheck, BAT_RECHECK_MS, 0, bat_timer_cb, NULL);
        return;
    }
    pm.bat_critical_hits = 0;
    static const int levels[] = { 5, 10, 15 };
    for (int i = 0; i < (int)CZ_ARRAY_SIZE(levels); i++) {
        if (b.percent <= levels[i] && pm.bat_warned > levels[i]) {
            pm.bat_warned = levels[i];
            char msg[48];
            snprintf(msg, sizeof(msg), "Battery low: %d%%", b.percent);
            CZ_LOGW(TAG, "%s", msg);
            cz_ui_notify("Battery", msg);
            break;
        }
    }
    if (b.percent > 20)
        pm.bat_warned = 101;
}

/* ---- pm thread ------------------------------------------------------------------ */
static void pm_thread(void *arg)
{
    for (;;) {
        cz_irqflags_t f = cz_irq_save();
        while (!pm.events)
            cz_waitq_wait(&pm.wq, -1);
        u32 ev = pm.events;
        pm.events = 0;
        cz_irq_restore(f);

        if (ev & PM_EV_POWERFAIL)
            pm_powerfail_check();
        if (ev & PM_EV_APPLY)
            apply_state();
#ifdef CZ_CLOCK_BENCH
        if ((ev & PM_EV_BENCH) && (bench.pending || !bench.expiry.active)) {
            bool pending = bench.pending;
            int rc = bench_change(pending ? bench.seconds : 0, bench.low);
            apply_clock();
            if (pending) {
                bench.pending = false;
                bench.result = rc;
                cz_sem_post(&bench.done);
            } else if (rc < 0) {
                CZ_LOGW(TAG, "benchmark clock release failed: %d", rc);
            }
        }
#endif
        if (ev & PM_EV_CLOCK)
            apply_clock();
        if (ev & PM_EV_CONFIRM) {
            CZ_LOGI(TAG, "power off? (Enter = yes, any other key = no)");
            cz_ui_toast("Power off?  Enter = yes, other key = no", CONFIRM_TIMEOUT_MS);
        }
        if (ev & PM_EV_CANCEL) {
            CZ_LOGI(TAG, "power off cancelled");
            cz_ui_toast("Power off cancelled", 1500);
        }
        if (ev & PM_EV_HOSTOFF) {
            CZ_LOGW(TAG, "emulator closed: powering off");
            cz_pm_shutdown(CZ_SHUTDOWN_POWEROFF);   /* no toast delay: the host is waiting */
        }
        if (ev & PM_EV_POWEROFF) {
            cz_ui_toast("Powering off...", 3000);
            cz_sleep_ms(300);               /* let the UI draw the message */
            cz_pm_shutdown(CZ_SHUTDOWN_POWEROFF);
        }
        if (ev & PM_EV_BATTERY)
            battery_check();
    }
}

/* ======================= public API ============================================= */
int cz_pm_state(void) { return pm.sm.state; }

void cz_pm_activity(void)
{
    if (!pm.ready)
        return;
    int old = pm.sm.state;
    pmc_sm_activity(&pm.sm, cz_time_ms());
    state_changed(old);
    gov_kick();
}

void cz_pm_wake(void) { cz_pm_activity(); }

void cz_pm_sleep_now(void)
{
    if (!pm.ready)
        return;
    int old = pm.sm.state;
    pmc_sm_sleep(&pm.sm, cz_time_ms());
    state_changed(old);
}

void cz_pm_power_button(void)
{
    if (pm.ready)
        power_button_press(cz_time_ms());
}

void cz_pm_set_timeouts(int dim_s, int sleep_s)
{
    pm.dim_s = CZ_CLAMP(dim_s, 0, 86400);
    pm.sleep_s = CZ_CLAMP(sleep_s, 0, 86400);
    if (!pm.ready)
        return;
    int old = pm.sm.state;
    pmc_sm_set_timeouts(&pm.sm, cz_time_ms(), (u32)pm.dim_s * 1000u, display_sleep_ms());
    state_changed(old);
    idle_rearm();
    CZ_LOGI(TAG, "timeouts: dim %d s, sleep %d s", pm.dim_s, (int)(pm.sm.sleep_ms / 1000u));
}

static void hold(int what, int delta)
{
    if (what & CZ_PM_HOLD_CPU) {
        pm.hold_cpu = CZ_MAX(pm.hold_cpu + delta, 0);
        if (pm.ready)
            gov_kick();
    }
    if (what & CZ_PM_HOLD_WAIT)
        pm.sm.wait = CZ_MAX(pm.sm.wait + delta, 0);
    if (what & CZ_PM_HOLD_DISPLAY) {
        if (!pm.ready) {
            pm.sm.hold_display = CZ_MAX(pm.sm.hold_display + delta, 0);
            return;
        }
        int old = pm.sm.state;
        pmc_sm_hold_display(&pm.sm, cz_time_ms(), delta);
        state_changed(old);
        idle_rearm();
    }
}
void cz_pm_hold(int what) { hold(what, +1); }
void cz_pm_release(int what) { hold(what, -1); }

int cz_pm_cpu_mhz(void) { return (int)pm.applied_mhz; }
int cz_pm_get_cpu_policy(void) { return pm.gov.policy; }

void cz_pm_set_cpu_policy(int policy)
{
    if (policy < CZ_PM_POLICY_POWERSAVE || policy > CZ_PM_POLICY_PERFORMANCE)
        return;
    if (!pm.ready) {
        pm.early_policy = policy;       /* honoured by power_pm_init */
        return;
    }
    pmc_gov_set_policy(&pm.gov, policy);
    if (pmc_gov_target(&pm.gov, cz_time_us()) != pm.applied_mhz)
        pm_post(PM_EV_CLOCK);
    gov_rearm();
    pm_post(PM_EV_BATTERY);         /* the core limit follows the policy */
    CZ_LOGI(TAG, "cpu policy %s", pmc_policy_name(policy));
}

void cz_pm_request_boost(int ms)
{
    if (!pm.ready || ms <= 0)
        return;
    u64 now = cz_time_us();
    pmc_gov_boost(&pm.gov, now, (u32)ms);
    if (pmc_gov_target(&pm.gov, now) != pm.applied_mhz)
        pm_post(PM_EV_CLOCK);
    gov_kick();
}

int cz_pm_add_listener(cz_pm_listener_t fn)
{
    if (pm.nlisteners >= MAX_LISTENERS)
        return -CZ_ENOSPC;
    pm.listeners[pm.nlisteners++] = fn;
    return 0;
}

const char *cz_pm_state_name(int state) { return pmc_state_name(state); }
const char *cz_pm_policy_name(int policy) { return pmc_policy_name(policy); }

void cz_pm_get_info(cz_pm_info_t *o)
{
    memset(o, 0, sizeof(*o));
    u64 now_us = cz_time_us();
    if (pm.ready)
        stats_update(now_us);
    o->state = pm.sm.state;
    o->dim_s = pm.dim_s;
    o->sleep_s = pm.sm.sleep_ms / 1000u;
    o->next_transition_ms = pm.ready ? (int)pmc_sm_next_ms(&pm.sm, now_us / 1000) : -1;
    o->hold_cpu = pm.hold_cpu;
    o->hold_display = pm.sm.hold_display;
    o->policy = pm.gov.policy;
    o->cpu_mhz = (int)pm.applied_mhz;
    o->min_mhz = (int)pm.gov.min_mhz;
    o->max_mhz = (int)pm.gov.max_mhz;
    o->cpu_clock_simulated = pm.clock_sim;
    o->load_permille = pm.gov.load_permille;
    o->idle_permille = pm.idle_permille;
    o->sample_ms = pm.gov_timer.active ? (int)pm.gov_armed_ms : 0;
    o->boost_ms_left = pm.gov.boost_until_us > now_us ? (int)((pm.gov.boost_until_us - now_us) / 1000) : 0;
    o->freq_changes = pm.freq_changes;
    o->transitions = pm.sm.transitions;
    o->idle_us = cz_idle_time_us();
    o->uptime_ms = now_us / 1000;
    o->confirm_pending = pm.confirm_pending;
}

/* ======================= init ===================================================== */
static int power_pm_init(void)
{
    u64 now_ms = cz_time_ms(), now_us = cz_time_us();
    pm.dim_s = CZ_CLAMP(cz_setting_get_int("power.dim_s", DEF_DIM_S), 0, 86400);
    pm.sleep_s = CZ_CLAMP(cz_setting_get_int("power.sleep_s", DEF_SLEEP_S), 0, 86400);
    int hold_disp = pm.sm.hold_display;          /* holds taken before init */
    pmc_sm_init(&pm.sm, now_ms, (u32)pm.dim_s * 1000u, display_sleep_ms());
    pm.sm.hold_display = hold_disp;

    u32 min_mhz, max_mhz;
    clocks_init(&min_mhz, &max_mhz);
    int policy = pm.early_policy >= 0 ? pm.early_policy
                 : cz_setting_get_int("power.cpu_policy", CZ_PM_POLICY_ONDEMAND);
    pmc_gov_init(&pm.gov, policy, min_mhz, max_mhz, now_us, cz_idle_time_us());
    pm.win_t_us = now_us;
    pm.win_idle_us = cz_idle_time_us();

    cz_waitq_init(&pm.wq);
#ifdef CZ_CLOCK_BENCH
    cz_mutex_init(&bench.request);
    cz_sem_init(&bench.done, 0);
#endif
    if (!cz_thread_create("pm", pm_thread, NULL, CZ_STACK_DEFAULT, CZ_PRIO_HIGH)) {
        CZ_LOGE(TAG, "cannot create pm thread");
        return -CZ_ENOMEM;
    }
    cz_input_add_hook(pm_input_hook);
    if (cz_pv_present()) {
        volatile struct czpv_power *p = CZ_PV_POWER;
        pm.pv_btn_seen = p->power_btn_count;
        pm.pv_bat_seen = p->battery_pct;
        pm.pv_chg_seen = p->charging;
        cz_pv_add_poller(pm_pv_poll);
    }
    pm.ready = true;

    idle_rearm();
    gov_rearm();
    cz_timer_start(&pm.bat_timer, BAT_PERIOD_MS, BAT_PERIOD_MS, bat_timer_cb, NULL);
    pm_post(PM_EV_CLOCK | PM_EV_BATTERY);
    pm_powerfail_init();
    pm_trim_boot();
    CZ_LOGI(TAG, "pm: dim %d s, sleep %d s, cpu %s %u-%u MHz%s", pm.dim_s, pm.sleep_s,
            pmc_policy_name(pm.gov.policy), (unsigned)min_mhz, (unsigned)max_mhz,
            pm.clock_sim ? " (simulated)" : "");
    return 0;
}
CZ_INIT(power_pm_init, CZ_INIT_SERVICE);
