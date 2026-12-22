/* services/heavy: the `heavy` shell command.
 *
 * Runs the workloads through the worker pool, checks the digest and prints the
 * one-core time together with what 2-4 cores could reach.  With -j N it then
 * runs on N cores and compares.  The pool yields after every unit on core 0,
 * so this can run as a background job (`heavy -t 60 mandel &`) while
 * something else is tested under load.                                     */
#include <cz/heavy.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/tty.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    cz_heavy_t h;
    void      *mem;
    u32       *t_us;       /* time of each unit, last pass */
    u64       *scratch;
} run_t;

static void run_free(run_t *r)
{
    cz_free(r->mem);
    cz_free(r->t_us);
    cz_free(r->scratch);
}

static int run_alloc(run_t *r, cz_heavy_kind_t kind, int scale)
{
    memset(r, 0, sizeof *r);
    r->mem = cz_memalign(64, cz_heavy_mem_size(kind, scale));
    if (r->mem && cz_heavy_init(&r->h, kind, scale, r->mem) == 0) {
        r->t_us = cz_malloc((size_t)r->h.n * sizeof(u32));
        r->scratch = cz_malloc((size_t)r->h.n * 2 * sizeof(u64));
    }
    if (r->t_us && r->scratch)
        return 0;
    run_free(r);
    return -CZ_ENOMEM;
}

/* These run on any core (include/cz/pool.h). */
static void unit(void *ctx, int i)
{
    run_t *r = ctx;
    u64 t0 = cz_time_us();
    cz_heavy_unit(&r->h, i, cz_pool_core());
    r->t_us[i] = (u32)(cz_time_us() - t0);
}
static int ndeps(void *ctx, int i) { return cz_heavy_ndeps(&((run_t *)ctx)->h, i); }
static int succs(void *ctx, int i, int *out) { return cz_heavy_succs(&((run_t *)ctx)->h, i, out); }

static bool cancelled(void *tty) { return cz_shell_interrupted(tty); }

/* One pass over all units.  0 or -CZ_E* (-CZ_ECANCELED: interrupted). */
static int run_pass(cz_tty_t *tty, run_t *r, int cores, bool quiet)
{
    bool deps = r->h.kind == CZ_HEAVY_WAVE || r->h.kind == CZ_HEAVY_COMPILE;
    cz_pool_spec_t s = { .unit = unit, .ctx = r, .n = r->h.n, .cores = cores, .ndeps = deps ? ndeps : NULL,
                         .succs = deps ? succs : NULL, .cancelled = cancelled, .cancel_arg = tty, .quiet = quiet };
    cz_heavy_reset(&r->h);
    return cz_pool_run(&s);
}

static u64 work_us(const run_t *r)
{
    u64 sum = 0;
    for (int i = 0; i < r->h.n; i++)
        sum += r->t_us[i];
    return sum;
}

static void report(cz_tty_t *tty, run_t *r, int passes, u64 wall_us)
{
    u32 lo = ~0u, hi = 0;
    cz_heavy_plan_t p;
    for (int i = 0; i < r->h.n; i++) {
        lo = CZ_MIN(lo, r->t_us[i]);
        hi = CZ_MAX(hi, r->t_us[i]);
    }
    cz_heavy_plan(&r->h, r->t_us, 1, r->scratch, &p);
    cz_tty_printf(tty, "%-7s passes=%d wall=%llu us  units=%d  unit min/avg/max=%u/%llu/%u us  digest=%08x ok\n",
                  cz_heavy_name(r->h.kind), passes, (unsigned long long)wall_us, r->h.n, lo,
                  (unsigned long long)(p.work_us / (u64)r->h.n), hi, cz_heavy_digest(&r->h));
    cz_tty_printf(tty, "       1 core %llu us, longest chain %llu us\n",
                  (unsigned long long)p.work_us, (unsigned long long)p.span_us);
    for (int c = 2; c <= 4; c++) {
        cz_heavy_plan(&r->h, r->t_us, c, r->scratch, &p);
        u64 q = CZ_MAX(p.queue_us, 1u), s = CZ_MAX(p.split_us, 1u);
        cz_tty_printf(tty, "       %d cores at best: shared queue %llu us (x%llu.%02llu), fixed split %llu us (x%llu.%02llu)\n",
                      c, (unsigned long long)p.queue_us, (unsigned long long)(p.work_us / q),
                      (unsigned long long)(p.work_us * 100 / q % 100), (unsigned long long)p.split_us,
                      (unsigned long long)(p.work_us / s), (unsigned long long)(p.work_us * 100 / s % 100));
        cz_yield();
    }
}

