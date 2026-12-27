/* tests/host/v3d/shim.c — host stand-ins for the kernel APIs used by
 * drivers/vc/v3d.c and gui/tinygl/gl_frontend.c.  The DMA pool is plain aligned
 * host memory (CZ_DMA_BUS() still ORs in the 0xC0000000 alias, which the tests
 * check), caches are not modelled, and "waiting" is real time so the bounded
 * timeout logic is exercised for real.                                */
#include <cz/kernel.h>
#include <cz/tty.h>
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
void *cz_dma_alloc(size_t size, size_t align)
{
    void *p = NULL;
    if (align < sizeof(void *))
        align = sizeof(void *);
    if (posix_memalign(&p, align, size) != 0)
        return NULL;
    memset(p, 0, size);
    return p;
}
void cz_dma_free(void *p) { free(p); }
void *cz_malloc(size_t n) { return calloc(1, n); }
void *cz_calloc(size_t n, size_t s) { return calloc(n, s ? s : 1); }
void *cz_realloc(void *p, size_t n) { return realloc(p, n); }
void  cz_free(void *p) { free(p); }
void *cz_memalign(size_t align, size_t n) { return cz_dma_alloc(n, align); }
size_t cz_malloc_usable_size(void *p) { (void)p; return 0; }
void cz_heap_stats(cz_heap_stats_t *st) { memset(st, 0, sizeof(*st)); }
void cz_dma_stats(cz_heap_stats_t *st) { memset(st, 0, sizeof(*st)); }

void cz_dcache_clean(const void *a, size_t n) { (void)a; (void)n; }
void cz_dcache_invalidate(void *a, size_t n) { (void)a; (void)n; }
void cz_dcache_clean_invalidate(const void *a, size_t n) { (void)a; (void)n; }

/* Capture standalone job requests without dereferencing a truncated bus address. */
int mock_hw, mock_execute_len = -CZ_ENOSYS;
u32 mock_execute_status, mock_request[4];
int mock_mbox_qpu_enable_ok = 1;
int cz_mbox_call_tag(u32 tag, void *data, u32 req_len, u32 buf_len)
{
    if (tag == 0x00030011u && req_len == 16 && buf_len == 16) {
        extern void mock_perf_tick(void);
        mock_perf_tick();
        memcpy(mock_request, data, 16);
        memcpy(data, &mock_execute_status, 4);
        return mock_execute_len;
    }
    if (tag == 0x00030012u)
        return mock_mbox_qpu_enable_ok ? 0 : -CZ_EIO;
    return -CZ_ENOSYS;
}

cz_platform_t cz_platform(void) { return mock_hw ? CZ_PLATFORM_HW : CZ_PLATFORM_EMU; }

char mock_perf_output[4096];
int cz_tty_printf(cz_tty_t *tty, const char *fmt, ...)
{
    (void)tty;
    size_t used = strlen(mock_perf_output);
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(mock_perf_output + used, sizeof(mock_perf_output) - used, fmt, ap);
    va_end(ap);
    return n;
}
