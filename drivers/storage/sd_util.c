/* Shared helpers for the SD host drivers: polling waits that sleep, the DMA
 * engine glue (optional: drivers/soc), mailbox clock queries and GPIO pin
 * setup with a direct-MMIO fallback.  (owner: drivers/storage)            */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <cz/soc.h>
#include <string.h>
#include "sd_priv.h"

/* The soc driver is developed concurrently: reference it weakly so the SD
 * driver degrades to PIO / built-in fallbacks when it is missing.         */
#pragma weak cz_dma_channel_alloc
#pragma weak cz_dma_start
#pragma weak cz_dma_stop
#pragma weak cz_dma_active
#pragma weak cz_dma_wait
#pragma weak cz_dma_error
#pragma weak cz_mbox_property
#pragma weak cz_gpio_fsel
#pragma weak cz_gpio_pull
int cz_early_mbox_call(u32 *buf);          /* kernel/core/platform.c */
#pragma weak cz_early_mbox_call

/* ---------------------------------------------------------------- waiting */
sd_wstat_t sd_wstats[SDW_NSITES];
const char *const sd_wsite_names[SDW_NSITES] = { "cmd", "busy", "xfer", "pio", "ready" };

void sd_wstat_note(int site, u64 t0_us, bool slept)
{
    if (site < 0 || site >= SDW_NSITES)
        return;
    sd_wstat_t *s = &sd_wstats[site];
    s->waits++;
    if (slept)
        s->slept++;
    u64 el = cz_time_us() - t0_us;
    if (el > s->max_us)
        s->max_us = (u32)CZ_MIN(el, (u64)0xFFFFFFFFu);
}

bool sd_wait_at(int site, sd_cond_fn cond, void *arg, u32 timeout_us)
{
    u64 t0 = cz_time_us();
    bool slept = false, ok;
    for (;;) {
        if (cond(arg)) {
            ok = true;
            break;
        }
        u64 el = cz_time_us() - t0;
        if (el >= timeout_us) {
            ok = cond(arg);
            break;
        }
        if (el < 30)
            continue;                 /* typical command latency: spin     */
        if (cz_in_irq()) {
            cz_delay_us(10);
            continue;
        }
        slept = true;
        if (site >= 0)
            sd_wstats[site].sleeps++;
        if (el < 2000)
            cz_sleep_us(50);          /* data transfer in flight: WFI      */
        else
            cz_sleep_us(500);         /* card busy programming flash       */
    }
    sd_wstat_note(site, t0, slept);
    return ok;
}

bool sd_wait(sd_cond_fn cond, void *arg, u32 timeout_us)
{
    return sd_wait_at(-1, cond, arg, timeout_us);
}

bool sd_wait_irq(int site, sd_cond_fn cond, void *arg, u32 timeout_us, cz_waitq_t *wq, int slice_ms)
{
    u64 t0 = cz_time_us();
    sd_wstat_t *st = site >= 0 && site < SDW_NSITES ? &sd_wstats[site] : NULL;
    while (cz_time_us() - t0 < 30) {  /* typical latency: spin            */
        if (cond(arg)) {
            sd_wstat_note(site, t0, false);
            return true;
        }
    }
    bool ok = false;
    for (;;) {
        if (cond(arg)) {
            ok = true;
            break;
        }
        u64 now = cz_time_us(), el = now - t0;
        if (el >= timeout_us) {
            ok = cond(arg);
            break;
        }
        u32 left_ms = (u32)((timeout_us - el + 999) / 1000);
        int ms = (int)CZ_MIN(left_ms, (u32)(slice_ms > 0 ? slice_ms : 1));
        u64 dl = now + (u64)ms * 1000u;
        if (st)
            st->irq_waits++;
        if (cz_wait_event(wq, cond(arg), ms) == 0) {
            if (st && cz_time_us() < dl)
                st->irq_wakes++;      /* woken by the interrupt, not the timer */
            ok = true;
            break;
        }
    }
    sd_wstat_note(site, t0, true);
    return ok;
}

/* ---------------------------------------------------------------- DMA */
#define DMA_TI_INTEN      (1u << 0)
#define DMA_TI_WAIT_RESP  (1u << 3)
#define DMA_TI_DEST_INC   (1u << 4)
#define DMA_TI_DEST_DREQ  (1u << 6)
#define DMA_TI_SRC_INC    (1u << 8)
#define DMA_TI_SRC_DREQ   (1u << 10)
#define DMA_TI_PERMAP(x)  ((u32)(x) << 16)
#define DMA_NCB           (SD_MAX_BLOCKS * 512 / SD_DMA_CB_BYTES)
#define BOUNCE_BYTES      (SD_MAX_BLOCKS * 512)