/* The passes on several cores, against the pass on one that report() showed. */
static void report_cores(cz_tty_t *tty, run_t *r, int cores, int passes, u64 wall_us, u64 one_wall_us,
                         u64 one_work_us, const cz_pool_stats_t *a, const cz_pool_stats_t *b)
{
    u64 per = CZ_MAX(wall_us / (u64)passes, 1u), slow = work_us(r) * 100 / CZ_MAX(one_work_us, 1u);
    cz_tty_printf(tty, "       %d cores measured: %llu us (x%llu.%02llu), %d passes, unit time x%llu.%02llu, units per core",
                  cores, (unsigned long long)per, (unsigned long long)(one_wall_us / per),
                  (unsigned long long)(one_wall_us * 100 / per % 100), passes, (unsigned long long)(slow / 100),
                  (unsigned long long)(slow % 100));
    for (int c = 0; c < CZ_POOL_CORES; c++)
        cz_tty_printf(tty, "%c%llu", c ? '/' : ' ', (unsigned long long)(b->units[c] - a->units[c]));
    cz_tty_printf(tty, "\n");
}

static void report_quiet(cz_tty_t *tty, const run_t *r, int workers, int passes, u64 wall_us, u64 idle_us,
                         const cz_pool_stats_t *a, const cz_pool_stats_t *b)
{
    u64 busy = wall_us > idle_us ? (wall_us - idle_us) * 1000 / CZ_MAX(wall_us, 1u) : 0;
    cz_tty_printf(tty, "%-7s quiet, %d workers: %llu us, %d passes ok, core 0 busy %llu.%llu%%, units per core",
                  cz_heavy_name(r->h.kind), workers, (unsigned long long)(wall_us / (u64)passes), passes,
                  (unsigned long long)(busy / 10), (unsigned long long)(busy % 10));
    for (int c = 0; c < CZ_POOL_CORES; c++)
        cz_tty_printf(tty, "%c%llu", c ? '/' : ' ', (unsigned long long)(b->units[c] - a->units[c]));
    cz_tty_printf(tty, "\n");
}

/* 0, 1 = failed, 130 = interrupted */
static int run_kind(cz_tty_t *tty, cz_heavy_kind_t kind, int scale, int seconds, int cores, bool quiet)
{
    run_t r;
    if (run_alloc(&r, kind, scale) < 0) {
        cz_tty_printf(tty, "heavy: %s: out of memory\n", cz_heavy_name(kind));
        return 1;
    }
    int rc = 0;
    u32 want = scale == 1 ? cz_heavy_golden(kind) : 0;
    u64 one_wall = 0, one_work = 0;
    /* first on one core, then, with -j, on several; quiet: only that */
    for (int c = quiet ? cores : 1; rc == 0; c = cores) {
        cz_pool_stats_t s0, s1;
        int passes = 0;
        cz_pool_stats(&s0);
        u64 idle0 = cz_idle_time_us(), t0 = cz_time_us(), end = c == cores ? t0 + (u64)seconds * 1000000u : t0;
        do {
            int e = run_pass(tty, &r, c, quiet);
            if (e < 0) {
                rc = e == -CZ_ECANCELED ? 130 : cz_shell_error(tty, "heavy", cz_heavy_name(kind), e);
                break;
            }
            u32 got = cz_heavy_digest(&r.h);
            if (!want)
                want = got;          /* no golden value: passes must agree */
            passes++;
            if (got != want) {
                cz_tty_printf(tty, "heavy: %s: WRONG RESULT in pass %d on %d cores: digest %08x, expected %08x\n",
                              cz_heavy_name(kind), passes, c, got, want);
                rc = 1;
                break;
            }
        } while (cz_time_us() < end);
        if (rc)
            break;
        u64 wall = cz_time_us() - t0;
        cz_pool_stats(&s1);
        if (quiet) {
            report_quiet(tty, &r, c, passes, wall, cz_idle_time_us() - idle0, &s0, &s1);
        } else if (c == 1) {
            report(tty, &r, passes, wall);
            one_wall = wall / (u64)passes;
            one_work = work_us(&r);
        } else {
            report_cores(tty, &r, c, passes, wall, one_wall, one_work, &s0, &s1);
        }
        if (c == cores)
            break;
    }
    run_free(&r);
    return rc;
}

