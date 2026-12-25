/* After a panic: a record that survives the restart, and the restart itself.
 *
 * cz_panic() calls cz__panic_record() before it draws the panic screen.  The
 * record (message, thread, uptime, build, the tail of the kernel log) goes to
 * .noinit, which a reset neither loads nor clears, and is cleaned to RAM.
 * After the screen, cz__panic_restart() waits kernel.panic_reboot_s seconds
 * (default 10, 0 = stay on the panic screen) and resets the SoC with the PM
 * watchdog.  On the device the watchdog is armed first, so the reset also
 * comes if the wait itself hangs.  The wait polls the counter with IRQs
 * masked: a panic is the end of this boot, there is nothing left to save
 * power for.
 *
 * Boot loops: a panic within PANIC_QUICK_MS of the boot counts as "quick";
 * after PANIC_LOOP_MAX quick panics in a row the system stays on the panic
 * screen instead of restarting again.
 *
 * The next boot logs the record ("crash:" lines, so boot.log on the card has
 * it; not "panic:", which log watchers take for a panic of the boot itself),
 * posts a notification, and `panic` in the shell shows it again.
 */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define REC_MAGIC       0x43494E50u    /* "PNIC" */
#define PANIC_QUICK_MS  120000u
#define PANIC_LOOP_MAX  3
#define DEFAULT_S       10
#define MAX_S           15             /* the PM watchdog counts up to 16 s */

typedef struct {
    u32  magic, size;
    char build[17];
    char thread[23];
    u64  uptime_ms;
    i64  wallclock;
    u32  quick;                        /* quick panics in a row, this one included */
    u32  restarted;                    /* the system restarted by itself */
    char msg[256];
    char log[2048];                    /* tail of the kernel log, whole lines */
    u32  sum;
} panic_rec_t;

static panic_rec_t rec __attribute__((section(".noinit"), aligned(64)));
static panic_rec_t last;               /* the previous boot's record (valid if last.magic) */
static u32 reboot_s = DEFAULT_S;
static u32 quick_before;               /* quick panics that led to this boot */

extern const char cz_build_id_marker[] __attribute__((weak));
extern i64 cz_wallclock(void) __attribute__((weak));
extern int cz_watchdog_start(u32 timeout_ms) __attribute__((weak));
extern void cz_watchdog_reboot(void) __attribute__((weak));
extern void cz_ui_notify(const char *title, const char *msg) __attribute__((weak));
extern int cz_setting_get_int(const char *key, int def) __attribute__((weak));
extern int cz_setting_set_int(const char *key, int value) __attribute__((weak));

static u32 rec_sum(const panic_rec_t *r)
{
    const u8 *p = (const u8 *)r;
    u32 h = 2166136261u;
    for (size_t i = 0; i < offsetof(panic_rec_t, sum); i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static bool rec_valid(const panic_rec_t *r)
{
    return r->magic == REC_MAGIC && r->size == sizeof(*r) && r->sum == rec_sum(r);
}

/* ---- in the panic (IRQs masked, the heap may be broken) ---------------------- */
void cz__panic_record(const char *msg, const char *thread)
{
    memset(&rec, 0, sizeof(rec));
    rec.magic = REC_MAGIC;
    rec.size = sizeof(rec);
    strlcpy(rec.build, cz_build_id_marker ? cz_build_id_marker + 10 : "", sizeof(rec.build));
    strlcpy(rec.thread, thread ? thread : "?", sizeof(rec.thread));
    strlcpy(rec.msg, msg ? msg : "", sizeof(rec.msg));
    rec.uptime_ms = cz_time_ms();
    rec.wallclock = cz_wallclock ? cz_wallclock() : 0;
    rec.quick = rec.uptime_ms < PANIC_QUICK_MS ? quick_before + 1 : 0;
    /* the log tail: the last complete lines that fit */
    static char tmp[4096];
    size_t n = cz_log_read(tmp, sizeof(tmp));
    size_t from = n > sizeof(rec.log) - 1 ? n - (sizeof(rec.log) - 1) : 0;
    if (from) {
        while (from < n && tmp[from - 1] != '\n')
            from++;
    }
    memcpy(rec.log, tmp + from, n - from);
    rec.log[n - from] = 0;
    rec.sum = rec_sum(&rec);
    cz_dcache_clean(&rec, sizeof(rec));
}

/* Seconds until the restart, 0 if the system stays on the panic screen. */
u32 cz__panic_restart_delay(void)
{
    if (!reboot_s)
        return 0;
    if (rec.quick >= PANIC_LOOP_MAX)
        return 0;
    if (cz_platform() == CZ_PLATFORM_HW ? !cz_watchdog_start : !cz_watchdog_reboot)
        return 0;
    return reboot_s;
}

/* Wait, then reset.  Returns only if no restart is configured or possible. */
void cz__panic_restart(void)
{
    u32 s = cz__panic_restart_delay();
    if (!s) {
        if (reboot_s && rec.quick >= PANIC_LOOP_MAX)
            cz_printk("!!! %u panics within %u s of a boot: not restarting again\n", rec.quick,
                      PANIC_QUICK_MS / 1000);
        return;
    }
    cz_printk("!!! restarting in %u s (kernel.panic_reboot_s)\n", s);
    rec.restarted = 1;
    rec.sum = rec_sum(&rec);
    cz_dcache_clean(&rec, sizeof(rec));
    if (cz_platform() == CZ_PLATFORM_HW && cz_watchdog_start) {
        cz_watchdog_start(s * 1000);   /* the SoC resets by itself */
        for (;;)
            __asm__ volatile("wfi");
    }
    u64 frq, t0, now;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(t0));
    do {
        __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(now));
    } while (now - t0 < s * frq);
    cz_watchdog_reboot();
}