static int dma_state;           /* 0 unknown, 1 ok, -1 unavailable/disabled */
static int dma_ch = -1;
static cz_dma_cb_t *dma_cbs;
static u8 *bounce;

bool sd_dma_available(void)
{
    if (dma_state)
        return dma_state > 0;
    dma_state = -1;
    if (!cz_dma_channel_alloc || !cz_dma_start || !cz_dma_active || !cz_dma_stop)
        return false;
    dma_cbs = cz_dma_alloc(sizeof(cz_dma_cb_t) * DMA_NCB, 64);
    if (!dma_cbs)
        return false;
    dma_ch = cz_dma_channel_alloc();
    if (dma_ch < 0) {
        cz_dma_free(dma_cbs);
        dma_cbs = NULL;
        return false;
    }
    dma_state = 1;
    CZ_LOGI("sd", "using DMA channel %d", dma_ch);
    return true;
}

void sd_dma_disable(void)
{
    if (dma_state > 0)
        CZ_LOGW("sd", "DMA disabled, falling back to PIO");
    dma_state = -1;
}

void sd_dma_restore(void)
{
    if (dma_state < 0 && dma_ch >= 0)
        dma_state = 1;
}

static bool dma_idle(void *arg) { (void)arg; return !cz_dma_active(dma_ch); }

/* One DMA channel, one control-block chain and one bounce buffer serve both
 * hosts (SDHOST for the card, SDHCI for the WiFi chip's SDIO).  A transfer
 * sleeps while it waits, so another thread could start its own on the same
 * channel and overwrite the chain under it: the lock keeps them apart.  (A
 * WiFi bring-up retry during a card read left the card's read waiting for
 * ever and the shell with it.) */
static cz_mutex_t dma_lock = CZ_MUTEX_INIT(dma_lock);

static int sd_dma_xfer_locked(int dreq, u32 fifo_bus, void *buf, size_t len, bool read,
                              u32 timeout_us);

int sd_dma_xfer(int dreq, u32 fifo_bus, void *buf, size_t len, bool read, u32 timeout_us)
{
    if (dma_state <= 0 || len == 0 || (len & 3) || len > BOUNCE_BYTES)
        return -CZ_ENOSYS;
    cz_mutex_lock(&dma_lock);
    const int r = sd_dma_xfer_locked(dreq, fifo_bus, buf, len, read, timeout_us);
    cz_mutex_unlock(&dma_lock);
    return r;
}

static int sd_dma_xfer_locked(int dreq, u32 fifo_bus, void *buf, size_t len, bool read,
                              u32 timeout_us)
{
    if (dma_state <= 0 || len == 0 || (len & 3) || len > BOUNCE_BYTES)
        return -CZ_ENOSYS;
    bool direct = ((uintptr_t)buf & 63) == 0 && (len & 63) == 0;
    u8 *dbuf = buf;
    if (!direct) {
        if (!bounce)
            bounce = cz_dma_alloc(BOUNCE_BYTES, 64);
        if (!bounce)
            return -CZ_ENOMEM;
        dbuf = bounce;
        if (!read)
            memcpy(bounce, buf, len);
    } else if (read) {
        cz_dcache_clean_invalidate(buf, len);
    } else {
        cz_dcache_clean(buf, len);
    }

    u32 ti = DMA_TI_PERMAP(dreq) | DMA_TI_WAIT_RESP |
             (read ? (DMA_TI_SRC_DREQ | DMA_TI_DEST_INC) : (DMA_TI_DEST_DREQ | DMA_TI_SRC_INC));
    int n = 0;
    for (size_t off = 0; off < len; off += SD_DMA_CB_BYTES, n++) {
        size_t chunk = CZ_MIN((size_t)SD_DMA_CB_BYTES, len - off);
        cz_dma_cb_t *cb = &dma_cbs[n];
        cb->ti = ti;
        cb->source_ad = read ? fifo_bus : CZ_PHYS_TO_BUS(dbuf + off);
        cb->dest_ad = read ? CZ_PHYS_TO_BUS(dbuf + off) : fifo_bus;
        cb->txfr_len = (u32)chunk;
        cb->stride = 0;
        cb->nextconbk = 0;
        cb->debug = 0;
        cb->reserved = 0;
        if (n > 0)
            dma_cbs[n - 1].nextconbk = CZ_PHYS_TO_BUS(cb);
    }
    /* With the soc driver's IRQ-driven wait the thread sleeps until the
     * completion interrupt of the last CB; otherwise poll (sleeping). */
    if (cz_dma_wait)
        dma_cbs[n - 1].ti |= DMA_TI_INTEN;
    CZ_DSB();
    cz_dma_start(dma_ch, &dma_cbs[0]);
    if (cz_dma_wait) {
        int r = cz_dma_wait(dma_ch, (int)((timeout_us + 999) / 1000));
        if (r) {
            cz_dma_stop(dma_ch);
            return r == -CZ_ETIMEDOUT ? r : -CZ_EIO;
        }
    } else if (!sd_wait(dma_idle, NULL, timeout_us)) {
        cz_dma_stop(dma_ch);
        return -CZ_ETIMEDOUT;
    } else if (cz_dma_error && cz_dma_error(dma_ch)) {
        cz_dma_stop(dma_ch);
        return -CZ_EIO;
    }
    CZ_DSB();
    if (read) {
        if (direct)
            cz_dcache_invalidate(buf, len);
        else
            memcpy(buf, bounce, len);
    }
    return 0;
}

