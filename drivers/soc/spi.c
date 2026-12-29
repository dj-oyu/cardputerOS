/* SPI0 master (0x3F204000): SCLK GPIO11, MOSI GPIO10, MISO GPIO9, CE0 GPIO8,
 * CE1 GPIO7 (ALT0) + CS2 = GPIO22 software chip select (the Linux overlay's
 * "gpio-forwarder" CS for spidev0.2).  SCLK = core clock / CDIV (even).
 *
 * Polled transfers: native CE0/CE1 (TA asserts them) or GPIO22 for cs 2.
 *
 * DMA writes (LCD frames), method:
 *   - TX DMA channel: memory -> SPI FIFO, paced by DREQ 6 (SPI TX).
 *   - RX DMA channel: SPI FIFO -> a dummy word (no increment), DREQ 7.  It is
 *     mandatory: the BCM2835 SPI stops clocking when its RX FIFO is full.
 *     Its completion interrupt (all bytes clocked out AND received) ends a
 *     chunk.  In DMA mode every FIFO access moves 32 bits = 4 bytes.
 *   - Transfer length via the DLEN register (16 bit) written by the CPU,
 *     CS = TA|DMAEN|ADCS (the Circle / Linux method, not the "DLEN in the
 *     first FIFO word" mode).  Frames larger than 65532 bytes are split into
 *     chunks; the next chunk is started from the RX completion IRQ.
 *   - The chip select is held by GPIO for the whole transfer (CE0/CE1 pins
 *     are switched from ALT0 to GPIO output low, native CS field = 2 which
 *     has no pin), so the panel sees one continuous CS-low burst across
 *     chunks.  The 0-3 byte tail (len % 4) is sent polled in the IRQ.
 *   - done() callbacks run in the "spi" kernel thread.                   */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include "soc_priv.h"

#define SPI_BASE      SOC_PERIPH(0x204000)
#define SPI_CS        (SPI_BASE + 0x00)
#define SPI_FIFO      (SPI_BASE + 0x04)
#define SPI_CLK       (SPI_BASE + 0x08)
#define SPI_DLEN      (SPI_BASE + 0x0C)
#define SPI_FIFO_BUS  ((u32)CZ_PERIPH_BUS(0x204004))

#define CS_CS(n)      ((u32)(n) & 3u)
#define CS_CPHA       (1u << 2)
#define CS_CPOL       (1u << 3)
#define CS_CLEAR_TX   (1u << 4)
#define CS_CLEAR_RX   (1u << 5)
#define CS_TA         (1u << 7)
#define CS_DMAEN      (1u << 8)
#define CS_ADCS       (1u << 11)
#define CS_DONE       (1u << 16)
#define CS_RXD        (1u << 17)
#define CS_TXD        (1u << 18)

#define DMA_CHUNK     65532u
#define NATIVE_NO_PIN 2u          /* SPI0 CS2 is not routed to any GPIO */
#define DONE_QLEN     8

typedef void (*done_fn)(void *arg);

static struct {
    bool          inited;
    volatile bool busy;
    cz_waitq_t    bus_wq;
    /* DMA resources */
    int           dma_state;      /* 0 untried, 1 ok, -1 unavailable */
    int           tx_ch, rx_ch;
    cz_dma_cb_t  *cb;             /* [0] = TX, [1] = RX (DMA pool) */
    u32          *rx_dummy;
    /* current DMA job */
    volatile bool job_active;
    volatile bool *done_flag;     /* blocking caller's completion flag */
    volatile int  *result_ptr;
    const u8     *ptr;
    size_t        left, tail;
    u32           row, pitch;     /* pitch != 0: rows of a rectangle (2D DMA) */
    u32           chunk, step, cs_base, cdiv;
    unsigned      cs_pin;
    bool          pin_was_alt;
    u64           deadline_us;
    done_fn       done;
    void         *done_arg;
    cz_spi_next_fn next;          /* a job in parts */
    cz_waitq_t    job_wq;
    /* async completions */
    struct { done_fn fn; void *arg; int res; } q[DONE_QLEN];
    volatile u32  qh, qt;
    volatile int  last_res;       /* result of the last finished DMA job */
    int           cb_res;         /* result of the job whose done() runs now */
    cz_sem_t      q_sem;
    cz_thread_t  *thread;
    /* statistics */
    u32 xfers, dma_xfers, dma_chunks, timeouts;
    u64 bytes;
} s = { .bus_wq = CZ_WAITQ_INIT(s.bus_wq), .job_wq = CZ_WAITQ_INIT(s.job_wq), .tx_ch = -1, .rx_ch = -1 };

