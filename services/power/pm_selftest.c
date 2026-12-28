/* Power manager self test in QEMU (emulator bridge), built with
 *   python3 tools/build.py -B build/power -D CZ_SELFTEST_POWER
 * and driven by tests/host/power/qemu_test.sh (czrun answers the
 * "pmtest: press power" / "pmtest: set battery 15" prompts).
 * Ends with "pmtest: PASS|FAIL n/m" and then powers the system off. */
#ifdef CZ_SELFTEST_POWER
#include "pm_priv.h"
#include <cz/hal.h>
#include <cz/keys.h>
#include <cz/pv_guest.h>
#include <cz/board_ioe.h>
#include <cz/board_power.h>

#define T "pmtest"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; CZ_LOGE(T, "FAIL line %d: %s", __LINE__, #c); } } while (0)

static bool wait_state(int s, int timeout_ms)
{
    u64 end = cz_time_ms() + (u64)timeout_ms;
    while (cz_pm_state() != s && cz_time_ms() < end)
        cz_sleep_ms(10);
    cz_sleep_ms(30);          /* let the pm thread apply the display change */
    return cz_pm_state() == s;
}

static bool wait_mhz(int mhz, int timeout_ms, int *took_ms)
{
    u64 t0 = cz_time_ms(), end = t0 + (u64)timeout_ms;
    while (cz_pm_cpu_mhz() != mhz && cz_time_ms() < end)
        cz_sleep_ms(5);
    if (took_ms)
        *took_ms = (int)(cz_time_ms() - t0);
    return cz_pm_cpu_mhz() == mhz;
}

/* Push a synthetic key event and read it back at once: returns true if it
 * was delivered, false if a hook consumed it.  Deterministic because the
 * scheduler is cooperative: nobody else runs between push and get. */
static bool key_delivered(u16 code, u8 action, u32 ch)
{
    cz_key_event_t ev = { .code = code, .action = action, .ch = ch };
    cz_input_push(&ev);
    cz_key_event_t got;
    int r = cz_input_get(&got, 0);
    return r == 1 && got.code == code && got.action == action;
}

static volatile bool busy_run;
static void busy_thread(void *arg)
{
    while (busy_run) {
        u64 t = cz_time_us() + 1000;
        while (cz_time_us() < t)
            ;
        cz_yield();
    }
}

static int hook_reason = -1;
static void test_shutdown_hook(int reason)
{
    hook_reason = reason;
    CZ_LOGI(T, "shutdown hook called (reason %d)", reason);
}

static void log_load(const char *what)
{
    cz_pm_info_t i;
    cz_pm_get_info(&i);
    CZ_LOGI(T, "%s: cpu %d MHz, load %d.%d%%, idle %d.%d%% (window), sampling %d ms", what, i.cpu_mhz,
            i.load_permille / 10, i.load_permille % 10, i.idle_permille / 10, i.idle_permille % 10,
            i.sample_ms);
}

