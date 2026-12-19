/* Bring-up diagnostics on the SD card (no serial adapter needed).
 *
 *  - Boot log: the kernel log (dmesg) is appended to /sd/system/logs/boot.log
 *    by its own thread: at 5 s, 30 s, 120 s, 300 s after boot, every 0.5 s
 *    while the hardware check runs, on `diag save` and at shutdown.  Only new
 *    log bytes are written, so a freeze loses at most the last half second.
 *    The previous boot's file is kept as boot.prev.log.
 *  - Hardware check: if /sd/system/hwcheck.sh exists, its lines (shell
 *    commands; '#' comments; "# timeout N" sets the per-step limit in
 *    seconds, default 30) run once per boot from 8 s on.  Each step runs in
 *    its own thread: a step that does not finish in time is reported as
 *    TIMEOUT and left behind, and the check goes on with the next line.
 *    Output: /sd/system/logs/hwcheck.txt.  Step starts are also logged, so
 *    boot.log shows what the kernel said during each step.
 *  Put the card back into a PC to read both files.
 *
 *  Settings: diag.bootlog (default 1), diag.hwcheck (default 1).
 *  Nothing is written while /sd is not mounted (e.g. exported over USB).
 *  Cost: two threads that sleep; a few file writes in the first minutes. */
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <cz/power_pm.h>
#include <cz/board.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define TAG        "diag"
#define LOG_DIR    "/sd/system/logs"
#define BOOT_LOG   LOG_DIR "/boot.log"
#define BOOT_PREV  LOG_DIR "/boot.prev.log"
#define HW_SCRIPT  "/sd/system/hwcheck.sh"
#define HW_OUT     LOG_DIR "/hwcheck.txt"
#define STEP_TIMEOUT_S 30

static cz_mutex_t log_lock;          /* boot.log writer state */
static u64 log_pos;                  /* log bytes already on the card */
static bool rotated;
static char log_buf[4096];

static cz_mutex_t out_lock;          /* hwcheck.txt + step hand-over */
static cz_file_t *hw_file;
static volatile bool hw_running;

static cz_waitq_t saver_wq = CZ_WAITQ_INIT(saver_wq);
static volatile bool save_req;

static bool sd_ready(void) { return cz_is_mounted("/sd"); }

/* ---- boot log --------------------------------------------------------------- */
static bool log_has_new(void)
{
    u64 p = log_pos;
    char c;
    return cz_log_read_from(&p, &c, 1, NULL) != 0 || !rotated;
}

/* Append the log bytes not yet on the card (lock held). */
static int append_log_locked(void)
{
    if (!sd_ready() || !cz_setting_get_int("diag.bootlog", 1))
        return -CZ_ENODEV;
    int flags = CZ_O_WRONLY | CZ_O_CREAT | CZ_O_APPEND;
    cz_mkdir_p(LOG_DIR);
    if (!rotated) {
        cz_unlink(BOOT_PREV);
        cz_rename(BOOT_LOG, BOOT_PREV);
        flags = CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC;
        log_pos = 0;
    }
    cz_file_t *f;
    int r = cz_open(BOOT_LOG, flags, &f);
    if (r)
        return r;
    rotated = true;
    for (;;) {
        u64 lost = 0;
        size_t n = cz_log_read_from(&log_pos, log_buf, sizeof(log_buf), &lost);
        if (lost) {
            char m[64];
            int k = snprintf(m, sizeof(m), "[diag: %llu log bytes lost]\n", (unsigned long long)lost);
            cz_write(f, m, (size_t)k);
        }
        if (!n)
            break;
        ssize_t w = cz_write(f, log_buf, n);
        if (w < 0) {
            r = (int)w;
            break;
        }
    }
    int s = cz_fsync(f);
    cz_close(f);
    return r ? r : s;
}

static int save_boot_log(void)
{
    cz_mutex_lock(&log_lock);
    int r = append_log_locked();
    cz_mutex_unlock(&log_lock);
    return r;
}

static void request_save(void)
{
    save_req = true;
    cz_waitq_wake_all(&saver_wq);
}

/* Keeps the card copy of the log current.  Higher priority than the check
 * steps so that a busy step does not starve it. */
