/* services/heavy: `poolpower`, what the ways to use the pool cost on battery.
 *
 * The gauge measures only what the battery delivers, so the USB cable has to
 * be out, and with it the console: run it in the background with its output
 * in a file,
 *     poolpower > /sd/system/logs/poolpower.txt &
 * and unplug the cable.  It starts by itself when the battery takes over,
 * measures with the display off, and turns the display on when it is done.  */
#include <cz/board_power.h>
#include <cz/heavy.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/power_pm.h>
#include <cz/tty.h>
#include <stdlib.h>
#include <string.h>

#define KIND       CZ_HEAVY_COMPILE
#define SAMPLE_MS  2100                  /* the battery driver caches for 2 s */
#define ON_BATTERY (-20)                 /* mA */

typedef struct { const char *name; int cores; bool quiet; int policy; } pmode_t;
static const pmode_t modes[] = {
    { "idle",         0, false, CZ_PM_POLICY_ONDEMAND },
    { "quiet-1",      1, true,  CZ_PM_POLICY_ONDEMAND },
    { "quiet-3",      3, true,  CZ_PM_POLICY_ONDEMAND },
    { "full-4",       4, false, CZ_PM_POLICY_ONDEMAND },
    { "full-4-slow",  4, false, CZ_PM_POLICY_POWERSAVE },
    { "one-core",     1, false, CZ_PM_POLICY_ONDEMAND },
};
#define MODES ((int)CZ_ARRAY_SIZE(modes))

typedef struct {
    cz_heavy_t h;
    const pmode_t *mode;
    volatile bool stop;
    int wrong;
} load_t;

static void unit(void *ctx, int i) { cz_heavy_unit(&((load_t *)ctx)->h, i, cz_pool_core()); }
static int ndeps(void *ctx, int i) { return cz_heavy_ndeps(&((load_t *)ctx)->h, i); }
static int succs(void *ctx, int i, int *out) { return cz_heavy_succs(&((load_t *)ctx)->h, i, out); }
static bool stopped(void *ctx) { return ((load_t *)ctx)->stop; }

static void load_thread(void *arg)
{
    load_t *l = arg;
    cz_pool_spec_t s = { .unit = unit, .ctx = l, .n = l->h.n, .cores = l->mode->cores, .ndeps = ndeps, .succs = succs,
                         .cancelled = stopped, .cancel_arg = l, .quiet = l->mode->quiet };
    while (!l->stop) {
        cz_heavy_reset(&l->h);
        if (cz_pool_run(&s) == 0 && cz_heavy_digest(&l->h) != cz_heavy_golden(KIND))
            l->wrong++;
    }
}

static u64 units_done(void)
{
    cz_pool_stats_t st;
    cz_pool_stats(&st);
    return st.units[0] + st.units[1] + st.units[2] + st.units[3];
}

/* False: interrupted, or (unless forced) the cable is back. */
static bool sample(cz_tty_t *tty, bool force, cz_battery_info_t *b)
{
    for (int ms = 0; ms < SAMPLE_MS; ms += 300) {
        if (cz_shell_interrupted(tty))
            return false;
        cz_sleep_ms(300);
    }
    memset(b, 0, sizeof *b);
    if (cz_battery_info(b) != 0 || b->current_ma == CZ_BAT_UNKNOWN)
        b->current_ma = 0;
    return force || b->current_ma < ON_BATTERY;
}

static bool measure(cz_tty_t *tty, load_t *l, const pmode_t *m, const char *name, int secs, bool force)
{
    cz_battery_info_t b;
    cz_thread_t *t = NULL;
    l->mode = m;
    l->stop = false;
    cz_pm_set_cpu_policy(m->policy);
    if (m->cores && !(t = cz_thread_create("poolpower", load_thread, l, 0, CZ_PRIO_LOW)))
        return false;
    bool ok = true;
    for (int i = 0; ok && i < 3; i++)            /* let clock, gauge and heat settle */
        ok = sample(tty, force, &b);
    int n = CZ_MAX(1, secs * 1000 / SAMPLE_MS), lo = 1 << 30, hi = -(1 << 30);
    i64 ma = 0, mv = 0;
    u64 u0 = units_done(), t0 = cz_time_us(), idle0 = cz_idle_time_us();
    for (int i = 0; ok && i < n; i++) {
        ok = sample(tty, force, &b);
        ma += b.current_ma;
        mv += b.millivolts;
        lo = CZ_MIN(lo, b.current_ma);
        hi = CZ_MAX(hi, b.current_ma);
    }
    u64 us = cz_time_us() - t0, units = units_done() - u0, idle = cz_idle_time_us() - idle0;
    int mhz = cz_pm_cpu_mhz();
    l->stop = true;
    if (t)
        cz_thread_join(t);
    if (ok)                                     /* passes in thousandths per second */
        cz_tty_printf(tty, "%-12s %6d %6d %6d %6d %5d %5llu %8llu\n", name, (int)(ma * 10 / n), lo, hi, (int)(mv / n), mhz,
                      (unsigned long long)(us > idle ? (us - idle) * 1000 / us : 0),
                      (unsigned long long)(units * 1000000000u / (u64)l->h.n / CZ_MAX(us, 1u)));
    return ok;
}

static int cmd_poolpower(cz_tty_t *tty, int argc, char **argv)
{
    bool force = false;
    int secs = 25;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-f")) {
            force = true;
        } else if ((secs = atoi(argv[i])) < 1 || secs > 600) {
            cz_tty_printf(tty, "usage: poolpower [-f] [seconds per step]\n");
            return 2;
        }
    }
    load_t l = { .wrong = 0 };
    void *mem = cz_memalign(64, cz_heavy_mem_size(KIND, 1));
    if (!mem || cz_heavy_init(&l.h, KIND, 1, mem) < 0) {
        cz_free(mem);
        cz_tty_printf(tty, "poolpower: out of memory\n");
        return 1;
    }
    int policy = cz_pm_get_cpu_policy();
    cz_battery_info_t b;
    bool ok = force;
    for (int i = 0; !ok && i < 1800 * 1000 / SAMPLE_MS && !cz_shell_interrupted(tty); i++)
        ok = sample(tty, false, &b);            /* up to 30 minutes for the cable */
    bool started = ok;
    if (ok) {
        for (int i = 0; ok && i < 3; i++)
            ok = sample(tty, force, &b);
        cz_pm_sleep_now();
        cz_tty_printf(tty, "step         0.1 mA    min    max     mV   MHz busy0  mpass/s   (busy0: core 0, per mille)\n");
        cz_pool_stats_t st;
        cz_pool_stats(&st);
        if (ok && st.online <= 1)
            ok = measure(tty, &l, &modes[0], "idle-off", secs, force);
        cz_pool_spec_t s = { .unit = unit, .ctx = &l, .n = 1 };
        cz_pool_run(&s);                        /* the first use starts the cores */
        for (int k = 0; ok && k < 2 * MODES; k++) {      /* there and back, against drift */
            const pmode_t *m = &modes[k < MODES ? k : 2 * MODES - 1 - k];
            ok = measure(tty, &l, m, m->name, secs, force);
        }
    }
    cz_pm_set_cpu_policy(policy);
    cz_free(mem);
    if (started)
        cz_pm_wake();
    cz_tty_printf(tty, ok && !l.wrong ? "poolpower: done\n" : "poolpower: stopped (cable back, interrupted, or %d wrong)\n", l.wrong);
    return ok && !l.wrong ? 0 : 1;
}
CZ_SHELL_CMD(poolpower, "poolpower [-f] [secs] - battery current of idle, quiet and full pool jobs (unplug USB)", cmd_poolpower);
