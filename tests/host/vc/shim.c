/* Host stand-ins for the kernel APIs used by drivers/vc/vchiq.c.
 * Wait queues never really block: cz_waitq_wait_until runs the optional
 * shim_idle_hook (the test drives the mock VPU from there) and then reports
 * a timeout, so condition loops make progress without a scheduler.       */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

int shim_verbose;
volatile int shim_wakeups;          /* counted wake_all / wake_one calls     */
void (*shim_idle_hook)(void);       /* driven while "blocked"                */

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

void cz_sleep_ms(u32 ms)
{
    struct timespec ts = { ms / 1000u, (ms % 1000u) * 1000000ul };
    nanosleep(&ts, NULL);
}
void cz_sleep_us(u64 us)
{
    struct timespec ts = { us / 1000000u, (us % 1000000u) * 1000ul };
    nanosleep(&ts, NULL);
}

cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) { (void)f; }
bool cz_in_irq(void) { return false; }

void cz_waitq_init(cz_waitq_t *wq) { cz_list_init(&wq->waiters); }
int cz_waitq_wait_until(cz_waitq_t *wq, u64 dl)
{
    (void)wq; (void)dl;
    if (shim_idle_hook)
        shim_idle_hook();
    return -CZ_ETIMEDOUT;
}
int cz_waitq_wait(cz_waitq_t *wq, int ms) { (void)ms; return cz_waitq_wait_until(wq, 0); }
void cz_waitq_wake_all(cz_waitq_t *wq) { (void)wq; shim_wakeups++; }
void cz_waitq_wake_one(cz_waitq_t *wq) { (void)wq; shim_wakeups++; }

void cz_mutex_init(cz_mutex_t *m) { (void)m; }
void cz_mutex_lock(cz_mutex_t *m) { (void)m; }
bool cz_mutex_trylock(cz_mutex_t *m) { (void)m; return true; }
void cz_mutex_unlock(cz_mutex_t *m) { (void)m; }

static int plat = CZ_PLATFORM_HW;
cz_platform_t cz_platform(void) { return (cz_platform_t)plat; }
void shim_platform(int p) { plat = p; }

/* The DMA pool: the driver keeps its slot ring for the whole session on
 * purpose (detect_leaks=0 in run.sh).                                     */
static size_t dma_bytes;
void *cz_dma_alloc(size_t size, size_t align)
{
    void *p = NULL;
    if (align < sizeof(void *))
        align = sizeof(void *);
    if (posix_memalign(&p, align, size ? size : 1) != 0)
        return NULL;
    memset(p, 0, size);
    dma_bytes += size;
    return p;
}
void cz_dma_free(void *p) { free(p); }
size_t shim_dma_bytes(void) { return dma_bytes; }