static void saver_thread(void *arg)
{
    (void)arg;
    static const u32 at_ms[] = { 5000, 30000, 120000, 300000 };
    size_t next = 0;
    bool announced = false;
    for (;;) {
        u64 now = cz_time_ms();
        while (next < CZ_ARRAY_SIZE(at_ms) && at_ms[next] <= now)
            next++;
        int wait = hw_running ? 500 : next < CZ_ARRAY_SIZE(at_ms) ? (int)(at_ms[next] - now) : -1;
        cz_wait_event(&saver_wq, save_req, wait);
        save_req = false;
        if (cz_time_ms() < at_ms[0] && !hw_running)
            continue;
        if (log_has_new() && save_boot_log() == 0 && !announced) {
            announced = true;
            CZ_LOGI(TAG, "boot log saved to %s", BOOT_LOG);
        }
        if (hw_running && cz_mutex_trylock(&out_lock)) {
            if (hw_file)
                cz_fsync(hw_file);
            cz_mutex_unlock(&out_lock);
        }
    }
}

/* ---- hardware check ------------------------------------------------------- */
typedef struct {
    cz_tty_t tty;
    char line[200];
    int rc;
    char last;                    /* last byte the command wrote */
    bool done, abandoned;         /* under out_lock */
    cz_waitq_t wq;
} step_t;

/* No input ever arrives.  A bounded wait times out normally (so `sleep` and
 * the Ctrl+C polling of long commands behave as on a quiet terminal); a
 * wait-forever read reports the tty closed so interactive commands end. */
static int ftty_read(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    (void)t; (void)buf; (void)n;
    if (timeout_ms < 0)
        return -CZ_ECLOSED;
    if (timeout_ms > 0)
        cz_sleep_ms((u32)timeout_ms);
    return 0;
}

static int ftty_write(cz_tty_t *t, const void *buf, size_t n)
{
    step_t *s = t->priv;
    cz_mutex_lock(&out_lock);
    if (!s->abandoned && hw_file && n) {
        cz_write(hw_file, buf, n);
        s->last = ((const char *)buf)[n - 1];
    }
    cz_mutex_unlock(&out_lock);
    return (int)n;
}

static void ftty_size(cz_tty_t *t, int *cols, int *rows) { (void)t; *cols = 80; *rows = 24; }

static void hw_print(const char *fmt, ...) CZ_PRINTF(1, 2);
static void hw_print(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    cz_mutex_lock(&out_lock);
    if (hw_file) {
        cz_write(hw_file, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1);
        cz_fsync(hw_file);
    }
    cz_mutex_unlock(&out_lock);
}

static void step_thread(void *arg)
{
    step_t *s = arg;
    s->rc = cz_shell_exec(&s->tty, s->line);
    cz_tty_release(&s->tty);
    cz_mutex_lock(&out_lock);
    s->done = true;
    bool orphan = s->abandoned;
    cz_mutex_unlock(&out_lock);
    if (orphan)
        free(s);                  /* the check gave up on this step long ago */
    else
        cz_waitq_wake_all(&s->wq);
}

/* Run one line; returns false if it had to be left running. */
static bool run_step(const char *line, int timeout_s)
{
    step_t *s = calloc(1, sizeof(*s));
    if (!s)
        return true;
    strncpy(s->line, line, sizeof(s->line) - 1);
    s->tty = (cz_tty_t){ .read = ftty_read, .write = ftty_write, .get_size = ftty_size, .priv = s };
    s->last = '\n';
    cz_waitq_init(&s->wq);
    cz_tty_set_onlcr(&s->tty, false);
    u64 t0 = cz_time_ms();
    hw_print("### %s   (t=%llu ms)\n", line, (unsigned long long)t0);
    CZ_LOGI(TAG, "step: %s", line);
    request_save();
    cz_thread_t *th = cz_thread_create("hwcheck", step_thread, s, 32 * 1024, CZ_PRIO_NORMAL);
    if (!th) {
        hw_print("### -> cannot start a thread\n\n");
        free(s);
        return true;
    }
    cz_wait_event(&s->wq, s->done, timeout_s * 1000);
    cz_mutex_lock(&out_lock);
    bool done = s->done;
    if (!done)
        s->abandoned = true;      /* its output is dropped from now on */
    char last = s->last;
    cz_mutex_unlock(&out_lock);
    if (done) {
        cz_thread_join(th);
        hw_print("%s### -> exit %d, %llu ms\n\n", last == '\n' ? "" : "\n", s->rc,
                 (unsigned long long)(cz_time_ms() - t0));
        free(s);
        return true;
    }
    CZ_LOGW(TAG, "step '%s' still running after %d s: left behind", line, timeout_s);
    hw_print("%s### -> TIMEOUT: still running after %d s, skipped (see boot.log)\n\n",
             last == '\n' ? "" : "\n", timeout_s);
    return false;
}

