/* Shell commands: `power` and `battery`. */
#include "pm_priv.h"
#include <cz/tty.h>
#include <cz/hal.h>
#include <cz/board_ioe.h>
#include <cz/board_power.h>
#include <string.h>
#include <stdlib.h>

static void print_minutes(cz_tty_t *t, int min)
{
    if (min >= 60)
        cz_tty_printf(t, "%dh%02dm", min / 60, min % 60);
    else
        cz_tty_printf(t, "%dm", min);
}

static void print_battery_line(cz_tty_t *t)
{
    cz_battery_info_t b;
    if (cz_battery_info(&b) != 0 || b.percent < 0) {
        cz_tty_printf(t, "battery   n/a\n");
        return;
    }
    cz_tty_printf(t, "battery   %d%%", b.percent);
    if (b.millivolts > 0)
        cz_tty_printf(t, " %d mV", b.millivolts);
    cz_tty_printf(t, ", %s", b.charging ? "charging" : b.full && b.external_power ? "full" :
                  b.external_power ? "external power" : "discharging");
    if (b.current_ma != CZ_BAT_UNKNOWN)
        cz_tty_printf(t, ", %d mA", b.current_ma);
    if (!b.charging && b.time_to_empty_min >= 0) {
        cz_tty_printf(t, ", ");
        print_minutes(t, b.time_to_empty_min);
        cz_tty_printf(t, " left");
    }
    cz_tty_printf(t, "\n");
}

static void print_status(cz_tty_t *t)
{
    cz_pm_info_t i;
    cz_pm_get_info(&i);
    cz_tty_printf(t, "state     %s", cz_pm_state_name(i.state));
    if (i.next_transition_ms >= 0) {
        bool dim_next = i.state == CZ_PM_ACTIVE && i.dim_s && (i.sleep_s == 0 || i.dim_s < i.sleep_s);
        cz_tty_printf(t, " (%s in %d.%d s)", dim_next ? "dim" : "sleep",
                      i.next_transition_ms / 1000, i.next_transition_ms % 1000 / 100);
    }
    cz_tty_printf(t, ", %u changes\n", (unsigned)i.transitions);
    cz_tty_printf(t, "timeouts  dim %d s, sleep %d s (0 = never); holds: cpu %d, display %d\n",
                  i.dim_s, i.sleep_s, i.hold_cpu, i.hold_display);
    cz_tty_printf(t, "cpu       %d MHz [%d-%d%s], policy %s", i.cpu_mhz, i.min_mhz, i.max_mhz,
                  i.cpu_clock_simulated ? ", simulated" : "", cz_pm_policy_name(i.policy));
    if (i.sample_ms)
        cz_tty_printf(t, ", sampling %d ms", i.sample_ms);
    cz_tty_printf(t, "\n");
    cz_tty_printf(t, "load      %d.%d%% (last sample), idle %d.%d%% (last window), %u clock changes",
                  i.load_permille / 10, i.load_permille % 10, i.idle_permille / 10,
                  i.idle_permille % 10, (unsigned)i.freq_changes);
    if (i.boost_ms_left)
        cz_tty_printf(t, ", boost %d ms", i.boost_ms_left);
    cz_tty_printf(t, "\n");
    u64 up = i.uptime_ms ? i.uptime_ms : 1;
    cz_tty_printf(t, "uptime    %llu s, idle %llu s (%llu%%)\n", (unsigned long long)(up / 1000),
                  (unsigned long long)(i.idle_us / 1000000),
                  (unsigned long long)(i.idle_us / 10 / up));
    cz_sched_stats_t ss;
    cz_sched_stats(&ss);
    cz_tty_printf(t, "wakeups   %llu timer IRQs (%llu.%llu/s), %llu IRQs total\n",
                  (unsigned long long)ss.timer_irqs, (unsigned long long)(ss.timer_irqs * 1000 / up),
                  (unsigned long long)(ss.timer_irqs * 10000 / up % 10), (unsigned long long)ss.irqs);
    print_battery_line(t);
    cz_rtc_info_t r;
    cz_rtc_info(&r);
    cz_tty_printf(t, "rtc       %s%s%s\n", r.name ? r.name : "none",
                  r.present ? (r.valid ? ", valid" : ", NOT SET") : "",
                  r.lost_power ? ", lost power at boot" : "");
    u32 mc, thr;
    if (PM_HAVE(cz_mbox_get_temperature) && cz_mbox_get_temperature(&mc) == 0)
        cz_tty_printf(t, "soc       %u.%u C", (unsigned)(mc / 1000), (unsigned)(mc % 1000 / 100));
    else
        cz_tty_printf(t, "soc       temp n/a");
    if (PM_HAVE(cz_mbox_get_throttled) && cz_mbox_get_throttled(&thr) == 0)
        cz_tty_printf(t, ", throttled 0x%x%s", (unsigned)thr, (thr & 0x1) ? " (UNDER-VOLTAGE)" : "");
    cz_tty_printf(t, "\n");
}