static void spi_ensure_init(void)
{
    if (s.inited)
        return;
    cz_gpio_fsel(SOC_GPIO_SPI_SCLK, CZ_GPIO_ALT0);
    cz_gpio_fsel(SOC_GPIO_SPI_MOSI, CZ_GPIO_ALT0);
    cz_gpio_fsel(SOC_GPIO_SPI_MISO, CZ_GPIO_ALT0);
    cz_gpio_write(SOC_GPIO_SPI_CE0, 1);
    cz_gpio_write(SOC_GPIO_SPI_CE1, 1);
    cz_gpio_fsel(SOC_GPIO_SPI_CE0, CZ_GPIO_ALT0);
    cz_gpio_fsel(SOC_GPIO_SPI_CE1, CZ_GPIO_ALT0);
    cz_gpio_write(SOC_GPIO_SPI_CS2, 1);
    cz_gpio_fsel(SOC_GPIO_SPI_CS2, CZ_GPIO_OUT);
    soc_wr(SPI_CS, CS_CLEAR_RX | CS_CLEAR_TX);
    s.inited = true;
}

u32 cz_spi_actual_hz(u32 hz)
{
    u32 a;
    soc_spi_cdiv(cz_soc_core_clock(), hz, &a);
    return a;
}

static u32 mode_bits(const cz_spi_cfg_t *cfg)
{
    return ((cfg->mode & 1) ? CS_CPHA : 0) | ((cfg->mode & 2) ? CS_CPOL : 0);
}

/* ---- bus ownership ---------------------------------------------------------- */
static int bus_acquire(int timeout_ms)
{
    if (cz_wait_event(&s.bus_wq, !s.busy, timeout_ms) < 0)
        return -CZ_EBUSY;
    s.busy = true;
    return 0;
}

static void bus_release(void)    /* [IRQ-safe] */
{
    s.busy = false;
    cz_waitq_wake_all(&s.bus_wq);
}

bool cz_spi_busy(void) { return s.busy; }
#ifdef CZ_MAP_DMA_PROBE
/* Sample the actual TX channel, excluding setup and completion waits. */
bool map_spi_dma_active(void)
{
    return s.tx_ch >= 0 && cz_dma_active(s.tx_ch);
}
#endif

int cz_spi_wait_idle(int timeout_ms)
{
    return cz_wait_event(&s.bus_wq, !s.busy, timeout_ms);
}

/* ---- polled engine ---------------------------------------------------------- */
/* cs_base: mode bits + native CS field (TA clear).  Works in IRQ context
 * (bounded spin); in thread context it yields every ~2 ms. */
static int spi_polled(u32 cs_base, u32 cdiv, const u8 *tx, u8 *rx, size_t len)
{
    u32 core = cz_soc_core_clock();
    u64 div = cdiv ? cdiv : 65536;
    u64 t0 = cz_time_us(), last_yield = t0;
    u64 budget = (u64)len * 8 * div * 1000000u / core * 2 + 5000;
    bool can_yield = !cz_in_irq() && !soc_irqs_masked() && cz_thread_self();
    soc_wr(SPI_CS, cs_base | CS_CLEAR_RX | CS_CLEAR_TX);
    soc_wr(SPI_CS, cs_base | CS_TA);
    size_t ti = 0, ri = 0;
    int r = 0;
    u32 spins = 0;
    while (ri < len) {
        u32 cs = soc_rd(SPI_CS);
        while (ti < len && (cs & CS_TXD) && ti - ri < 64) {
            soc_wr(SPI_FIFO, tx ? tx[ti] : 0);
            ti++;
            cs = soc_rd(SPI_CS);
        }
        while (ri < len && (cs & CS_RXD)) {
            u8 v = (u8)soc_rd(SPI_FIFO);
            if (rx)
                rx[ri] = v;
            ri++;
            cs = soc_rd(SPI_CS);
        }
        if ((++spins & 63) == 0) {
            u64 now = cz_time_us();
            if (now - t0 > budget) {
                r = -CZ_ETIMEDOUT;
                break;
            }
            if (can_yield && now - last_yield > 2000) {
                cz_yield();
                last_yield = cz_time_us();
            }
        }
    }
    while (!r && !(soc_rd(SPI_CS) & CS_DONE)) {
        if (cz_time_us() - t0 > budget)
            r = -CZ_ETIMEDOUT;
    }
    soc_wr(SPI_CS, cs_base | CS_CLEAR_RX | CS_CLEAR_TX);     /* TA=0 */
    if (r < 0)
        s.timeouts++;
    return r;
}