static void run_hwcheck(void)
{
    if (!sd_ready() || !cz_setting_get_int("diag.hwcheck", 1) || hw_running)
        return;
    char *script = NULL;
    size_t len = 0;
    if (cz_read_file(HW_SCRIPT, &script, &len) != 0)
        return;                                           /* no script: nothing to do */
    cz_mkdir_p(LOG_DIR);
    cz_file_t *f;
    if (cz_open(HW_OUT, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f) != 0) {
        free(script);
        return;
    }
    cz_mutex_lock(&out_lock);
    hw_file = f;
    cz_mutex_unlock(&out_lock);
    hw_running = true;
    CZ_LOGI(TAG, "running %s -> %s", HW_SCRIPT, HW_OUT);
    hw_print("CardputerOS hardware check, %s\nplatform %d, uptime %llu ms\n\n", cz_version_string,
             (int)cz_platform(), (unsigned long long)cz_time_ms());
    int timeout_s = STEP_TIMEOUT_S, left = 0;
    char *save = NULL;
    for (char *line = strtok_r(script, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ' || line[l - 1] == '\t'))
            line[--l] = 0;
        while (*line == ' ' || *line == '\t')
            line++;
        if (!strncmp(line, "# timeout ", 10)) {
            int v = atoi(line + 10);
            if (v > 0)
                timeout_s = v;
            continue;
        }
        if (!*line || *line == '#')
            continue;
        if (!sd_ready())                                  /* card exported meanwhile */
            break;
        if (!run_step(line, timeout_s))
            left++;
    }
    hw_print("### done (t=%llu ms)%s\n", (unsigned long long)cz_time_ms(),
             left ? ", some steps timed out" : "");
    cz_mutex_lock(&out_lock);
    hw_file = NULL;
    cz_mutex_unlock(&out_lock);
    cz_close(f);
    free(script);
    hw_running = false;
    CZ_LOGI(TAG, "hardware check finished (%d step%s timed out)", left, left == 1 ? "" : "s");
    request_save();
}

static void diag_thread(void *arg)
{
    (void)arg;
    if (cz_time_ms() < 8000)
        cz_sleep_ms((u32)(8000 - cz_time_ms()));
    run_hwcheck();
}

static void diag_shutdown(int reason)
{
    (void)reason;
    if (cz_mutex_trylock(&out_lock)) {          /* never block the power-off */
        if (hw_file)
            cz_fsync(hw_file);
        cz_mutex_unlock(&out_lock);
    }
    if (cz_mutex_trylock(&log_lock)) {
        CZ_LOGI(TAG, "shutdown (reason %d)", reason);
        append_log_locked();
        cz_mutex_unlock(&log_lock);
    }
}

static int diag_init(void)
{
    cz_mutex_init(&log_lock);
    cz_mutex_init(&out_lock);
    cz_pm_add_shutdown_hook(diag_shutdown);
    if (!cz_thread_create("diag-log", saver_thread, NULL, 16 * 1024, CZ_PRIO_HIGH) ||
        !cz_thread_create("diag", diag_thread, NULL, 16 * 1024, CZ_PRIO_LOW))
        CZ_LOGW(TAG, "no thread");
    return 0;
}
CZ_INIT(diag_init, CZ_INIT_SERVICE);

static int cmd_diag(cz_tty_t *t, int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "save")) {
        int r = save_boot_log();
        cz_tty_printf(t, r ? "diag: cannot save (%d)\n" : "boot log saved to " BOOT_LOG "\n", r);
        return r ? 1 : 0;
    }
    if (argc > 1 && !strcmp(argv[1], "hwcheck")) {
        if (hw_running) {
            cz_tty_puts(t, "diag: hardware check already running\n");
            return 1;
        }
        run_hwcheck();
        cz_tty_puts(t, "hardware check written to " HW_OUT "\n");
        return 0;
    }
    cz_tty_puts(t, "usage: diag save | hwcheck\n"
                   "  boot log -> " BOOT_LOG " (5/30/120/300 s, 0.5 s during the check, shutdown)\n"
                   "  " HW_SCRIPT " -> " HW_OUT " (once per boot)\n");
    return argc > 1 ? 1 : 0;
}
CZ_SHELL_CMD(diag, "diag save|hwcheck - write the boot log / hardware check to the SD card", cmd_diag);
