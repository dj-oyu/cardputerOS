/* Host mock of the CardputerOS kernel API used by the display driver.
 *
 * Cooperative scheduling is emulated with pthreads plus one global kernel
 * lock (GKL): a thread runs only while it holds the GKL and gives it up only
 * in blocking calls (sleep, waitq/sem/mutex waits, yield) - exactly the
 * points where the real cooperative scheduler switches threads.  So races
 * that cannot happen on the target cannot happen here either, and races that
 * can happen there show up here too.                                       */
#define _DARWIN_C_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include "mock.h"

static pthread_mutex_t gkl = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gcond = PTHREAD_COND_INITIALIZER;
static struct timespec t_start;
int mock_verbose;

struct cz_thread {
    const char *name;
    cz_thread_fn fn;
    void *arg;
    pthread_t pt;
};
static __thread struct cz_thread *self;
static struct cz_thread main_thread = { "main" };

void mock_kernel_init(void)
{
    clock_gettime(CLOCK_MONOTONIC, &t_start);
    mock_verbose = getenv("VERBOSE") != NULL;
    pthread_mutex_lock(&gkl);
    self = &main_thread;
}

void mock_gkl_lock(void) { pthread_mutex_lock(&gkl); }
void mock_gkl_unlock(void) { pthread_mutex_unlock(&gkl); }

/* ---- time ------------------------------------------------------------------ */
u64 cz_time_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)(t.tv_sec - t_start.tv_sec) * 1000000u + (u64)((t.tv_nsec - t_start.tv_nsec) / 1000);
}
u64 cz_time_ms(void) { return cz_time_us() / 1000; }
double mock_now_ms(void) { return cz_time_us() / 1000.0; }

static void abs_deadline(struct timespec *ts, u64 us_from_now)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += (time_t)(us_from_now / 1000000u);
    ts->tv_nsec += (long)(us_from_now % 1000000u) * 1000;
    if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; }
}

void cz_delay_us(u32 us) { struct timespec t = { us / 1000000, (long)(us % 1000000) * 1000 }; nanosleep(&t, NULL); }
void cz_delay_ms(u32 ms) { cz_delay_us(ms * 1000); }

void cz_sleep_us(u64 us)
{
    u64 end = cz_time_us() + us;
    while (cz_time_us() < end) {
        struct timespec ts;
        abs_deadline(&ts, end - cz_time_us());
        pthread_cond_timedwait(&gcond, &gkl, &ts);
    }
}
void cz_sleep_ms(u32 ms) { cz_sleep_us((u64)ms * 1000); }
void cz_yield(void) { pthread_mutex_unlock(&gkl); sched_yield(); pthread_mutex_lock(&gkl); }
i64 cz_wallclock(void) { return 0; }
void cz_wallclock_set(i64 s) { (void)s; }

/* ---- wait queues: generation counter per queue (side table) --------------- */
static struct { const void *key; unsigned long gen; } wqtab[256];
static unsigned long *wq_gen(const void *wq)
{
    for (int i = 0; i < 256; i++)
        if (wqtab[i].key == wq)
            return &wqtab[i].gen;
    for (int i = 0; i < 256; i++)
        if (!wqtab[i].key) {
            wqtab[i].key = wq;
            return &wqtab[i].gen;
        }
    fprintf(stderr, "mock: waitq table full\n");
    abort();
}
void cz_waitq_init(cz_waitq_t *wq) { cz_list_init(&wq->waiters); (void)wq_gen(wq); }
int cz_waitq_wait(cz_waitq_t *wq, int timeout_ms)
{
    if (timeout_ms == 0)
        return -CZ_ETIMEDOUT;
    unsigned long *g = wq_gen(wq), start = *g;
    u64 end = timeout_ms < 0 ? 0 : cz_time_us() + (u64)timeout_ms * 1000;
    while (*g == start) {
        if (timeout_ms < 0) {
            pthread_cond_wait(&gcond, &gkl);
        } else {
            u64 now = cz_time_us();
            if (now >= end)
                return -CZ_ETIMEDOUT;
            struct timespec ts;
            abs_deadline(&ts, end - now);
            pthread_cond_timedwait(&gcond, &gkl, &ts);
        }
    }
    return 0;
}
int cz_waitq_wait_until(cz_waitq_t *wq, u64 deadline_us)
{
    if (deadline_us == ~0ULL)
        return cz_waitq_wait(wq, -1);
    u64 now = cz_time_us();
    if (now >= deadline_us)
        return -CZ_ETIMEDOUT;
    return cz_waitq_wait(wq, (int)((deadline_us - now + 999) / 1000));
}
void cz_waitq_wake_all(cz_waitq_t *wq) { (*wq_gen(wq))++; pthread_cond_broadcast(&gcond); }
void cz_waitq_wake_one(cz_waitq_t *wq) { cz_waitq_wake_all(wq); }

