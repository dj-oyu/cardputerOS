/* Host mocks of the SoC SPI/GPIO API and the IO-expander PWM.
 * Every SPI transfer is recorded together with the DC (GPIO25) level.  DMA
 * transfers complete asynchronously on a "hardware" thread after the time
 * the bytes would need on the wire; the source buffer is snapshotted at
 * start and compared at the end, so a driver that touches its source
 * buffer while the DMA runs is caught.                                    */
#define _DARWIN_C_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <cz/services.h>
#include "mock.h"

xfer_t *mock_xfers;
volatile int mock_nxfers;
static int xcap;
pwm_ev_t mock_pwm[4096];
int mock_npwm;
int mock_errors;
int mock_dc_fsel = -1;
int mock_dma_inflight;
double mock_spi_mhz = 60.0;
int mock_dma_enosys;
int mock_dma_fail;      /* 1: DMA never completes, 2: the soc's watchdog aborts it 300 ms late, half sent;
                         * 3: completes in time, but the CPU was busy: told 300 ms late */
int mock_spi_aborts;
static struct { int active, idx; u8 *snap; size_t len; } hung;
static int dc_level;

void mock_hw_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "  MOCK ERROR [%.1f ms]: ", mock_now_ms());
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    mock_errors++;
}

static int record(int dma, u32 hz, const u8 *data, size_t len)
{
    if (mock_nxfers == xcap) {
        xcap = xcap ? xcap * 2 : 1024;
        mock_xfers = realloc(mock_xfers, sizeof(xfer_t) * (size_t)xcap);
    }
    xfer_t *x = &mock_xfers[mock_nxfers];
    x->dma = dma;
    x->hz = hz;
    x->dc = dc_level;
    x->len = len;
    x->data = NULL;
    if (data) {
        x->data = malloc(len);
        memcpy(x->data, data, len);
    }
    x->t_ms = x->t_end_ms = mock_now_ms();
    return mock_nxfers++;
}

/* CE0, mode 0; pixels at CZ_LCD_SPI_HZ, commands/parameters at <= 10 MHz
 * (like Linux' mipi_dbi).  test_st7789.c checks which rate is used where. */
static void check_cfg(const cz_spi_cfg_t *cfg)
{
    if (cfg->cs != CZ_LCD_SPI_CS || cfg->mode != 0 || (cfg->hz != CZ_LCD_SPI_HZ && cfg->hz > 10000000))
        mock_hw_error("unexpected SPI cfg cs=%u mode=%u hz=%u", cfg->cs, cfg->mode, cfg->hz);
}

int cz_spi_transfer(const cz_spi_cfg_t *cfg, const u8 *tx, u8 *rx, size_t len)
{
    check_cfg(cfg);
    if (mock_dma_inflight)
        mock_hw_error("polled SPI transfer while a DMA transfer is running");
    if (!tx || !len)
        mock_hw_error("empty SPI transfer");
    record(0, cfg->hz, tx, len);
    return 0;
}

/* ---- DMA engine ---------------------------------------------------------------- */
static pthread_mutex_t dma_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t dma_cv = PTHREAD_COND_INITIALIZER;
static struct {
    int pending;
    cz_spi_part_t part;
    void (*done)(void *);
    void *arg;
    cz_spi_next_fn next;
    int idx;
    u8 *snap;
} dreq;
static struct { const u8 *p; size_t n; } cleaned[8];
static unsigned ncleaned;

void cz_dcache_clean(const void *p, size_t n)
{
    cleaned[ncleaned % 8].p = p;
    cleaned[ncleaned++ % 8].n = n;
}

