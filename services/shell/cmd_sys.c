/* System commands: echo, clear, free, ps, top, uptime, date, dmesg, sleep,
 * reboot, poweroff, set, get, uname, version.                               */
#include "sh_priv.h"
#include <cz/proc.h>
#include <cz/board.h>
#include <cz/hal.h>
#include <cz/services.h>

/* ---- echo / clear ------------------------------------------------------------ */
static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Interpret echo -e escapes in place; returns false if \c (stop output) seen. */
static bool unescape(char *s)
{
    char *o = s;
    bool go_on = true;
    while (*s) {
        if (*s != '\\' || !s[1]) {
            *o++ = *s++;
            continue;
        }
        s++;
        char c = *s++;
        switch (c) {
        case 'n': *o++ = '\n'; break;
        case 't': *o++ = '\t'; break;
        case 'r': *o++ = '\r'; break;
        case 'a': *o++ = '\a'; break;
        case 'b': *o++ = '\b'; break;
        case 'e': *o++ = 0x1b; break;
        case 'f': *o++ = '\f'; break;
        case 'v': *o++ = '\v'; break;
        case '\\': *o++ = '\\'; break;
        case 'c': go_on = false; *s = 0; break;
        case 'x': {
            int v = 0, n = 0;
            while (n < 2 && hexval(*s) >= 0)
                v = v * 16 + hexval(*s++), n++;
            if (n)
                *o++ = (char)v;
            else {
                *o++ = '\\';
                *o++ = 'x';
            }
            break;
        }
        case '0': {
            int v = 0, n = 0;
            while (n < 3 && *s >= '0' && *s <= '7')
                v = v * 8 + (*s++ - '0'), n++;
            *o++ = (char)v;
            break;
        }
        default: *o++ = '\\'; *o++ = c; break;
        }
    }
    *o = 0;
    return go_on;
}

static int cmd_echo(cz_tty_t *t, int argc, char **argv)
{
    bool nl = true, esc = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        const char *f = argv[i] + 1;
        if (strspn(f, "neE") != strlen(f))
            break;
        for (; *f; f++) {
            if (*f == 'n') nl = false;
            else if (*f == 'e') esc = true;
            else esc = false;
        }
    }
    for (; i < argc; i++) {
        bool go_on = true;
        if (esc)
            go_on = unescape(argv[i]);
        cz_tty_puts(t, argv[i]);
        if (!go_on)
            return 0;
        if (i + 1 < argc)
            cz_tty_puts(t, " ");
    }
    if (nl)
        cz_tty_puts(t, "\n");
    return 0;
}
CZ_SHELL_CMD(echo, "echo [-n] [-e] [text...] - print text (-e: \\n \\t \\xHH \\e escapes)", cmd_echo);

static int cmd_clear(cz_tty_t *t, int argc, char **argv)
{
    cz_tty_puts(t, "\x1b[H\x1b[2J\x1b[3J");
    return 0;
}
CZ_SHELL_CMD(clear, "clear - clear the screen", cmd_clear);

/* ---- memory / threads -------------------------------------------------------- */
static int cmd_free(cz_tty_t *t, int argc, char **argv)
{
    cz_heap_stats_t st;
    cz_heap_stats(&st);
    cz_tty_printf(t, "%-5s %8s %8s %8s %8s %8s\n", "KiB", "total", "used", "free", "largest", "peak");
    cz_tty_printf(t, "%-5s %8zu %8zu %8zu %8zu %8zu\n", "heap:", st.total / 1024, st.used / 1024,
                  st.free / 1024, st.largest_free / 1024, st.peak_used / 1024);
    cz_tty_printf(t, "allocations: %u  frees: %u  live: %u\n", st.allocs, st.frees, st.allocs - st.frees);
    return 0;
}
CZ_SHELL_CMD(free, "free - show heap memory usage", cmd_free);

static const char *const state_names[] = { "run", "block", "sleep", "dead" };
#define MAX_THREADS 96

static const char *tstate(int s) { return s >= 0 && s < 4 ? state_names[s] : "?"; }

static const char *const proc_states[] = { "run", "stop", "exit", "zombie" };