static int check_cfg(const cz_spi_cfg_t *cfg)
{
    if (!cfg || cfg->cs > 2 || cfg->mode > 3)
        return -CZ_EINVAL;
    return 0;
}

int cz_spi_transfer(const cz_spi_cfg_t *cfg, const u8 *tx, u8 *rx, size_t len)
{
    int r = check_cfg(cfg);
    if (r)
        return r;
    if (!len)
        return 0;
    spi_ensure_init();
    /* IRQ / IRQs-masked (panic) context: only if the bus is free right now */
    if ((r = bus_acquire(cz_in_irq() || soc_irqs_masked() ? 0 : 2000)) < 0)
        return r;
    u32 cdiv = soc_spi_cdiv(cz_soc_core_clock(), cfg->hz, NULL);
    soc_wr(SPI_CLK, cdiv);
    u32 cs_base = mode_bits(cfg) | CS_CS(cfg->cs == 2 ? NATIVE_NO_PIN : cfg->cs);
    soc_wr(SPI_CS, cs_base);                  /* clock polarity settles before CS */
    if (cfg->cs == 2)
        cz_gpio_write(SOC_GPIO_SPI_CS2, 0);
    r = spi_polled(cs_base, cdiv, tx, rx, len);
    if (cfg->cs == 2)
        cz_gpio_write(SOC_GPIO_SPI_CS2, 1);
    s.xfers++;
    s.bytes += len;
    bus_release();
    return r;
}

/* ---- DMA engine ------------------------------------------------------------- */
static void done_thread(void *arg);
static void rx_dma_irq(int ch, void *arg);

static bool dma_ready(void)
{
    if (s.dma_state)
        return s.dma_state > 0;
    s.dma_state = -1;
    s.cb = cz_dma_alloc(2 * sizeof(cz_dma_cb_t), 32);
    s.rx_dummy = cz_dma_alloc(32, 32);
    if (!s.cb || !s.rx_dummy)
        return false;
    s.tx_ch = cz_dma_channel_alloc();
    s.rx_ch = cz_dma_channel_alloc();
    if (s.tx_ch < 0 || s.rx_ch < 0) {
        if (s.tx_ch >= 0)
            cz_dma_channel_free(s.tx_ch);
        if (s.rx_ch >= 0)
            cz_dma_channel_free(s.rx_ch);
        s.tx_ch = s.rx_ch = -1;
        CZ_LOGW("spi", "no DMA channels, using polled transfers");
        return false;
    }
    if (cz_dma_is_lite(s.tx_ch) && !cz_dma_is_lite(s.rx_ch)) {   /* 2D reads need a full one */
        int t = s.tx_ch;
        s.tx_ch = s.rx_ch;
        s.rx_ch = t;
    }
    cz_dma_set_callback(s.rx_ch, rx_dma_irq, NULL);
    cz_sem_init(&s.q_sem, 0);
    s.thread = cz_thread_create("spi", done_thread, NULL, 8 * 1024, CZ_PRIO_HIGH);
    if (!s.thread)
        return false;
    s.dma_state = 1;
    CZ_LOGD("spi", "DMA tx ch %d rx ch %d", s.tx_ch, s.rx_ch);
    return true;
}

static void start_chunk(void)    /* thread or IRQ context */
{
    u32 n = s.left > DMA_CHUNK ? DMA_CHUNK : (u32)s.left;
    s.step = n;
    if (s.pitch) {
        n -= n % s.row;                      /* whole rows */
        s.step = n / s.row * s.pitch;
    }
    s.chunk = n;
    cz_dma_cb_setup(&s.cb[0], CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_WAIT_RESP |
                    CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_TX),
                    CZ_PHYS_TO_BUS(s.ptr), SPI_FIFO_BUS, n, NULL);
    if (s.pitch) {
        s.cb[0].ti |= CZ_DMA_TI_TDMODE;
        s.cb[0].txfr_len = (n / s.row - 1) << 16 | s.row;
        s.cb[0].stride = (s.pitch - s.row) & 0xFFFFu;    /* added to the source after a row */
    }
    cz_dma_cb_setup(&s.cb[1], CZ_DMA_TI_SRC_DREQ | CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_INTEN |
                    CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_RX),
                    SPI_FIFO_BUS, CZ_PHYS_TO_BUS(s.rx_dummy), n, NULL);
    soc_wr(SPI_DLEN, n);
    soc_wr(SPI_CS, s.cs_base | CS_CLEAR_RX | CS_CLEAR_TX | CS_DMAEN | CS_ADCS | CS_TA);
    cz_dma_start(s.rx_ch, &s.cb[1]);
    cz_dma_start(s.tx_ch, &s.cb[0]);
    s.dma_chunks++;
}