static void print_ioe(cz_tty_t *t)
{
    cz_ioe_state_t s;
    if (cz_ioe_get_state(&s) != 0) {
        cz_tty_printf(t, "m5ioe1 not available\n");
        return;
    }
    cz_tty_printf(t, "m5ioe1 %s rev %02x hw %02x fw %02x, i2c errors %u\n",
                  s.hw ? "(hardware)" : "(shadow model)", s.rev, s.hw_version, s.fw_version,
                  (unsigned)s.i2c_errors);
    cz_tty_printf(t, "dir %04x out %04x in %04x pu %04x pd %04x od %04x\n", s.dir, s.out, s.in,
                  s.pull_up, s.pull_down, s.open_drain);
    cz_tty_printf(t, "pwm %u Hz:", (unsigned)s.pwm_hz);
    for (int c = 0; c < CZ_IOE_NPWM; c++)
        cz_tty_printf(t, " ch%d %s%u", c, (s.pwm_on >> c) & 1 ? "" : "off/", (unsigned)s.pwm_duty[c]);
    static const char *const modes[] = { "off", "blink", "fast", "on" };
    cz_tty_printf(t, "\nleds caps %s, fn %s, sym %s\n",
                  s.led_mode[0] < 4 ? modes[s.led_mode[0]] : "?", s.led_mode[1] < 4 ? modes[s.led_mode[1]] : "?",
                  s.led_mode[2] < 4 ? modes[s.led_mode[2]] : "?");
}

static bool confirm(cz_tty_t *t, const char *what)
{
    char line[16];
    cz_tty_printf(t, "%s? [y/N] ", what);
    int n = cz_tty_readline(t, "", line, sizeof(line));
    return n > 0 && (line[0] == 'y' || line[0] == 'Y');
}

static int cmd_power(cz_tty_t *t, int argc, char **argv)
{
    if (argc < 2) {
        print_status(t);
        return 0;
    }
    const char *c = argv[1];
    bool force = argc > 2 && strcmp(argv[2], "-f") == 0;
    if (!strcmp(c, "sleep")) {
        cz_pm_sleep_now();
        cz_tty_printf(t, "state %s\n", cz_pm_state_name(cz_pm_state()));
    } else if (!strcmp(c, "wake")) {
        cz_pm_activity();
        cz_tty_printf(t, "state %s\n", cz_pm_state_name(cz_pm_state()));
    } else if (!strcmp(c, "off")) {
        if (!force && !confirm(t, "Power off"))
            return 1;
        cz_poweroff();
    } else if (!strcmp(c, "reboot")) {
        if (!force && !confirm(t, "Reboot"))
            return 1;
        cz_reboot();
    } else if (!strcmp(c, "policy")) {
        if (argc < 3) {
            cz_tty_printf(t, "policy %s\n", cz_pm_policy_name(cz_pm_get_cpu_policy()));
            return 0;
        }
        int p = pmc_policy_parse(argv[2]);
        if (p < 0) {
            cz_tty_printf(t, "unknown policy '%s' (powersave, ondemand, performance)\n", argv[2]);
            return 1;
        }
        cz_pm_set_cpu_policy(p);
        cz_setting_set_int("power.cpu_policy", p);
        cz_tty_printf(t, "policy %s\n", cz_pm_policy_name(p));
    } else if (!strcmp(c, "timeouts")) {
        if (argc < 4) {
            cz_tty_printf(t, "usage: power timeouts <dim_s> <sleep_s>   (0 = never)\n");
            return 1;
        }
        int d = atoi(argv[2]), s = atoi(argv[3]);
        cz_pm_set_timeouts(d, s);
        cz_setting_set_int("power.dim_s", d);
        cz_setting_set_int("power.sleep_s", s);
    } else if (!strcmp(c, "boost")) {
        int ms = argc > 2 ? atoi(argv[2]) : 1000;
        cz_pm_request_boost(ms);
        cz_tty_printf(t, "boost %d ms\n", ms);
    } else if (!strcmp(c, "button")) {
        cz_pm_power_button();
    } else if (!strcmp(c, "ioe")) {
        print_ioe(t);
    } else if (!strcmp(c, "trim")) {
        cz_pm_trim_info_t ti;
        cz_pm_trim_info(&ti);
        cz_tty_printf(t, "usb: %s, firmware domains off: %d (failed %d), already off %d, kept on %d, "
                      "state unknown %d%s\n",
                      ti.usb_off == 0 ? "off" : ti.usb_off > 0 ? "untouched" : "error",
                      ti.domains_off, ti.domains_failed, ti.domains_already_off, ti.domains_kept,
                      ti.domains_unknown, ti.done ? "" : " (trimming disabled)");
    } else if (!strcmp(c, "rtc")) {
        if (argc > 2 && !strcmp(argv[2], "sync")) {
            int r = cz_rtc_sync_from_wallclock();
            cz_tty_printf(t, "%s\n", r == 1 ? "RTC written" : r == 0 ? "RTC already in sync (or clock unset)" : "error");
            return r < 0;
        }
        i64 v;
        int r = cz_rtc_get(&v);
        if (r == 0)
            cz_tty_printf(t, "rtc %lld, wall clock %lld\n", (long long)v, (long long)cz_wallclock());
        else
            cz_tty_printf(t, "rtc: error %d\n", r);
    } else {
        cz_tty_printf(t, "usage: power [sleep|wake|off [-f]|reboot [-f]|policy [p]|timeouts <dim> <sleep>|"
                         "boost [ms]|button|ioe|trim|rtc [sync]]\n");
        return 1;
    }
    return 0;
}
CZ_SHELL_CMD(power, "power [sleep|wake|off|reboot|policy|timeouts|boost|ioe|trim|rtc] - power management", cmd_power);