static int ps_procs(cz_tty_t *t)
{
    cz_proc_info_t *pi = cz_malloc(CZ_PROC_MAX * sizeof(*pi));
    if (!pi)
        return cz_shell_error(t, "ps", NULL, -CZ_ENOMEM);
    int n = cz_proc_list(pi, CZ_PROC_MAX);
    u64 now = cz_time_us();
    cz_tty_printf(t, "%5s %5s %-6s %3s %8s %7s %6s %s\n", "PID", "PPID", "STATE", "THR", "CPU(ms)", "WAKES/s", "MEM", "NAME");
    for (int i = 0; i < n; i++) {
        char mem[16];
        sh_human(pi[i].mem_used, mem);
        u64 age = now - pi[i].start_us;
        unsigned wps10 = age ? (unsigned)((u64)pi[i].timer_wakes * 10000000ull / age) : 0;
        const char *st = pi[i].unresponsive ? "unresp" : proc_states[pi[i].state & 3];
        cz_tty_printf(t, "%5d %5d %-6s %3d %8llu %5u.%u %6s %s\n", pi[i].pid, pi[i].ppid, st, pi[i].threads,
                      (unsigned long long)(pi[i].cpu_us / 1000), wps10 / 10, wps10 % 10, mem, pi[i].name);
    }
    cz_free(pi);
    return 0;
}

static int cmd_ps(cz_tty_t *t, int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "-p") == 0)
        return ps_procs(t);
    if (argc != 1) {
        cz_tty_puts(t, "usage: ps [-p]\n");
        return 2;
    }
    cz_thread_info_t *ti = cz_malloc(MAX_THREADS * sizeof(*ti));
    if (!ti)
        return cz_shell_error(t, "ps", NULL, -CZ_ENOMEM);
    int n = cz_thread_list(ti, MAX_THREADS);
    int cols, rows;
    cz_tty_size(t, &cols, &rows);
    int nw = cols >= 72 ? 20 : 13;           /* fits the 53 column LCD terminal */
    cz_tty_printf(t, "%3s %-*s %-5s %3s %4s %9s %s\n", "#", nw, "NAME", "STATE", "PRI", "PID", "CPU(ms)", "STACK(KiB)");
    for (int i = 0; i < n; i++) {
        cz_tty_printf(t, "%3d %-*.*s %-5s %3d %4d %9llu %zu/%zu\n", i, nw, nw, ti[i].name, tstate(ti[i].state),
                      ti[i].prio, ti[i].pid, (unsigned long long)(ti[i].cpu_us / 1000),
                      (ti[i].stack_used_max + 1023) / 1024, ti[i].stack_size / 1024);
    }
    cz_free(ti);
    return 0;
}
CZ_SHELL_CMD(ps, "ps [-p] - list threads (-p: processes)", cmd_ps);

/* `wakeups`: who wakes the CPU.  Counts since the previous call (or boot):
 * timer wakeups per thread (with the caller of the sleep or wait the timer
 * ended last), software timer callbacks, interrupts per IRQ.  Addresses
 * resolve with the kernel ELF of the same build (tools/symbolize.py). */
static struct {
    u64 at_us, timer_irqs;
    int nthr;
    char name[MAX_THREADS][24];
    u32 wakes[MAX_THREADS];
    int nfn;
    void *fn[16];
    u32 fn_n[16];
    u32 irq[CZ_IRQ_MAX];
} wk_prev;

static u32 wk_prev_thread(const char *name)
{
    for (int i = 0; i < wk_prev.nthr; i++)
        if (!strcmp(wk_prev.name[i], name))
            return wk_prev.wakes[i];
    return 0;
}

static u32 wk_prev_fn(void *fn)
{
    for (int i = 0; i < wk_prev.nfn; i++)
        if (wk_prev.fn[i] == fn)
            return wk_prev.fn_n[i];
    return 0;
}