static void cs_assert(void)
{
    cz_gpio_write(s.cs_pin, 1);
    if (s.pin_was_alt)
        cz_gpio_fsel(s.cs_pin, CZ_GPIO_OUT);
    cz_gpio_write(s.cs_pin, 0);
}

static void cs_release(void)
{
    cz_gpio_write(s.cs_pin, 1);
    if (s.pin_was_alt)
        cz_gpio_fsel(s.cs_pin, CZ_GPIO_ALT0);
}

static void finish_job(int res)  /* thread or IRQ context, IRQs masked */
{
    if (!s.job_active)
        return;
    soc_wr(SPI_CS, s.cs_base | CS_CLEAR_RX | CS_CLEAR_TX);
    if (res == 0 && s.tail)
        res = spi_polled(s.cs_base, s.cdiv, s.ptr, NULL, s.tail);
    cs_release();
    s.job_active = false;
    if (s.result_ptr) {
        *s.result_ptr = res;
        *s.done_flag = true;
        s.result_ptr = NULL;
        s.done_flag = NULL;
    }
    done_fn fn = s.done;
    void *arg = s.done_arg;
    s.done = NULL;
    s.next = NULL;
    s.last_res = res;
    bus_release();
    if (fn) {
        u32 h = s.qh;
        if (h - s.qt < DONE_QLEN) {
            s.q[h % DONE_QLEN].fn = fn;
            s.q[h % DONE_QLEN].arg = arg;
            s.q[h % DONE_QLEN].res = res;
            s.qh = h + 1;
        }
        cz_sem_post(&s.q_sem);
    }
    cz_waitq_wake_all(&s.job_wq);
}

static int set_part(const cz_spi_part_t *p)
{
    const size_t len = (size_t)p->row * p->rows;
    s.ptr = p->p;
    s.row = p->row;
    s.pitch = 0;
    if (p->rows > 1 && p->pitch != p->row) {
        if (!p->row || ((p->row | p->pitch | (uintptr_t)p->p) & 3) || p->pitch < p->row ||
            p->pitch - p->row > 0x7FFF || p->row > DMA_CHUNK)
            return -CZ_EINVAL;
        if (cz_dma_is_lite(s.tx_ch))
            return -CZ_ENOSYS;
        s.pitch = p->pitch;
    }
    s.left = len & ~(size_t)3;
    s.tail = len & 3;
    return 0;
}

/* The part is out: starts the next one.  1: started, 0: there is none, < 0: error.  IRQ context. */
static int next_part(void)
{
    while (s.next) {
        int r = s.tail ? spi_polled(s.cs_base, s.cdiv, s.ptr, NULL, s.tail) : 0;
        cz_spi_part_t part = { 0 };
        s.tail = 0;
        if (r < 0 || !s.next(s.done_arg, &part) || (r = set_part(&part)) < 0) {
            s.next = NULL;
            return r;
        }
        if (s.left) {
            start_chunk();
            return 1;
        }
    }
    return 0;
}

void cz_spi_part_cmd(u32 hz, const u8 *tx, size_t len)
{
    u32 cdiv = soc_spi_cdiv(cz_soc_core_clock(), hz, NULL);
    soc_wr(SPI_CLK, cdiv);
    spi_polled(s.cs_base, cdiv, tx, NULL, len);
    soc_wr(SPI_CLK, s.cdiv);
}