/* What DMA reads for a part, packed; the memory must be safe or cleaned. */
static u8 *gather(const cz_spi_part_t *t, int check)
{
    const size_t len = (size_t)t->row * t->rows, span = (size_t)t->pitch * (t->rows - 1) + t->row;
    if (check) {
        int ok = mock_is_dma_mem(t->p, span);
        for (int i = 0; i < 8; i++)
            ok |= cleaned[i].p && (const u8 *)t->p >= cleaned[i].p && (const u8 *)t->p + span <= cleaned[i].p + cleaned[i].n;
        if (!ok || !len)
            mock_hw_error("DMA from memory that is neither DMA-safe nor cleaned (%p, %zu)", t->p, span);
        if (t->rows > 1 && ((t->row | t->pitch | (uintptr_t)t->p) & 3))
            mock_hw_error("2D DMA that is not aligned to 4 bytes");
    }
    u8 *d = malloc(len);
    for (u32 y = 0; y < t->rows; y++)
        memcpy(d + (size_t)y * t->row, (const u8 *)t->p + (size_t)y * t->pitch, t->row);
    return d;
}
static int dma_result;
int cz_spi_last_dma_result(void) { return dma_result; }
static int in_next;     /* inside a next() of cz_spi_write_dma_parts */

static void *dma_thread(void *unused)
{
    for (;;) {
        pthread_mutex_lock(&dma_mtx);
        while (!dreq.pending)
            pthread_cond_wait(&dma_cv, &dma_mtx);
        cz_spi_part_t part = dreq.part;
        size_t len = (size_t)part.row * part.rows;
        void (*done)(void *) = dreq.done;
        void *arg = dreq.arg;
        cz_spi_next_fn next = dreq.next;
        int idx = dreq.idx;
        u8 *snap = dreq.snap;
        dreq.pending = 0;
        pthread_mutex_unlock(&dma_mtx);

        if (mock_dma_fail == 1) {        /* never completes: wait for cz_spi_abort */
            mock_gkl_lock();
            hung.active = 1;
            hung.idx = idx;
            hung.snap = snap;
            hung.len = len;
            mock_gkl_unlock();
            continue;
        }
    part:;
        double us = (double)len * 8.0 / mock_spi_mhz;   /* wire time */
        if (mock_dma_fail == 2)
            us += 300000.0;              /* soc watchdog abort: done() comes late */
        struct timespec t = { (time_t)(us / 1e6), (long)((us - (time_t)(us / 1e6) * 1e6) * 1000.0) };
        nanosleep(&t, NULL);

        mock_gkl_lock();
        u8 *now = gather(&part, 0);
        if (memcmp(snap, now, len) != 0)
            mock_hw_error("DMA source buffer modified while the transfer was running");
        free(now);
        if (mock_dma_fail == 2)
            mock_xfers[idx].len = len / 2;   /* only part of it reached the panel */
        mock_xfers[idx].data = snap;
        mock_xfers[idx].t_end_ms = mock_now_ms();
        mock_dma_inflight = 0;
        if (next && mock_dma_fail != 2) {
            in_next = 1;
            const bool more = next(arg, &part);
            in_next = 0;
            if (more) {
                snap = gather(&part, 1);
                len = (size_t)part.row * part.rows;
                idx = record(1, CZ_LCD_SPI_HZ, NULL, len);
                mock_dma_inflight = 1;
                mock_gkl_unlock();
                goto part;
            }
        }
        if (mock_dma_fail == 3) {        /* the bus is free, but nobody has said so yet */
            mock_gkl_unlock();
            nanosleep(&(struct timespec){ 0, 300000000 }, NULL);
            mock_gkl_lock();
        }
        dma_result = mock_dma_fail == 2 ? -CZ_ETIMEDOUT : 0;
        if (done)
            done(arg);   /* soc.h: completion callback runs in thread context */
        mock_gkl_unlock();
    }
    return NULL;
}

void mock_hw_init(void)
{
    pthread_t t;
    pthread_create(&t, NULL, dma_thread, NULL);
    pthread_detach(t);
}

void cz_spi_part_cmd(u32 hz, const u8 *tx, size_t len)
{
    if (!in_next)
        mock_hw_error("cz_spi_part_cmd outside next()");
    record(0, hz, tx, len);
}