/* ---- the next boot ------------------------------------------------------------ */
static void log_record(const panic_rec_t *r)
{
    char when[48] = "";
    if (r->wallclock > 0) {
        time_t t = (time_t)r->wallclock;
        struct tm tm;
        if (localtime_r(&t, &tm))
            strftime(when, sizeof(when), " (%Y-%m-%d %H:%M:%S)", &tm);
    }
    CZ_LOGE("crash", "previous boot (build %s) panicked at %llu.%03llu s%s in thread '%s'%s", r->build,
            (unsigned long long)(r->uptime_ms / 1000), (unsigned long long)(r->uptime_ms % 1000), when,
            r->thread, r->restarted ? ", restarted by itself" : "");
    CZ_LOGE("crash", "%s", r->msg);
    /* the log lines before it, without the panic lines themselves */
    const char *p = r->log;
    int shown = 0;
    while (*p && shown < 40) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len && strncmp(p, "!!! ", 4) != 0) {
            CZ_LOGE("crash", "| %.*s", (int)CZ_MIN(len, (size_t)200), p);
            shown++;
        }
        if (!nl)
            break;
        p = nl + 1;
    }
}

static int panicrec_init(void)
{
    if (rec_valid(&rec)) {
        rec.build[sizeof(rec.build) - 1] = 0;
        rec.thread[sizeof(rec.thread) - 1] = 0;
        rec.msg[sizeof(rec.msg) - 1] = 0;
        rec.log[sizeof(rec.log) - 1] = 0;
        last = rec;
        quick_before = rec.quick;
        log_record(&last);
    }
    memset(&rec, 0, sizeof(rec));
    cz_dcache_clean(&rec, sizeof(rec));
    return 0;
}
CZ_INIT(panicrec_init, CZ_INIT_CORE);

static void read_setting(void)
{
    int s = cz_setting_get_int ? cz_setting_get_int("kernel.panic_reboot_s", DEFAULT_S) : DEFAULT_S;
    reboot_s = (u32)CZ_CLAMP(s, 0, MAX_S);
}

static int panicrec_late(void)
{
    read_setting();
    if (last.magic && cz_ui_notify) {
        char m[160];
        snprintf(m, sizeof(m), "%s the system error: %.100s", last.restarted ? "Restarted after" : "Rebooted after",
                 last.msg);
        cz_ui_notify("System error", m);
    }
    return 0;
}
CZ_INIT(panicrec_late, CZ_INIT_SERVICE);

/* ---- shell -------------------------------------------------------------------- */
static int cmd_panic(cz_tty_t *tty, int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "test")) {
        cz_panic("panic test from the shell%s%s", argc >= 3 ? ": " : "", argc >= 3 ? argv[2] : "");
    }
    if (argc >= 3 && !strcmp(argv[1], "reboot")) {
        int s = atoi(argv[2]);
        if (s < 0 || s > MAX_S) {
            cz_tty_printf(tty, "panic reboot: 0 (stay on the panic screen) or 1..%d seconds\n", MAX_S);
            return 1;
        }
        if (cz_setting_set_int)
            cz_setting_set_int("kernel.panic_reboot_s", s);
        reboot_s = (u32)s;
    } else if (argc >= 2) {
        cz_tty_printf(tty, "usage: panic [reboot SECONDS | test [MESSAGE]]\n");
        return 1;
    }
    if (reboot_s)
        cz_tty_printf(tty, "after a panic: restart in %u s (kernel.panic_reboot_s), not after %d quick panics in a row\n",
                      reboot_s, PANIC_LOOP_MAX);
    else
        cz_tty_printf(tty, "after a panic: stay on the panic screen (kernel.panic_reboot_s=0)\n");
    if (!last.magic) {
        cz_tty_printf(tty, "the previous boot did not panic\n");
        return 0;
    }
    cz_tty_printf(tty, "previous boot (build %s): panic at %llu.%03llu s in thread '%s'%s\n  %s\n", last.build,
                  (unsigned long long)(last.uptime_ms / 1000), (unsigned long long)(last.uptime_ms % 1000),
                  last.thread, last.restarted ? ", restarted by itself" : "", last.msg);
    cz_tty_printf(tty, "log before it:\n%s", last.log);
    return 0;
}
CZ_SHELL_CMD(panic, "panic [reboot S|test] - last panic, restart delay after a panic", cmd_panic);