static void rx_dma_irq(int ch, void *arg)
{
    (void)arg;
    if (!s.job_active)
        return;
    if (cz_dma_error(ch) || cz_dma_error(s.tx_ch)) {
        cz_dma_stop(s.tx_ch);
        cz_dma_stop(ch);
        finish_job(-CZ_EIO);
        return;
    }
    soc_wr(SPI_CS, s.cs_base | CS_CLEAR_RX | CS_CLEAR_TX);   /* TA, DMAEN, ADCS off */
    s.ptr += s.step;
    s.left -= s.chunk;
    if (s.left) {
        start_chunk();
    } else {
        int r = next_part();
        if (r <= 0)
            finish_job(r);
    }
}

static void abort_job(int res)
{
    cz_irqflags_t f = cz_irq_save();
    if (s.job_active) {
        cz_dma_stop(s.tx_ch);
        cz_dma_stop(s.rx_ch);
        s.timeouts++;
        finish_job(res);
    }
    cz_irq_restore(f);
}

void cz_spi_abort(void)
{
    cz_irqflags_t f = cz_irq_save();
    if (s.job_active) {
        if (s.tx_ch >= 0)
            cz_dma_stop(s.tx_ch);
        if (s.rx_ch >= 0)
            cz_dma_stop(s.rx_ch);
        s.done = NULL;                    /* no callback */
        s.tail = 0;
        finish_job(-CZ_EIO);
    }
    if (s.inited) {
        soc_wr(SPI_CS, CS_CLEAR_RX | CS_CLEAR_TX);   /* TA=0, DMA off */
        cz_gpio_write(SOC_GPIO_SPI_CS2, 1);
        cz_gpio_write(SOC_GPIO_SPI_CE0, 1);
        cz_gpio_write(SOC_GPIO_SPI_CE1, 1);
        cz_gpio_fsel(SOC_GPIO_SPI_CE0, CZ_GPIO_ALT0);
        cz_gpio_fsel(SOC_GPIO_SPI_CE1, CZ_GPIO_ALT0);
    }
    bus_release();
    cz_irq_restore(f);
}

static void done_thread(void *arg)
{
    (void)arg;
    for (;;) {
        /* Sleep until the next completion; only an active async job needs a
         * watchdog deadline (no periodic wakeups while idle: battery). */
        int tmo = -1;
        if (s.job_active) {
            u64 now = cz_time_us();
            tmo = s.deadline_us > now ? (int)((s.deadline_us - now) / 1000) + 1 : 0;
        }
        if (cz_sem_wait(&s.q_sem, tmo) < 0) {
            /* watchdog for async jobs whose completion never came */
            if (s.job_active && cz_time_us() > s.deadline_us) {
                CZ_LOGW("spi", "DMA transfer timed out");
                abort_job(-CZ_ETIMEDOUT);
            }
            continue;
        }
        while (s.qt != s.qh) {
            cz_irqflags_t f = cz_irq_save();
            done_fn fn = s.q[s.qt % DONE_QLEN].fn;
            void *a = s.q[s.qt % DONE_QLEN].arg;
            s.cb_res = s.q[s.qt % DONE_QLEN].res;
            s.qt++;
            cz_irq_restore(f);
            if (fn)
                fn(a);
        }
    }
}

static int write_dma(const cz_spi_cfg_t *cfg, const cz_spi_part_t *part, size_t total,
                     cz_spi_next_fn next, void (*done)(void *arg), void *arg)
{
    int r = check_cfg(cfg);
    if (r)
        return r;
    const void *tx = part->p;
    const size_t len = (size_t)part->row * part->rows;
    if (!tx && len)
        return -CZ_EINVAL;
    if (cz_in_irq())
        return -CZ_EPERM;
    spi_ensure_init();
    if (next && (len < 4 || !dma_ready()))
        return -CZ_ENOSYS;
    if (len < 4 || !dma_ready()) {
        r = cz_spi_transfer(cfg, tx, NULL, len);
        if (done)
            done(arg);
        return r;
    }
    if (!next && soc_is_cacheable(tx))
        cz_dcache_clean(tx, len);
    if ((r = bus_acquire(2000)) < 0)
        return r;
    if ((r = set_part(part)) < 0) {
        bus_release();
        return r;
    }
    u32 core = cz_soc_core_clock();
    s.cdiv = soc_spi_cdiv(core, cfg->hz, NULL);
    soc_wr(SPI_CLK, s.cdiv);
    s.cs_base = mode_bits(cfg) | CS_CS(NATIVE_NO_PIN);
    s.cs_pin = cfg->cs == 0 ? SOC_GPIO_SPI_CE0 : cfg->cs == 1 ? SOC_GPIO_SPI_CE1 : SOC_GPIO_SPI_CS2;
    s.pin_was_alt = cfg->cs < 2;
    volatile bool job_done = false;
    volatile int job_result = 0;
    s.done = done;
    s.done_arg = arg;
    s.next = next;
    s.done_flag = done ? NULL : &job_done;
    s.result_ptr = done ? NULL : &job_result;
    u64 div = s.cdiv ? s.cdiv : 65536;
    u32 budget_ms = (u32)((u64)total * 8 * div * 1000 / core) * 2 + 200;
    s.deadline_us = cz_time_us() + (u64)budget_ms * 1000;
    s.dma_xfers++;
    s.bytes += total;

    soc_wr(SPI_CS, s.cs_base | CS_CLEAR_RX | CS_CLEAR_TX);   /* CPOL settles */
    cz_irqflags_t f = cz_irq_save();
    cs_assert();
    s.job_active = true;
    start_chunk();
    cz_irq_restore(f);

    if (done) {
        cz_sem_post(&s.q_sem);       /* let the done thread arm the watchdog */
        return 0;
    }
    r = cz_wait_event(&s.job_wq, job_done, (int)budget_ms);
    if (r < 0) {
        abort_job(-CZ_ETIMEDOUT);
        CZ_LOGW("spi", "DMA transfer of %u bytes timed out", (unsigned)len);
    }
    return job_result;
}