static int cmd_wakeups(cz_tty_t *t, int argc, char **argv)
{
    (void)argc; (void)argv;
    cz_thread_info_t *ti = cz_malloc(MAX_THREADS * sizeof(*ti));
    if (!ti)
        return cz_shell_error(t, "wakeups", NULL, -CZ_ENOMEM);
    int n = cz_thread_list(ti, MAX_THREADS);
    cz_sched_stats_t ss;
    cz_sched_stats(&ss);
    u64 now = cz_time_us(), span = now - wk_prev.at_us;
    if (!span)
        span = 1;
#define WK_RATE(d) (unsigned long long)((u64)(d) * 1000000u / span), \
                   (unsigned)(((u64)(d) * 10000000u / span) % 10)
    u64 dti = ss.timer_irqs - wk_prev.timer_irqs;
    cz_tty_printf(t, "window %llu ms%s: %llu timer IRQs (%llu.%u/s)\n", (unsigned long long)(span / 1000),
                  wk_prev.at_us ? "" : " (since boot)", (unsigned long long)dti, WK_RATE(dti));
    cz_tty_puts(t, "threads woken by the timer:\n");
    /* print the busiest first (selection, n is small) */
    u32 d[MAX_THREADS];
    for (int i = 0; i < n; i++) {
        u32 pv = wk_prev_thread(ti[i].name);   /* a recreated thread (same name) starts at 0 */
        d[i] = ti[i].timer_wakes >= pv ? ti[i].timer_wakes - pv : ti[i].timer_wakes;
    }
    for (int shown = 0; shown < 12; shown++) {
        int best = -1;
        for (int i = 0; i < n; i++)
            if (d[i] && (best < 0 || d[i] > d[best]))
                best = i;
        if (best < 0)
            break;
        cz_tty_printf(t, "  %-20s %7u  %llu.%u/s  last %p\n", ti[best].name, d[best], WK_RATE(d[best]),
                      (void *)ti[best].timer_wake_pc);
        d[best] = 0;
    }
    void *fns[16];
    u32 cnt[16];
    int nf = cz_timer_fn_stats(fns, cnt, 16);
    cz_tty_puts(t, "software timer callbacks:\n");
    for (int i = 0; i < nf; i++) {
        u32 dd = cnt[i] - wk_prev_fn(fns[i]);
        if (dd)
            cz_tty_printf(t, "  fn %p %7u  %llu.%u/s\n", fns[i], dd, WK_RATE(dd));
    }
    cz_tty_puts(t, "interrupts:\n");
    for (int irq = 0; irq < CZ_IRQ_MAX; irq++) {
        u32 c = cz_irq_count(irq), dd = c - wk_prev.irq[irq];
        if (dd)
            cz_tty_printf(t, "  irq %3d %7u  %llu.%u/s\n", irq, dd, WK_RATE(dd));
        wk_prev.irq[irq] = c;
    }
#undef WK_RATE
    wk_prev.at_us = now;
    wk_prev.timer_irqs = ss.timer_irqs;
    wk_prev.nthr = n;
    for (int i = 0; i < n; i++) {
        memcpy(wk_prev.name[i], ti[i].name, sizeof(wk_prev.name[i]));
        wk_prev.wakes[i] = ti[i].timer_wakes;
    }
    wk_prev.nfn = nf;
    memcpy(wk_prev.fn, fns, sizeof(fns));
    memcpy(wk_prev.fn_n, cnt, sizeof(cnt));
    cz_free(ti);
    return 0;
}
CZ_SHELL_CMD(wakeups, "wakeups - timer wakeups per thread / timer / IRQ since the last call", cmd_wakeups);