void cz_sem_init(cz_sem_t *s, int initial) { s->count = initial; cz_waitq_init(&s->wq); }
int cz_sem_wait(cz_sem_t *s, int timeout_ms)
{
    u64 end = timeout_ms < 0 ? 0 : cz_time_us() + (u64)timeout_ms * 1000;
    while (s->count <= 0) {
        if (timeout_ms == 0)
            return -CZ_ETIMEDOUT;
        int left = -1;
        if (timeout_ms > 0) {
            u64 now = cz_time_us();
            if (now >= end)
                return -CZ_ETIMEDOUT;
            left = (int)((end - now + 999) / 1000);
        }
        cz_waitq_wait(&s->wq, left);
    }
    s->count--;
    return 0;
}
void cz_sem_post(cz_sem_t *s) { s->count++; cz_waitq_wake_all(&s->wq); }

void cz_mutex_init(cz_mutex_t *m) { m->owner = NULL; m->depth = 0; cz_waitq_init(&m->wq); }
void cz_mutex_lock(cz_mutex_t *m)
{
    if (m->owner == self) {
        m->depth++;
        return;
    }
    while (m->owner)
        cz_waitq_wait(&m->wq, -1);
    m->owner = self;
    m->depth = 1;
}
bool cz_mutex_trylock(cz_mutex_t *m)
{
    if (m->owner && m->owner != self)
        return false;
    cz_mutex_lock(m);
    return true;
}
void cz_mutex_unlock(cz_mutex_t *m)
{
    if (m->owner != self) {
        fprintf(stderr, "mock: mutex unlock by non-owner\n");
        abort();
    }
    if (--m->depth == 0) {
        m->owner = NULL;
        cz_waitq_wake_all(&m->wq);
    }
}

/* ---- threads ------------------------------------------------------------------ */
static void *thread_tramp(void *p)
{
    struct cz_thread *t = p;
    pthread_mutex_lock(&gkl);
    self = t;
    t->fn(t->arg);
    pthread_mutex_unlock(&gkl);
    return NULL;
}
static struct cz_thread mock_threads[32];
static size_t mock_nthreads;

cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack_size, int prio)
{
    (void)stack_size;
    (void)prio;
    struct cz_thread *t = (mock_nthreads < 32) ? &mock_threads[mock_nthreads++] : calloc(1, sizeof(*t));
    memset(t, 0, sizeof(*t));
    t->name = name;
    t->fn = fn;
    t->arg = arg;
    pthread_create(&t->pt, NULL, thread_tramp, t);
    pthread_detach(t->pt);
    return t;
}
cz_thread_t *cz_thread_self(void) { return self; }
const char *cz_thread_name(cz_thread_t *t) { return t ? t->name : "?"; }

/* ---- irq / misc ----------------------------------------------------------------- */
int mock_irq_masked;
cz_irqflags_t cz_irq_save(void) { return mock_irq_masked ? 0x80 : 0; }   /* DAIF.I */
void cz_irq_restore(cz_irqflags_t f) { (void)f; }
bool cz_in_irq(void) { return false; }
cz_platform_t cz_platform(void) { return CZ_PLATFORM_HW; }
bool cz_pv_present(void) { return false; }

void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (!mock_verbose && level > CZ_LOG_WARN)
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%8.2f] %c %s: ", mock_now_ms(), "EWID"[level & 3], tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
void cz_panic(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "PANIC: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    abort();
}

/* ---- memory ------------------------------------------------------------------------ */
void *cz_malloc(size_t n) { return malloc(n); }
void *cz_calloc(size_t n, size_t s) { return calloc(n, s); }
void cz_free(void *p) { free(p); }

#define MAX_DMA_BUFS 16
static struct { u8 *p; size_t n; } dma_bufs[MAX_DMA_BUFS];
void *cz_dma_alloc(size_t size, size_t align)
{
    void *p = NULL;
    if (posix_memalign(&p, align < sizeof(void *) ? sizeof(void *) : align, size))
        return NULL;
    for (int i = 0; i < MAX_DMA_BUFS; i++)
        if (!dma_bufs[i].p) {
            dma_bufs[i].p = p;
            dma_bufs[i].n = size;
            break;
        }
    return p;
}
void cz_dma_free(void *p)
{
    for (int i = 0; i < MAX_DMA_BUFS; i++)
        if (dma_bufs[i].p == p)
            dma_bufs[i].p = NULL;
    free(p);
}
bool mock_is_dma_mem(const void *p, size_t n)
{
    for (int i = 0; i < MAX_DMA_BUFS; i++)
        if (dma_bufs[i].p && (const u8 *)p >= dma_bufs[i].p && (const u8 *)p + n <= dma_bufs[i].p + dma_bufs[i].n)
            return true;
    return false;
}
