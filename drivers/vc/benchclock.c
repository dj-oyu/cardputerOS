/* Temporary governor hold for clock-controlled hardware benchmarks. */
#ifdef CZ_CLOCK_BENCH
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/pm.h>
#include <cz/soc.h>
#include <cz/tty.h>
#include <string.h>

static int report(cz_tty_t *tty, u32 target)
{
    u32 arm, v3d, core, flags, temp;
    if (cz_mbox_get_clock_rate_measured(CZ_CLK_V3D, &v3d) ||
        cz_mbox_get_clock_rate_measured(CZ_CLK_ARM, &arm) ||
        cz_mbox_get_clock_rate_measured(CZ_CLK_CORE, &core) ||
        cz_mbox_get_throttled(&flags) || cz_mbox_get_temperature(&temp))
        return -CZ_EIO;
    cz_tty_printf(tty, "benchclock target=%u v3d=%u arm=%u core=%u flags=%x temp_mc=%u\n",
                  target, v3d, arm, core, flags, temp);
    if (target && (v3d < target-2000000 || v3d > target+2000000 ||
                   core < 248000000 || core > 252000000 || (flags & 15))) return -CZ_EIO;
    return 0;
}

static int run_clock(cz_tty_t *tty, const char *mode)
{
    if (!strcmp(mode, "status")) return report(tty, 0);
    if (!strcmp(mode, "dynamic")) {
        int rc = cz_pm_bench_clock(0);
        return rc ? rc : report(tty, 0);
    }
    u32 target = !strcmp(mode, "250") ? 250000000u : !strcmp(mode, "300") ? 300000000u : 0;
    if (!target) return -CZ_EINVAL;
    u32 lo, hi;
    if (cz_mbox_get_min_clock_rate(CZ_CLK_V3D, &lo) ||
        cz_mbox_get_max_clock_rate(CZ_CLK_V3D, &hi) ||
        target < lo || target > hi) return -CZ_EINVAL;
    int rc = cz_pm_bench_clock(180);
    if (rc) return rc;
    rc = cz_mbox_set_clock_rate(CZ_CLK_V3D, target, true);
    cz_sleep_ms(10);
    if (!rc) rc = report(tty, target);
    if (rc && target == 250000000u) {
        /* Some firmware couples the low V3D point to the low ARM point. */
        if (cz_pm_bench_clock(0)) return -CZ_EIO;
        rc = cz_pm_bench_low(180);
        cz_sleep_ms(10);
        if (!rc) rc = report(tty, target);
    }
    if (rc) cz_pm_bench_clock(0);
    return rc;
}

static int benchclock(cz_tty_t *tty, int argc, char **argv)
{
    static bool busy;
    if (busy || argc != 2 || cz_platform() != CZ_PLATFORM_HW) return 1;
    busy = true;
    int rc = run_clock(tty, argv[1]);
    busy = false;
    if (rc) cz_tty_printf(tty, "benchclock failed rc=%d\n", rc);
    return rc ? 1 : 0;
}
CZ_SHELL_CMD(benchclock, "benchclock 250|300|dynamic|status - V3D benchmark hold (180 s)", benchclock);
#endif
