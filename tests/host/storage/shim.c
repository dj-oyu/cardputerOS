/* Host (macOS/Linux) stand-ins for the kernel APIs used by fs/ so that the
 * VFS, RAM fs, FatFs glue and settings store can be unit tested natively. */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/board.h>
#include <cz/services.h>
#include <cz/power_pm.h>
#include <cz/elfapp.h>
#include <cz/usb_msc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>

void *cz_malloc(size_t n) { return malloc(n ? n : 1); }
void *cz_calloc(size_t n, size_t s) { return calloc(n ? n : 1, s ? s : 1); }
void *cz_realloc(void *p, size_t n) { return realloc(p, n ? n : 1); }
void cz_free(void *p) { free(p); }
void *cz_memalign(size_t a, size_t n)
{
    void *p = NULL;
    if (a < sizeof(void *))
        a = sizeof(void *);
    return posix_memalign(&p, a, n ? n : 1) ? NULL : p;
}

int shim_verbose;
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (level > CZ_LOG_INFO || (!shim_verbose && level > CZ_LOG_WARN))
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%c %s: ", "EWID"[level & 3], tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

int cz_tty_printf(cz_tty_t *t, const char *fmt, ...)
{
    (void)t;
    va_list ap;
    va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}

u64 shim_skew_us;               /* sleeping moves the clock instead of waiting */
u64 cz_time_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (u64)tv.tv_sec * 1000000u + (u64)tv.tv_usec + shim_skew_us;
}
u64 cz_time_ms(void) { return cz_time_us() / 1000; }
i64 cz_wallclock(void) { return (i64)time(NULL); }
void cz_yield(void) {}
void cz_sleep_ms(u32 ms) { shim_skew_us += (u64)ms * 1000; }
void cz_sleep_us(u64 us) { shim_skew_us += us; }
void cz_delay_us(u32 us) { shim_skew_us += us; }
cz_platform_t cz_platform(void) { return CZ_PLATFORM_EMU; }
cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) { (void)f; }
bool cz_in_irq(void) { return false; }

/* what fs/media.c talks to */
u64 shim_activity_ms;
u64 cz_input_last_activity_ms(void) { return shim_activity_ms; }
cz_pm_listener_t shim_pm;
int cz_pm_add_listener(cz_pm_listener_t fn) { shim_pm = fn; return 0; }
char shim_note[256];
int shim_notes, shim_player_stops;
void cz_ui_notify(const char *title, const char *msg)
{
    snprintf(shim_note, sizeof(shim_note), "%s: %s", title, msg);
    shim_notes++;
}
const char *shim_playing = "";
void cz_player_status(cz_player_status_t *st)
{
    memset(st, 0, sizeof(*st));
    snprintf(st->path, sizeof(st->path), "%s", shim_playing);
}
void cz_player_stop(void) { shim_player_stops++; shim_playing = ""; }
int cz_elfapp_scan(void) { return 0; }
void cz_ui_request_redraw(void) {}
bool shim_exported;
int cz_usb_msc_info(cz_msc_info_t *o)
{
    memset(o, 0, sizeof(*o));
    o->state = shim_exported ? CZ_MSC_CONNECTED : CZ_MSC_OFF;
    return 0;
}

/* single threaded: locks are counters, threads are not started (the media
 * thread's work is done by cz__media_step) */
bool shim_threads;
void cz_mutex_init(cz_mutex_t *m) { m->owner = NULL; m->depth = 0; }
void cz_mutex_lock(cz_mutex_t *m) { m->depth++; }
void cz_mutex_unlock(cz_mutex_t *m) { m->depth--; }
void cz_sem_init(cz_sem_t *s, int initial) { s->count = initial; }
void cz_sem_post(cz_sem_t *s) { s->count++; }
int cz_sem_wait(cz_sem_t *s, int timeout_ms)
{
    (void)timeout_ms;
    if (s->count > 0) {
        s->count--;
        return 0;
    }
    return -CZ_ETIMEDOUT;
}
cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio)
{
    (void)name; (void)fn; (void)arg; (void)stack; (void)prio;
    static int dummy;
    return shim_threads ? (cz_thread_t *)&dummy : NULL;
}
void cz_timer_start(cz_timer_t *t, u32 delay_ms, u32 period_ms, void (*fn)(cz_timer_t *, void *), void *arg)
{
    t->fn = fn;
    t->arg = arg;
    t->period_ms = period_ms;
    t->deadline_us = cz_time_us() + (u64)delay_ms * 1000;
    t->active = true;
}
void cz_timer_stop(cz_timer_t *t) { t->active = false; }

#define MAX_BLK 8
static cz_blockdev_t *blk[MAX_BLK];
int cz_blockdev_register(cz_blockdev_t *d)
{
    for (int i = 0; i < MAX_BLK; i++)
        if (!blk[i]) {
            blk[i] = d;
            return 0;
        }
    return -CZ_ENOSPC;
}
int cz_blockdev_unregister(cz_blockdev_t *d)
{
    for (int i = 0; i < MAX_BLK; i++)
        if (blk[i] == d) {
            blk[i] = NULL;
            return 0;
        }
    return -CZ_ENOENT;
}
cz_blockdev_t *cz_blockdev_find(const char *name)
{
    for (int i = 0; i < MAX_BLK; i++)
        if (blk[i] && (!name || strcmp(blk[i]->name, name) == 0))
            return blk[i];
    return NULL;
}
