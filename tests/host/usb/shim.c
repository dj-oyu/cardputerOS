/* Host stand-ins for the kernel APIs used by services/usb. */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/fs_sd.h>
#include <cz/soc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

const char cz_version_string[] = "CardputerOS 0.1 (host test)";

void *cz_malloc(size_t n) { return malloc(n ? n : 1); }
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
    if (!shim_verbose && level > CZ_LOG_ERR)
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "    [%c %s] ", "EWID"[level & 3], tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

u64 cz_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000u + (u64)ts.tv_nsec / 1000u;
}
u64 cz_time_ms(void) { return cz_time_us() / 1000; }
void cz_yield(void) {}

cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) { (void)f; }
void cz_waitq_init(cz_waitq_t *wq) { cz_list_init(&wq->waiters); }
int  cz_waitq_wait_until(cz_waitq_t *wq, u64 dl) { (void)wq; (void)dl; return -CZ_ETIMEDOUT; }
int  cz_waitq_wait(cz_waitq_t *wq, int ms) { (void)wq; (void)ms; return -CZ_ETIMEDOUT; }
int  shim_wakeups;
void cz_waitq_wake_all(cz_waitq_t *wq) { (void)wq; shim_wakeups++; }
void cz_waitq_wake_one(cz_waitq_t *wq) { (void)wq; shim_wakeups++; }
void cz_mutex_lock(cz_mutex_t *m) { (void)m; }
void cz_mutex_unlock(cz_mutex_t *m) { (void)m; }

/* block devices: the test registers its RAM disk here */
static cz_blockdev_t *devs[4];
int cz_blockdev_register(cz_blockdev_t *d)
{
    for (int i = 0; i < 4; i++)
        if (!devs[i]) {
            devs[i] = d;
            return 0;
        }
    return -CZ_ENOSPC;
}
cz_blockdev_t *cz_blockdev_find(const char *name)
{
    for (int i = 0; i < 4; i++)
        if (devs[i] && !strcmp(devs[i]->name, name))
            return devs[i];
    return NULL;
}

int cz_sd_info(cz_sd_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->present = true;
    out->manufacturer = 0x1B;
    out->oem[0] = 'S';
    out->oem[1] = 'M';
    out->serial = 0x12345678;
    out->year = 2024;
    out->month = 7;
    return 0;
}
int cz_mbox_get_board_serial(u64 *serial) { *serial = 0x00000000CAFE0042ull; return 0; }