static int start_dma(const cz_spi_cfg_t *cfg, const cz_spi_part_t *part, cz_spi_next_fn next,
                     void (*done)(void *arg), void *arg)
{
    const size_t len = (size_t)part->row * part->rows;
    check_cfg(cfg);
    if (mock_dma_enosys)
        return -CZ_ENOSYS;
    if (mock_dma_inflight)
        mock_hw_error("DMA started while another DMA transfer is running");
    if (!done)
        mock_hw_error("driver uses blocking DMA (no completion callback)");
    u8 *snap = gather(part, 1);
    int idx = record(1, cfg->hz, NULL, len);
    mock_dma_inflight = 1;
    pthread_mutex_lock(&dma_mtx);
    dreq.pending = 1;
    dreq.part = *part;
    dreq.done = done;
    dreq.arg = arg;
    dreq.next = next;
    dreq.idx = idx;
    dreq.snap = snap;
    pthread_cond_signal(&dma_cv);
    pthread_mutex_unlock(&dma_mtx);
    return 0;
}

int cz_spi_write_dma_parts(const cz_spi_cfg_t *cfg, const cz_spi_part_t *first, size_t total,
                           cz_spi_next_fn next, void (*done)(void *arg), void *arg)
{
    if (total < (size_t)first->row * first->rows)
        mock_hw_error("%zu bytes in all are less than the first part", total);
    return start_dma(cfg, first, next, done, arg);
}

int cz_spi_write_dma(const cz_spi_cfg_t *cfg, const void *tx, size_t len, void (*done)(void *arg), void *arg)
{
    const cz_spi_part_t all = { tx, (u32)len, 1, 0 };
    return start_dma(cfg, &all, NULL, done, arg);
}

bool cz_spi_busy(void) { return mock_dma_inflight; }

u32 cz_spi_actual_hz(u32 hz) { (void)hz; return (u32)(mock_spi_mhz * 1e6); }

/* soc.h: stops an in-flight DMA, no done() callback, bus free afterwards. */
void cz_spi_abort(void)
{
    mock_spi_aborts++;
    if (hung.active) {
        mock_xfers[hung.idx].data = hung.snap;
        mock_xfers[hung.idx].len = hung.len / 3;   /* partially clocked out */
        mock_xfers[hung.idx].t_end_ms = mock_now_ms();
        hung.active = 0;
    }
    mock_dma_inflight = 0;
}

/* ---- GPIO ---------------------------------------------------------------------------- */
void cz_gpio_fsel(unsigned pin, unsigned fn) { if (pin == CZ_LCD_GPIO_DC) mock_dc_fsel = (int)fn; }
void cz_gpio_pull(unsigned pin, unsigned pull) { (void)pin; (void)pull; }
void cz_gpio_write(unsigned pin, bool v)
{
    if (pin != CZ_LCD_GPIO_DC)
        return;
    if (mock_dc_fsel != CZ_GPIO_OUT)
        mock_hw_error("DC written before GPIO25 was made an output");
    if (mock_dma_inflight && (int)v != dc_level)
        mock_hw_error("DC toggled while DMA data was on the wire");
    dc_level = v;
}
bool cz_gpio_read(unsigned pin) { return pin == CZ_LCD_GPIO_DC ? dc_level : false; }

/* ---- IO expander PWM (backlight) ------------------------------------------------------ */
int cz_ioe_pwm_set(int ch, int duty_permille)
{
    if (ch != CZ_LCD_BL_IOE_PWM)
        mock_hw_error("backlight PWM on channel %d", ch);
    if (duty_permille < 0 || duty_permille > 1000)
        mock_hw_error("PWM duty %d out of range", duty_permille);
    if (mock_npwm < (int)CZ_ARRAY_SIZE(mock_pwm))
        mock_pwm[mock_npwm++] = (pwm_ev_t){ mock_now_ms(), ch, duty_permille };
    cz_sleep_us(300);   /* an I2C write blocks (and lets other threads run) */
    return 0;
}