static void pmtest_thread(void *arg)
{
    cz_sleep_ms(500);
    CZ_LOGI(T, "start");
    cz_pm_info_t info;
    cz_pm_get_info(&info);
    int user_bl = cz_display_get_backlight();
    volatile struct czpv_display *pd = CZ_PV_DISPLAY;

    /* 1. ACTIVE -> DIM -> SLEEP with short timeouts */
    cz_pm_set_timeouts(1, 2);
    CHECK(cz_pm_state() == CZ_PM_ACTIVE);
    CHECK(wait_state(CZ_PM_DIM, 1500));
    CHECK(cz_display_get_backlight() == pmc_dim_level(user_bl));
    CHECK(pd->backlight == (u32)pmc_dim_level(user_bl));
    CHECK(cz_display_is_on());
    CHECK(wait_state(CZ_PM_SLEEP, 1500));
    CHECK(!cz_display_is_on() && pd->power == 0 && pd->backlight == 0);
    CHECK(CZ_PV_HDR->guest_state == CZPV_STATE_SLEEP);
    CZ_LOGI(T, "1 dim/sleep transitions ok");

    /* 2. a key wakes, the waking press and its release are consumed */
    CHECK(!key_delivered(CZ_KEY_A, CZ_KEY_PRESSED, 'a'));
    CHECK(cz_pm_state() == CZ_PM_ACTIVE);
    CHECK(!key_delivered(CZ_KEY_A, CZ_KEY_RELEASED, 0));
    CHECK(!key_delivered(CZ_KEY_B, CZ_KEY_PRESSED, 'b'));       /* the picture is not up yet */
    CHECK(!key_delivered(CZ_KEY_B, CZ_KEY_RELEASED, 0));
    cz_sleep_ms(PMC_BLIND_MS);
    CHECK(key_delivered(CZ_KEY_B, CZ_KEY_PRESSED, 'b'));
    CHECK(key_delivered(CZ_KEY_B, CZ_KEY_RELEASED, 0));
    cz_sleep_ms(50);
    CHECK(cz_display_is_on() && pd->power == 1 && cz_display_get_backlight() == user_bl);
    CHECK(CZ_PV_HDR->guest_state == CZPV_STATE_RUNNING);
    CZ_LOGI(T, "2 wake key consumed ok");

    /* 3. a key while dimmed restores brightness and IS delivered */
    CHECK(wait_state(CZ_PM_DIM, 1500));
    CHECK(key_delivered(CZ_KEY_C, CZ_KEY_PRESSED, 'c'));
    CHECK(key_delivered(CZ_KEY_C, CZ_KEY_RELEASED, 0));
    CHECK(wait_state(CZ_PM_ACTIVE, 100));
    CHECK(cz_display_get_backlight() == user_bl);
    cz_pm_hold(CZ_PM_HOLD_WAIT);
    CHECK(wait_state(CZ_PM_DIM, 1500));
    CHECK(!key_delivered(CZ_KEY_C, CZ_KEY_PRESSED, 'c'));
    CHECK(!key_delivered(CZ_KEY_C, CZ_KEY_RELEASED, 0));
    CHECK(key_delivered(CZ_KEY_C, CZ_KEY_PRESSED, 'c'));
    CHECK(key_delivered(CZ_KEY_C, CZ_KEY_RELEASED, 0));
    cz_pm_release(CZ_PM_HOLD_WAIT);
    CZ_LOGI(T, "3 dim key delivered, or only lights the display while the user waits ok");

    /* 4. display hold blocks the timeouts; release restarts them */
    cz_pm_hold(CZ_PM_HOLD_DISPLAY);
    cz_sleep_ms(2500);
    CHECK(cz_pm_state() == CZ_PM_ACTIVE);
    cz_pm_release(CZ_PM_HOLD_DISPLAY);
    CHECK(cz_pm_state() == CZ_PM_ACTIVE);
    CHECK(wait_state(CZ_PM_DIM, 1500));
    CZ_LOGI(T, "4 display hold ok");

    /* 5. emulator power button toggles sleep */
    cz_pm_set_timeouts(30, 60);
    cz_pm_wake();
    CHECK(wait_state(CZ_PM_ACTIVE, 200));
    CZ_LOGI(T, "press power (1)");
    CHECK(wait_state(CZ_PM_SLEEP, 5000));
    CZ_LOGI(T, "press power (2)");
    CHECK(wait_state(CZ_PM_ACTIVE, 5000));
    CZ_LOGI(T, "5 power button ok");

    /* 6. battery level from the emulator */
    CZ_LOGI(T, "set battery 15");
    cz_battery_t b = { 0 };
    u64 end = cz_time_ms() + 5000;
    while (cz_time_ms() < end && (cz_battery_get(&b) != 0 || b.percent != 15))
        cz_sleep_ms(20);
    CHECK(b.percent == 15);
    cz_battery_info_t bi;
    CHECK(cz_battery_info(&bi) == 0 && bi.percent == 15);
    CZ_LOGI(T, "6 battery %d%% %d mV ok", b.percent, b.millivolts);

    /* 7. governor: idle -> min, busy thread -> max, idle again -> min */
    cz_pm_set_timeouts(0, 0);
    cz_pm_set_cpu_policy(CZ_PM_POLICY_ONDEMAND);
    cz_pm_get_info(&info);
    int took = 0;
    CHECK(wait_mhz(info.min_mhz, 2000, NULL));
    cz_sleep_ms(1500);
    log_load("idle");
    cz_pm_get_info(&info);
    CHECK(info.idle_permille > 900);
    busy_run = true;
    cz_thread_create("busy", busy_thread, NULL, 0, CZ_PRIO_NORMAL);
    bool up = wait_mhz(info.max_mhz, 2000, &took);
    CHECK(up);
    CZ_LOGI(T, "governor: busy -> %d MHz after %d ms", cz_pm_cpu_mhz(), took);
    for (int i = 0; i < 4; i++) {
        cz_sleep_ms(250);
        log_load("busy");
    }
    CHECK(cz_pm_cpu_mhz() == info.max_mhz);
    cz_pm_get_info(&info);
    CHECK(info.load_permille > 700);
    busy_run = false;
    bool down = wait_mhz(info.min_mhz, 2000, &took);
    CHECK(down);
    CZ_LOGI(T, "governor: idle -> %d MHz after %d ms", cz_pm_cpu_mhz(), took);
    cz_sleep_ms(1100);                              /* let the 1 s idle window roll over */
    log_load("idle again");
    CHECK(CZ_PV_POWER->cpu_mhz == (u32)cz_pm_cpu_mhz());
    CHECK(CZ_PV_POWER->idle_permille > 500);

    /* 8. policies and boost */
    cz_pm_set_cpu_policy(CZ_PM_POLICY_PERFORMANCE);
    CHECK(wait_mhz(info.max_mhz, 200, NULL));
    cz_pm_set_cpu_policy(CZ_PM_POLICY_POWERSAVE);
    CHECK(wait_mhz(info.min_mhz, 200, NULL));
    cz_pm_request_boost(500);                       /* ignored in powersave */
    cz_sleep_ms(50);
    CHECK(cz_pm_cpu_mhz() == info.min_mhz);
    cz_pm_set_cpu_policy(CZ_PM_POLICY_ONDEMAND);
    cz_sleep_ms(300);
    CHECK(wait_mhz(info.min_mhz, 2000, NULL));
    cz_pm_request_boost(600);
    CHECK(wait_mhz(info.max_mhz, 100, &took));
    CHECK(wait_mhz(info.min_mhz, 1500, &took));
    CZ_LOGI(T, "8 policies + boost ok (boost ended, back to min %d ms later)", took);

    /* 9. board API sanity (shadow model in the emulator) */
    bool v = false;
    CHECK(cz_ioe_gpio_read(CZ_IOE_KBD_RESET, &v) == 0 && v);
    CHECK(cz_ioe_gpio_write(CZ_IOE_GROVE_5V_OUT, true) == 0);
    CHECK(cz_ioe_gpio_read(CZ_IOE_GROVE_5V_OUT, &v) == 0 && v);
    CHECK(cz_ioe_gpio_write(CZ_IOE_GROVE_5V_OUT, false) == 0);
    CHECK(cz_ioe_pwm_set(CZ_IOE_PWM_BL, 750) == 0 && cz_ioe_pwm_get(CZ_IOE_PWM_BL) == 750);
    CHECK(cz_ioe_pwm_set(CZ_IOE_PWM_BL, 0) == 0 && cz_ioe_pwm_get(CZ_IOE_PWM_BL) == 0);
    CHECK(cz_ioe_led_mode(CZ_IOE_KLED_CAPS, CZ_IOE_LED_BLINK) == 0);
    CHECK(cz_ioe_led_get_mode(CZ_IOE_KLED_CAPS) == CZ_IOE_LED_BLINK);
    CHECK(cz_ioe_led_mode(CZ_IOE_KLED_CAPS, 9) == -CZ_EINVAL);
    CHECK(cz_ioe_gpio_write(CZ_IOE_NPINS, true) == -CZ_EINVAL);
    i64 now;
    CHECK(cz_rtc_get(&now) == 0 && now > 1700000000);
    cz_rtc_info_t ri;
    cz_rtc_info(&ri);
    CHECK(ri.present && ri.valid);

    /* 10. POWER key: short press toggles, long press asks to confirm */
    cz_pm_set_timeouts(30, 60);
    cz_pm_wake();
    CHECK(!key_delivered(CZ_KEY_POWER, CZ_KEY_PRESSED, 0));
    CHECK(!key_delivered(CZ_KEY_POWER, CZ_KEY_RELEASED, 0));
    CHECK(wait_state(CZ_PM_SLEEP, 200));
    CHECK(!key_delivered(CZ_KEY_POWER, CZ_KEY_PRESSED, 0));
    CHECK(!key_delivered(CZ_KEY_POWER, CZ_KEY_RELEASED, 0));
    CHECK(wait_state(CZ_PM_ACTIVE, 200));
    CHECK(!key_delivered(CZ_KEY_POWER, CZ_KEY_PRESSED, 0));      /* hold ... */
    cz_sleep_ms(1700);
    cz_pm_get_info(&info);
    CHECK(info.confirm_pending);
    CHECK(!key_delivered(CZ_KEY_POWER, CZ_KEY_RELEASED, 0));     /* ... release: no toggle */
    CHECK(cz_pm_state() == CZ_PM_ACTIVE);
    CHECK(!key_delivered(CZ_KEY_N, CZ_KEY_PRESSED, 'n'));        /* any other key cancels */
    CHECK(!key_delivered(CZ_KEY_N, CZ_KEY_RELEASED, 0));
    cz_pm_get_info(&info);
    CHECK(!info.confirm_pending);
    CHECK(key_delivered(CZ_KEY_D, CZ_KEY_PRESSED, 'd'));         /* back to normal */
    CHECK(key_delivered(CZ_KEY_D, CZ_KEY_RELEASED, 0));
    CZ_LOGI(T, "10 power key ok");

    /* restore defaults, then power off through the on-screen confirmation */
    cz_pm_set_timeouts(cz_setting_get_int("power.dim_s", 20), cz_setting_get_int("power.sleep_s", 60));
    CHECK(cz_pm_add_shutdown_hook(test_shutdown_hook) == 0);
    CZ_LOGI(T, "%s %d/%d", fails ? "FAIL" : "PASS", checks - fails, checks);
    cz_sleep_ms(200);
    CZ_LOGI(T, "powering off (confirm with Enter)");
    cz_pm_request_poweroff();
    cz_sleep_ms(50);
    key_delivered(CZ_KEY_ENTER, CZ_KEY_PRESSED, '\r');
    cz_sleep_ms(5000);
    CZ_LOGE(T, "FAIL: still running after the confirmed power off");
    cz_poweroff();
}

static int pm_selftest_init(void)
{
    if (!cz_pv_present()) {
        CZ_LOGW(T, "needs the emulator bridge (czrun)");
        return 0;
    }
    cz_thread_create("pmtest", pmtest_thread, NULL, 0, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(pm_selftest_init, CZ_INIT_APP);
#endif