static int usage(cz_tty_t *tty)
{
    cz_tty_printf(tty, "usage: heavy [-q] [-j 1-%d] [-s 1-%d] [-t seconds] [all|mandel|hash|mem|wave|compile]\n", CZ_POOL_CORES,
                  CZ_HEAVY_SCALE_MAX);
    return 2;
}

static bool parse_int(const char *s, int lo, int hi, int *out)
{
    char *e;
    long v = s ? strtol(s, &e, 10) : 0;
    if (!s || e == s || *e || v < lo || v > hi)
        return false;
    *out = (int)v;
    return true;
}

static int cmd_heavy(cz_tty_t *tty, int argc, char **argv)
{
    int scale = 1, seconds = 0, cores = 0, only = -1;
    bool quiet = false;
    for (int i = 1; i < argc; i++) {
        const char *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(argv[i], "-q")) {
            quiet = true;
        } else if (argv[i][0] == '-') {
            if (!(!strcmp(argv[i], "-s") && parse_int(val, 1, CZ_HEAVY_SCALE_MAX, &scale)) &&
                !(!strcmp(argv[i], "-t") && parse_int(val, 0, 86400, &seconds)) &&
                !(!strcmp(argv[i], "-j") && parse_int(val, 1, CZ_POOL_CORES, &cores)))
                return usage(tty);
            i++;
        } else if (strcmp(argv[i], "all")) {
            for (only = 0; only < CZ_HEAVY_KINDS && strcmp(argv[i], cz_heavy_name(only)); only++)
                ;
            if (only == CZ_HEAVY_KINDS)
                return usage(tty);
        }
    }
    if (!cores)
        cores = quiet ? CZ_POOL_CORES - 1 : 1;
    if (quiet && cores == CZ_POOL_CORES)
        return usage(tty);           /* there are three workers */
    int rc = 0;
    for (int k = 0; k < CZ_HEAVY_KINDS && rc == 0; k++)
        if (only < 0 || k == only)
            rc = run_kind(tty, (cz_heavy_kind_t)k, scale, seconds, cores, quiet);
    return rc;
}
CZ_SHELL_CMD(heavy, "heavy [-q] [-j cores] [-s scale] [-t secs] [all|mandel|hash|mem|wave|compile] - heavy CPU workloads, time on 1-4 cores",
             cmd_heavy);

static int cmd_cores(cz_tty_t *tty, int argc, char **argv)
{
    cz_pool_stats_t st;
    cz_pool_stats(&st);
    cz_sched_stats_t sched;
    cz_sched_stats(&sched);
    cz_tty_printf(tty, "ready max us low %lu normal %lu high %lu rt %lu\n",
                  sched.max_ready_us[0], sched.max_ready_us[1], sched.max_ready_us[2], sched.max_ready_us[3]);
    u64 up = CZ_MAX(cz_time_us(), 1u);
    cz_tty_printf(tty, "core  state     units     busy ms  busy%%  wakes\n");
    for (int c = 0; c < CZ_POOL_CORES; c++)
        cz_tty_printf(tty, "%4d  %-7s %7llu  %10llu  %5llu  %5llu\n", c,
                      !c ? "kernel" : (st.online >> c & 1) ? "worker" : "off", (unsigned long long)st.units[c],
                      (unsigned long long)(st.busy_us[c] / 1000), (unsigned long long)(st.busy_us[c] * 100 / up),
                      (unsigned long long)st.wakes[c]);
#ifdef CZ_POOL_RESIDENT
    cz_tty_printf(tty, "resident queued us: %lu\n", st.res_queue_us);
    for (int c = 1; c < CZ_POOL_CORES; c++)
        cz_tty_printf(tty, "resident %d run %lu wait %lu paused %lu us\n",
                      c, st.res_run_us[c], st.res_wait_us[c], st.res_pause_us[c]);
#endif
    cz_tty_printf(tty, "longest unit: %llu us, over %d ms: %llu\n", (unsigned long long)st.max_us, CZ_POOL_UNIT_US / 1000,
                  (unsigned long long)st.slow);
    cz_tty_printf(tty, "jobs running: %d\n", st.jobs);
    return 0;
}
CZ_SHELL_CMD(cores, "cores - worker pool: state and work of each CPU core", cmd_cores);