/* ---------------------------------------------------------------- mailbox */
int sd_mbox_call(u32 tag, u32 *vals, int nvals)
{
    static u32 *mb;
    if (nvals > 8)
        return -CZ_EINVAL;
    if (!mb)
        mb = cz_dma_alloc(64, 16);
    if (!mb)
        return -CZ_ENOMEM;
    mb[0] = 64;
    mb[1] = 0;
    mb[2] = tag;
    mb[3] = (u32)nvals * 4;
    mb[4] = 0;
    for (int i = 0; i < nvals; i++)
        mb[5 + i] = vals[i];
    mb[5 + nvals] = 0;
    int r;
    if (cz_mbox_property)
        r = cz_mbox_property(mb);
    else if (cz_early_mbox_call)
        r = cz_early_mbox_call(mb);
    else
        r = -CZ_ENOSYS;
    if (r)
        return r < 0 ? r : -CZ_EIO;
    if (!(mb[4] & 0x80000000u))
        return -CZ_EIO;
    for (int i = 0; i < nvals; i++)
        vals[i] = mb[5 + i];
    return 0;
}

int sd_mbox_get_clock(u32 clk_id, u32 *hz)
{
    u32 v[2] = { clk_id, 0 };
    int r = sd_mbox_call(0x00030002, v, 2);   /* GET_CLOCK_RATE */
    if (r == 0 && v[1] == 0)
        r = -CZ_EIO;
    if (r == 0)
        *hz = v[1];
    return r;
}

/* ---------------------------------------------------------------- GPIO */
#define GPIO_BASE   (CZ_PERIPH_BASE + 0x200000)
#define GPPUD       (GPIO_BASE + 0x94)
#define GPPUDCLK0   (GPIO_BASE + 0x98)

void sd_gpio_fsel(unsigned pin, unsigned fn)
{
    if (cz_gpio_fsel) {
        cz_gpio_fsel(pin, fn);
        return;
    }
    uintptr_t reg = GPIO_BASE + 4 * (pin / 10);
    unsigned sh = (pin % 10) * 3;
    cz_irqflags_t f = cz_irq_save();
    mmio_mask32(reg, 7u << sh, (fn & 7u) << sh);
    cz_irq_restore(f);
}

void sd_gpio_pull(unsigned pin, unsigned pull)
{
    if (cz_gpio_pull) {
        cz_gpio_pull(pin, pull);
        return;
    }
    cz_irqflags_t f = cz_irq_save();
    mmio_write32(GPPUD, pull & 3);
    cz_delay_us(2);
    mmio_write32(GPPUDCLK0 + 4 * (pin / 32), 1u << (pin % 32));
    cz_delay_us(2);
    mmio_write32(GPPUD, 0);
    mmio_write32(GPPUDCLK0 + 4 * (pin / 32), 0);
    cz_irq_restore(f);
}

#ifdef CZ_MAP_DMA_PROBE
bool map_sd_dma_active(void)
{
    return dma_ch >= 0 && cz_dma_active && cz_dma_active(dma_ch);
}
#endif
