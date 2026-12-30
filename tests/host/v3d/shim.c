/* tests/host/v3d/shim.c — host stand-ins for the kernel APIs used by
 * drivers/vc/v3d.c and gui/tinygl/gl_frontend.c.  The DMA pool is plain aligned
 * host memory (CZ_DMA_BUS() still ORs in the 0xC0000000 alias, which the tests
 * check), caches are not modelled, and "waiting" is real time so the bounded
 * timeout logic is exercised for real.                                */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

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
u64 cz_time_ms(void) { return cz_time_us() / 1000u; }
void cz_yield(void) {}
void cz_sleep_ms(u32 ms)
{
    struct timespec ts = { ms / 1000u, (ms % 1000u) * 1000000ul };
    nanosleep(&ts, NULL);
}
void cz_sleep_us(u64 us)
{
    struct timespec ts = { (time_t)(us / 1000000u), (us % 1000000u) * 1000ul };
    nanosleep(&ts, NULL);
}

/* Memory: the DMA pool and the general heap are the same host heap here. */
void *shim_last_dma;
void *cz_dma_alloc(size_t size, size_t align)
{
    void *p = NULL;
    if (align < sizeof(void *))
        align = sizeof(void *);
    if (posix_memalign(&p, align, size) != 0)
        return NULL;
    memset(p, 0, size);
    return shim_last_dma = p;
}
void cz_dma_free(void *p) { free(p); }
void *cz_malloc(size_t n) { return calloc(1, n); }
void *cz_calloc(size_t n, size_t s) { return calloc(n, s ? s : 1); }
void *cz_realloc(void *p, size_t n) { return realloc(p, n); }
void  cz_free(void *p) { free(p); }
void *shim_atlas;
void *cz_memalign(size_t align, size_t n)
{
    void *p = cz_dma_alloc(n, align);
    if (align == 4096 && n >= 256 * 1024) shim_atlas = p;
    return p;
}
size_t cz_malloc_usable_size(void *p) { (void)p; return 0; }
void cz_heap_stats(cz_heap_stats_t *st) { memset(st, 0, sizeof(*st)); }
void cz_dma_stats(cz_heap_stats_t *st) { memset(st, 0, sizeof(*st)); }

/* How much of the cache the driver walks.  On the device the memory of
 * cz_dma_alloc() is not cached; here a test says so (shim_dma_uncached), and
 * names the one buffer that is from somewhere else (shim_cached). */
int shim_dma_uncached;
const void *shim_cached;
size_t shim_cache_bytes;
bool cz_v3d_mock_cached(const void *p) { return !shim_dma_uncached || p == shim_cached; }
void cz_dcache_clean(const void *a, size_t n) { (void)a; shim_cache_bytes += n; }
void cz_dcache_invalidate(void *a, size_t n) { (void)a; shim_cache_bytes += n; }
void cz_dcache_clean_invalidate(const void *a, size_t n) { (void)a; shim_cache_bytes += n; }

/* Mailbox: the QPU enable tag succeeds, everything else is unsupported. */
int mock_mbox_qpu_enable_ok = 1;
int cz_mbox_call_tag(u32 tag, void *data, u32 req_len, u32 buf_len)
{
    (void)data; (void)req_len; (void)buf_len;
    if (tag == 0x00030012u)
        return mock_mbox_qpu_enable_ok ? 0 : -CZ_EIO;
    return -CZ_ENOSYS;
}

int shim_mock_hw;
cz_platform_t cz_platform(void) { return shim_mock_hw ? CZ_PLATFORM_HW : CZ_PLATFORM_EMU; }