static const char *gauge_cfg_name(int st)
{
    switch (st) {
    case CZ_BAT_CFG_NOT_RUN:    return "not checked";
    case CZ_BAT_CFG_RUNNING:    return "programming...";
    case CZ_BAT_CFG_OK:         return "ok (1750 mAh profile)";
    case CZ_BAT_CFG_PROGRAMMED: return "programmed this boot (1750 mAh profile)";
    default:                    return "FAILED";
    }
}

static int cmd_battery(cz_tty_t *t, int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "config")) {
        /* BQ27220 data memory (re)programming, see drivers/board/bq27220.c */
        bool force = argc > 2 && !strcmp(argv[2], "force");
        cz_tty_printf(t, "configuring the fuel gauge%s (takes a few seconds)...\n", force ? " (forced)" : "");
        int r = cz_battery_gauge_configure(force);
        cz_tty_printf(t, "%s\n", r == 0 ? "already configured" : r == 1 ? "programmed" :
                      r == -CZ_ENODEV ? "no BQ27220 gauge" : "failed (see log)");
        return r < 0;
    }
    cz_battery_info_t b;
    int r = cz_battery_info(&b);
    if (r != 0 || b.percent < 0) {
        cz_tty_printf(t, "no battery information (%d)\n", r);
        return 1;
    }
    print_battery_line(t);
    cz_tty_printf(t, "source    %s%s\n", b.source ? b.source : "?", b.valid ? "" : " (no battery detected)");
    if (b.avg_current_ma != CZ_BAT_UNKNOWN)
        cz_tty_printf(t, "current   %d mA now, %d mA average\n", b.current_ma, b.avg_current_ma);
    if (b.time_to_empty_min >= 0 || b.time_to_full_min >= 0) {
        cz_tty_printf(t, "time      ");
        if (b.time_to_empty_min >= 0) {
            print_minutes(t, b.time_to_empty_min);
            cz_tty_printf(t, " to empty ");
        }
        if (b.time_to_full_min >= 0) {
            print_minutes(t, b.time_to_full_min);
            cz_tty_printf(t, " to full");
        }
        cz_tty_printf(t, "\n");
    }
    if (b.remaining_mah >= 0)
        cz_tty_printf(t, "capacity  %d/%d mAh (design %d mAh)\n", b.remaining_mah, b.full_mah, b.design_mah);
    else if (b.design_mah > 0)
        cz_tty_printf(t, "capacity  design %d mAh\n", b.design_mah);
    if (b.health_pct >= 0 || b.cycle_count >= 0)
        cz_tty_printf(t, "health    %d%%, %d cycles\n", b.health_pct, b.cycle_count);
    if (b.temp_dc != CZ_BAT_UNKNOWN)
        cz_tty_printf(t, "temp      %d.%d C\n", b.temp_dc / 10, (b.temp_dc < 0 ? -b.temp_dc : b.temp_dc) % 10);
    if (b.flags)
        cz_tty_printf(t, "flags     0x%04x%s\n", b.flags, b.shutdown_requested ? " (shutdown requested)" : "");
    int st = cz_battery_gauge_config_state();
    if (st < 0)
        cz_tty_printf(t, "gauge cfg %s (%d)\n", gauge_cfg_name(st), st);
    else if (st != CZ_BAT_CFG_NOT_RUN)
        cz_tty_printf(t, "gauge cfg %s\n", gauge_cfg_name(st));
    return 0;
}
CZ_SHELL_CMD(battery, "battery [config [force]] - battery level, voltage, current, time left", cmd_battery);