int cz_spi_write_dma(const cz_spi_cfg_t *cfg, const void *tx, size_t len,
                     void (*done)(void *arg), void *arg)
{
    if (len > 0xFFFFFFFFu)
        return -CZ_EINVAL;
    const cz_spi_part_t all = { tx, (u32)len, 1, 0 };
    return write_dma(cfg, &all, len, NULL, done, arg);
}

int cz_spi_write_dma_parts(const cz_spi_cfg_t *cfg, const cz_spi_part_t *first, size_t total,
                           cz_spi_next_fn next, void (*done)(void *arg), void *arg)
{
    return first && next ? write_dma(cfg, first, total, next, done, arg) : -CZ_EINVAL;
}

/* ---- lending the bus to a DMA chain ---------------------------------------- */
static u32 lease_cs_base;

int cz_spi_lease(const cz_spi_cfg_t *cfg, u32 cmd_hz, cz_spi_lease_t *out)
{
    int r = check_cfg(cfg);
    if (r)
        return r;
    if (!out || cz_in_irq())
        return -CZ_EINVAL;
    spi_ensure_init();
    if ((r = bus_acquire(2000)) < 0)
        return r;
    const u32 core = cz_soc_core_clock();
    out->cdiv_data = soc_spi_cdiv(core, cfg->hz, NULL);
    out->cdiv_cmd = soc_spi_cdiv(core, cmd_hz ? cmd_hz : cfg->hz, NULL);
    out->cs_base = lease_cs_base = mode_bits(cfg) | CS_CS(NATIVE_NO_PIN);
    s.cs_pin = cfg->cs == 0 ? SOC_GPIO_SPI_CE0 : cfg->cs == 1 ? SOC_GPIO_SPI_CE1 : SOC_GPIO_SPI_CS2;
    s.pin_was_alt = cfg->cs < 2;
    soc_wr(SPI_CLK, out->cdiv_data);
    soc_wr(SPI_CS, lease_cs_base | CS_CLEAR_RX | CS_CLEAR_TX);
    cz_irqflags_t f = cz_irq_save();
    cs_assert();
    cz_irq_restore(f);
    return 0;
}

void cz_spi_lease_end(void)
{
    soc_wr(SPI_CS, lease_cs_base | CS_CLEAR_RX | CS_CLEAR_TX);
    cz_irqflags_t f = cz_irq_save();
    cs_release();
    cz_irq_restore(f);
    bus_release();
}

int cz_spi_last_dma_result(void)
{
    /* inside a done() callback: that job's result (the queue may already
     * hold later completions); elsewhere: the most recently finished job */
    if (s.thread && cz_thread_self() == s.thread && !cz_in_irq())
        return s.cb_res;
    return s.last_res;
}

void soc_spi_stats(u32 *xfers, u32 *dma_xfers, u32 *chunks, u32 *timeouts, u64 *bytes)
{
    *xfers = s.xfers;
    *dma_xfers = s.dma_xfers;
    *chunks = s.dma_chunks;
    *timeouts = s.timeouts;
    *bytes = s.bytes;
}