static void fmt_uptime(u64 ms, char *out, size_t n)
{
    u64 s = ms / 1000;
    unsigned d = (unsigned)(s / 86400);
    if (d)
        snprintf(out, n, "%u day%s, %02u:%02u:%02u", d, d == 1 ? "" : "s", (unsigned)(s / 3600 % 24),
                 (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    else
        snprintf(out, n, "%02u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
}

static unsigned permille(u64 part, u64 whole)
{
    if (!whole)
        return 0;
    u64 v = part * 1000 / whole;
    return v > 1000 ? 1000 : (unsigned)v;
}

typedef struct {
    int idx;
    unsigned pm;
} top_row_t;

static int top_cmp(const void *a, const void *b)
{
    const top_row_t *x = a, *y = b;
    if (x->pm != y->pm)
        return x->pm < y->pm ? 1 : -1;
    return x->idx - y->idx;
}

static int cmd_top(cz_tty_t *t, int argc, char **argv)
{
    sh_opt_t o;
    int oi = sh_getopt(t, argc, argv, "n:d:b", &o);
    if (oi < 0)
        return 2;
    int iters = o.arg['n'] ? atoi(o.arg['n']) : 0;       /* 0 = until q */
    long delay = o.arg['d'] ? sh_parse_seconds(o.arg['d']) : 1000;
    if (delay < 100)
        delay = 100;
    bool batch = o.on['b'] || !sh_is_terminal(t);
    cz_thread_info_t *prev = cz_malloc(MAX_THREADS * sizeof(*prev));
    cz_thread_info_t *cur = cz_malloc(MAX_THREADS * sizeof(*cur));
    top_row_t *rows = cz_malloc(MAX_THREADS * sizeof(*rows));
    if (!prev || !cur || !rows) {
        cz_free(prev);
        cz_free(cur);
        cz_free(rows);
        return cz_shell_error(t, "top", NULL, -CZ_ENOMEM);
    }
    int np = cz_thread_list(prev, MAX_THREADS);
    u64 t_prev = cz_time_us(), idle_prev = cz_idle_time_us();
    static const char on[] = "\x1b[?1049h\x1b[?25l\x1b[H\x1b[2J", off[] = "\x1b[?25h\x1b[2J\x1b[H\x1b[?1049l";
    if (!batch) {
        while (cz_shell_background(t) && cz_shell_suspend(t))
            ;                          /* `top &`: wait for fg */
        cz_tty_puts(t, on);
    }
    int rc = 0;
    long wait = 300;                       /* first frame quickly */
    for (int frame = 0; iters == 0 || frame < iters; frame++) {
        /* wait for the refresh interval; q / Esc / Ctrl+C quit */
        bool quit = false;
        if (batch) {
            quit = cz_shell_sleep(t, (int)wait);
            if (quit)
                rc = 130;
        } else {
            u64 until = cz_time_ms() + (u64)wait;
            for (;;) {
                u64 now = cz_time_ms();
                if (now >= until)
                    break;
                int k = cz_tty_getkey(t, (int)(until - now));
                if (k == -CZ_ETIMEDOUT)
                    break;
                if (k < 0 || k == 'q' || k == 'Q' || k == CZ_TTY_CTRL('c') || k == CZ_TTY_KEY_ESC) {
                    quit = true;
                    break;
                }
                if (k == CZ_TTY_CTRL('z')) {
                    cz_tty_puts(t, off);
                    while (cz_shell_suspend(t) && cz_shell_background(t))
                        ;              /* bg: it needs the screen */
                    cz_tty_puts(t, on);
                    break;
                }
                if (k == ' ')
                    break;                 /* refresh now */
            }
        }
        if (quit)
            break;
        wait = delay;
        int n = cz_thread_list(cur, MAX_THREADS);
        u64 now = cz_time_us(), idle = cz_idle_time_us();
        u64 dt = now - t_prev, didle = idle - idle_prev;
        for (int i = 0; i < n; i++) {
            /* match with the previous sample by name and occurrence */
            int occ = 0;
            for (int j = 0; j < i; j++)
                if (!strcmp(cur[j].name, cur[i].name))
                    occ++;
            u64 before = 0;
            for (int j = 0; j < np; j++) {
                if (strcmp(prev[j].name, cur[i].name) != 0)
                    continue;
                if (occ-- == 0) {
                    before = prev[j].cpu_us;
                    break;
                }
            }
            rows[i].idx = i;
            rows[i].pm = permille(cur[i].cpu_us >= before ? cur[i].cpu_us - before : 0, dt);
        }
        qsort(rows, (size_t)n, sizeof(*rows), top_cmp);
        int cols, trows;
        cz_tty_size(t, &cols, &trows);
        char up[32];
        fmt_uptime(cz_time_ms(), up, sizeof(up));
        cz_heap_stats_t hs;
        cz_heap_stats(&hs);
        unsigned idle_pm = permille(didle, dt);
        const char *eol = batch ? "\n" : "\x1b[K\n";
        if (!batch)
            cz_tty_puts(t, "\x1b[H");
        cz_tty_printf(t, "top - up %s  cpu %u.%u%%  idle %u.%u%%", up,
                      (1000 - idle_pm) / 10, (1000 - idle_pm) % 10, idle_pm / 10, idle_pm % 10);
        int mhz = cz_pm_cpu_mhz();
        if (mhz > 0)
            cz_tty_printf(t, "  %d MHz", mhz);
        cz_tty_puts(t, eol);
        cz_tty_printf(t, "%d threads  heap %zu KiB used  %zu KiB free%s", n, hs.used / 1024, hs.free / 1024, eol);
        cz_tty_puts(t, eol);
        if (!batch)
            cz_tty_puts(t, "\x1b[7m");
        int nw = cols >= 72 ? 20 : 16;
        cz_tty_printf(t, "%-*s %-5s %4s %6s %9s", nw, "NAME", "STATE", "PRIO", "CPU%", "TIME(s)");
        if (!batch)
            cz_tty_puts(t, "\x1b[0m");
        cz_tty_puts(t, eol);
        int maxrows = batch ? n : trows - 5;
        for (int r = 0; r < n && r < maxrows; r++) {
            cz_thread_info_t *ti = &cur[rows[r].idx];
            cz_tty_printf(t, "%-*.*s %-5s %4d %4u.%u %9llu.%llu%s", nw, nw, ti->name, tstate(ti->state), ti->prio,
                          rows[r].pm / 10, rows[r].pm % 10, (unsigned long long)(ti->cpu_us / 1000000),
                          (unsigned long long)(ti->cpu_us / 100000 % 10), eol);
        }
        if (!batch)
            cz_tty_puts(t, "\x1b[J(q to quit)");
        else
            cz_tty_puts(t, "\n");
        cz_thread_info_t *sw = prev;
        prev = cur;
        cur = sw;
        np = n;
        t_prev = now;
        idle_prev = idle;
    }
    if (!batch)
        cz_tty_puts(t, off);
    cz_free(prev);
    cz_free(cur);
    cz_free(rows);
    return rc;
}
CZ_SHELL_CMD(top, "top [-n frames] [-d secs] [-b] - live thread CPU usage (q quits)", cmd_top);

static int cmd_uptime(cz_tty_t *t, int argc, char **argv)
{
    u64 ms = cz_time_ms();
    char up[32], now[20];
    fmt_uptime(ms, up, sizeof(up));
    sh_time_format(cz_wallclock(), now);
    unsigned idle = permille(cz_idle_time_us(), ms * 1000);
    cz_tty_printf(t, "%s up %s, idle %u.%u%%\n", now + 11, up, idle / 10, idle % 10);
    return 0;
}
CZ_SHELL_CMD(uptime, "uptime - time since boot and idle percentage", cmd_uptime);

/* ---- date ------------------------------------------------------------------------- */
static int cmd_date(cz_tty_t *t, int argc, char **argv)
{
    if (argc >= 2 && (!strcmp(argv[1], "set") || !strcmp(argv[1], "-s"))) {
        char buf[64] = "";
        for (int i = 2; i < argc; i++) {
            if (i > 2)
                strlcat(buf, " ", sizeof(buf));
            strlcat(buf, argv[i], sizeof(buf));
        }
        long long v;
        if (sh_time_parse(buf, &v) < 0) {
            cz_tty_puts(t, "date: expected \"YYYY-MM-DD HH:MM:SS\"\n");
            return 1;
        }
        cz_wallclock_set((i64)v);
        cz_rtc_set((i64)v);                /* persist if an RTC is present */
    } else if (argc >= 2 && !strcmp(argv[1], "+%s")) {
        cz_tty_printf(t, "%lld\n", (long long)cz_wallclock());
        return 0;
    } else if (argc >= 2) {
        cz_tty_puts(t, "usage: date [+%s] | date set \"YYYY-MM-DD HH:MM:SS\"\n");
        return 2;
    }
    char now[20];
    sh_time_format(cz_wallclock(), now);
    cz_tty_printf(t, "%s UTC\n", now);
    return 0;
}
CZ_SHELL_CMD(date, "date [+%s] | date set \"YYYY-MM-DD HH:MM:SS\" - show/set the clock (UTC)", cmd_date);

/* ---- dmesg ------------------------------------------------------------------------ */
static int cmd_dmesg(cz_tty_t *t, int argc, char **argv)
{
    int lines = argc > 1 ? atoi(argv[1]) : 0;
    size_t cap = 64 * 1024;
    char *buf = cz_malloc(cap);
    if (!buf)
        return cz_shell_error(t, "dmesg", NULL, -CZ_ENOMEM);
    size_t n = cz_log_read(buf, cap);
    size_t start = 0;
    if (n == cap) {                       /* ring wrapped: skip the partial line */
        while (start < n && buf[start] != '\n')
            start++;
        if (start < n)
            start++;
    }
    if (lines > 0) {
        size_t p = n;
        int cnt = 0;
        if (p > start && buf[p - 1] == '\n')
            p--;
        while (p > start) {
            if (buf[p - 1] == '\n' && ++cnt == lines)
                break;
            p--;
        }
        start = p;
    }
    int rc = 0;
    for (size_t i = start; i < n; i += 512) {
        size_t k = n - i < 512 ? n - i : 512;
        cz_tty_write(t, buf + i, k);
        if (cz_shell_interrupted(t)) {
            rc = 130;
            break;
        }
    }
    cz_free(buf);
    return rc;
}
CZ_SHELL_CMD(dmesg, "dmesg [lines] - show the kernel log (last N lines)", cmd_dmesg);

/* ---- sleep / power ---------------------------------------------------------------- */
static int cmd_sleep(cz_tty_t *t, int argc, char **argv)
{
    long ms = argc > 1 ? sh_parse_seconds(argv[1]) : -1;
    if (ms < 0) {
        cz_tty_puts(t, "usage: sleep SECONDS (e.g. 2 or 0.5)\n");
        return 2;
    }
    return cz_shell_sleep(t, (int)ms) ? 130 : 0;
}
CZ_SHELL_CMD(sleep, "sleep SECONDS - wait (fractions allowed, Ctrl+C aborts)", cmd_sleep);

static int cmd_reboot(cz_tty_t *t, int argc, char **argv)
{
    cz_tty_puts(t, "Rebooting...\n");
    cz_settings_save();
    cz_sleep_ms(100);
    cz_reboot();
}
CZ_SHELL_CMD(reboot, "reboot - restart the device", cmd_reboot);

static int cmd_poweroff(cz_tty_t *t, int argc, char **argv)
{
    cz_tty_puts(t, "Powering off...\n");
    cz_settings_save();
    cz_sleep_ms(100);
    cz_poweroff();
}
CZ_SHELL_CMD(poweroff, "poweroff - switch the device off", cmd_poweroff);

/* ---- settings ----------------------------------------------------------------------- */
static int cmd_set(cz_tty_t *t, int argc, char **argv)
{
    if (argc < 3) {
        cz_tty_puts(t, "usage: set KEY VALUE   (e.g. set display.brightness 60)\n");
        return 2;
    }
    char value[256] = "";
    for (int i = 2; i < argc; i++) {
        if (i > 2)
            strlcat(value, " ", sizeof(value));
        strlcat(value, argv[i], sizeof(value));
    }
    int r = cz_setting_set(argv[1], value);
    if (r < 0)
        return cz_shell_error(t, "set", argv[1], r);
    return 0;
}
CZ_SHELL_CMD(set, "set KEY VALUE - change a persistent setting", cmd_set);

static int cmd_get(cz_tty_t *t, int argc, char **argv)
{
    if (argc < 2) {
        cz_tty_puts(t, "usage: get KEY [default]\n");
        return 2;
    }
    const char *v = cz_setting_get(argv[1], argc > 2 ? argv[2] : NULL);
    if (!v) {
        cz_tty_printf(t, "get: %s: not set\n", argv[1]);
        return 1;
    }
    cz_tty_printf(t, "%s\n", v);
    return 0;
}
CZ_SHELL_CMD(get, "get KEY [default] - print a persistent setting", cmd_get);

/* ---- uname / version ------------------------------------------------------------------ */
static const char *platform_name(void)
{
    switch (cz_platform()) {
    case CZ_PLATFORM_HW: return "cardputer-zero";
    case CZ_PLATFORM_EMU: return "emulator";
    case CZ_PLATFORM_QEMU: return "qemu";
    default: return "unknown";
    }
}

static int cmd_uname(cz_tty_t *t, int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "-a"))
        cz_tty_printf(t, "CardputerOS %s %s aarch64 %s\n", cz_setting_get("system.hostname", "cardputer"),
                      cz_version_string, platform_name());
    else
        cz_tty_puts(t, "CardputerOS\n");
    return 0;
}
CZ_SHELL_CMD(uname, "uname [-a] - print system information", cmd_uname);

/* services/update (optional): build id stamped by tools/build.py, A/B slot */
#include <cz/update.h>
extern const char *cz_build_id(void) CZ_WEAK;
extern int cz_update_info(cz_update_info_t *out, bool scan_slots) CZ_WEAK;

static int cmd_version(cz_tty_t *t, int argc, char **argv)
{
    cz_tty_printf(t, "%s\nplatform: %s\n", cz_version_string, platform_name());
    if (cz_build_id) {
        char slot = '?';
        cz_update_info_t ui;
        if (cz_update_info && cz_update_info(&ui, false) == 0)
            slot = ui.slot;
        cz_tty_printf(t, "build: %s, slot %c\n", cz_build_id(), slot);
    }
    return 0;
}
CZ_SHELL_CMD(version, "version - print the OS version", cmd_version);
