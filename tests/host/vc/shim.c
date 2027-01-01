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
#include <pthread.h>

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

/* Real recursive pthread mutexes mapped by cz_mutex_t pointer so TSan
 * verifies multi-threaded contention in drivers/vc/vchiq.c & mmal.c. */
#define SHIM_MAX_MUTEXES 64
static pthread_mutex_t g_mx_tbl_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { cz_mutex_t *key; pthread_mutex_t pm; bool used; } g_mx[SHIM_MAX_MUTEXES];

static pthread_mutex_t *mx_for(cz_mutex_t *m)
{
    pthread_mutex_lock(&g_mx_tbl_lock);
    for (int i = 0; i < SHIM_MAX_MUTEXES; i++) {
        if (g_mx[i].used && g_mx[i].key == m) {
            pthread_mutex_unlock(&g_mx_tbl_lock);
            return &g_mx[i].pm;
        }
    }
    for (int i = 0; i < SHIM_MAX_MUTEXES; i++) {
        if (!g_mx[i].used) {
            pthread_mutexattr_t a;
            pthread_mutexattr_init(&a);
            pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
            pthread_mutex_init(&g_mx[i].pm, &a);
            pthread_mutexattr_destroy(&a);
            g_mx[i].key = m;
            g_mx[i].used = true;
            pthread_mutex_unlock(&g_mx_tbl_lock);
            return &g_mx[i].pm;
        }
    }
    pthread_mutex_unlock(&g_mx_tbl_lock);
    abort();
}

void cz_mutex_init(cz_mutex_t *m) { (void)mx_for(m); }
void cz_mutex_lock(cz_mutex_t *m) { pthread_mutex_lock(mx_for(m)); }
bool cz_mutex_trylock(cz_mutex_t *m) { return pthread_mutex_trylock(mx_for(m)) == 0; }
void cz_mutex_unlock(cz_mutex_t *m) { pthread_mutex_unlock(mx_for(m)); }

static int plat = CZ_PLATFORM_HW;
cz_platform_t cz_platform(void) { return (cz_platform_t)plat; }
void shim_platform(int p) { plat = p; }

/* Separate DMA pool vs general heap tracking: mirrors CardputerOS's TLSF
 * heap where calling cz_free() on a cz_dma_alloc() pointer panics immediately. */
#define SHIM_MAX_PTRS 256
static pthread_mutex_t g_alloc_lock = PTHREAD_MUTEX_INITIALIZER;
static void *g_dma_ptrs[SHIM_MAX_PTRS];
static void *g_heap_ptrs[SHIM_MAX_PTRS];
static size_t dma_bytes;

static void ptr_add(void **tbl, void *p)
{
    if (!p) return;
    pthread_mutex_lock(&g_alloc_lock);
    for (int i = 0; i < SHIM_MAX_PTRS; i++) {
        if (!tbl[i]) { tbl[i] = p; pthread_mutex_unlock(&g_alloc_lock); return; }
    }
    pthread_mutex_unlock(&g_alloc_lock);
}

static bool ptr_remove(void **tbl, void *p)
{
    if (!p) return false;
    pthread_mutex_lock(&g_alloc_lock);
    for (int i = 0; i < SHIM_MAX_PTRS; i++) {
        if (tbl[i] == p) { tbl[i] = NULL; pthread_mutex_unlock(&g_alloc_lock); return true; }
    }
    pthread_mutex_unlock(&g_alloc_lock);
    return false;
}

static bool ptr_has(void **tbl, void *p)
{
    if (!p) return false;
    pthread_mutex_lock(&g_alloc_lock);
    for (int i = 0; i < SHIM_MAX_PTRS; i++) {
        if (tbl[i] == p) { pthread_mutex_unlock(&g_alloc_lock); return true; }
    }
    pthread_mutex_unlock(&g_alloc_lock);
    return false;
}

void *cz_dma_alloc(size_t size, size_t align)
{
    void *p = NULL;
    if (align < sizeof(void *))
        align = sizeof(void *);
    if (posix_memalign(&p, align, size ? size : 1) != 0)
        return NULL;
    memset(p, 0, size);
    dma_bytes += size;
    ptr_add(g_dma_ptrs, p);
    return p;
}

void cz_dma_free(void *p)
{
    if (!p) return;
    if (ptr_has(g_heap_ptrs, p)) {
        fprintf(stderr, "FATAL: cz_dma_free() called on heap pointer %p!\n", p);
        abort();
    }
    ptr_remove(g_dma_ptrs, p);
    free(p);
}

void *cz_malloc(size_t size)
{
    void *p = malloc(size ? size : 1);
    ptr_add(g_heap_ptrs, p);
    return p;
}

void *cz_calloc(size_t n, size_t size)
{
    void *p = calloc(n ? n : 1, size ? size : 1);
    ptr_add(g_heap_ptrs, p);
    return p;
}

void *cz_memalign(size_t align, size_t size)
{
    void *p = NULL;
    if (align < sizeof(void *))
        align = sizeof(void *);
    if (posix_memalign(&p, align, size ? size : 1) != 0)
        return NULL;
    ptr_add(g_heap_ptrs, p);
    return p;
}

void cz_free(void *p)
{
    if (!p) return;
    if (ptr_has(g_dma_ptrs, p)) {
        fprintf(stderr, "FATAL: cz_free() called on cz_dma_alloc() pointer %p!\n", p);
        abort();
    }
    ptr_remove(g_heap_ptrs, p);
    free(p);
}

/* Firmware side of zero copy: the heap block at a bus address. */
void *shim_heap_by_bus(u32 bus)
{
    void *p = NULL;
    pthread_mutex_lock(&g_alloc_lock);
    for (int i = 0; i < SHIM_MAX_PTRS && !p; i++)
        if (g_heap_ptrs[i] && CZ_PHYS_TO_BUS(g_heap_ptrs[i]) == bus)
            p = g_heap_ptrs[i];
    pthread_mutex_unlock(&g_alloc_lock);
    return p;
}
unsigned shim_heap_live(void)
{
    unsigned n = 0;
    for (int i = 0; i < SHIM_MAX_PTRS; i++)
        n += g_heap_ptrs[i] != NULL;
    return n;
}

bool shim_dma_pointer(void *p) { return ptr_has(g_dma_ptrs, p); }

void *shim_rx_base;
size_t shim_rx_bytes;
unsigned shim_rx_phase;
void cz_dcache_invalidate(void *addr, size_t len)
{
    if (shim_rx_phase == 2 && addr == shim_rx_base && len == shim_rx_bytes)
        shim_rx_phase = 3;
    else
        shim_rx_phase = 99;
}
void cz_dcache_clean(const void *addr, size_t len) { (void)addr; (void)len; }
void cz_dcache_clean_invalidate(const void *addr, size_t len)
{
    if (!shim_rx_phase && addr == shim_rx_base && len == shim_rx_bytes)
        shim_rx_phase = 1;
    else
        shim_rx_phase = 99;
}

size_t shim_dma_bytes(void) { return dma_bytes; }
