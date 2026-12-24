/* BCM2835 PCM/I2S block (0x3F203000) as I2S bit/frame clock master with a
 * looped TX DMA chain (hardware only).
 *
 * Format: I2S, 2 x 16-bit channels in fs = 32 or 64 bit clocks per frame
 * (32 fs by default, like the vendor Linux stack for S16_LE), frame-packed
 * FIFO mode (one 32-bit FIFO word = one S16LE stereo frame: low half ->
 * channel 1 = left).  Same MODE/TXC values as Linux bcm2835-i2s for I2S NB_NF:
 * CLKI + FSI, FLEN = fs-1, FSLEN = fs/2, CH1POS = 1, CH2POS = fs/2 + 1 (at
 * 32 fs the right channel's LSB falls on bit 0 of the next frame, as on Linux).
 * Bit clock: cz_clk_set(CZ_CM_PCM, fs * rate): PLLD (500 MHz) with a MASH-1
 *            fractional divider, e.g. 32 * 48000 = 1.536 MHz (div 325.52).
 *            It is also the codec's MCLK (ES8389 MASTER_CLK = SCLK).
 * DMA:   PCM_PERIODS control blocks in a ring, each with INTEN.  The DMA
 *        completion callback (IRQ context, cz_dma_set_callback) zeroes the
 *        period that just finished (so an underrun plays silence, never stale
 *        audio) and wakes the writer: the CPU sleeps between periods.
 *        DREQ 2 (PCM TX) paces the transfer.
 * Ring bookkeeping (absolute period numbers):
 *   play_cnt = periods completed; the DMA plays period play_cnt.
 *   wr_cnt   = period the writer fills (at wr_off frames); always > play_cnt
 *              and < play_cnt + PCM_PERIODS.  If the DMA catches up the writer
 *              restarts at play_cnt + 1 (underrun -> silence played).       */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/mem.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <string.h>
#include "bcm_pcm.h"
#include "audio_priv.h"

/* ---- PCM registers ---------------------------------------------------------- */
#define PCM_BASE        (CZ_PERIPH_BASE + 0x203000)
#define PCM_CS          (PCM_BASE + 0x00)
#define PCM_FIFO_OFF    0x203004
#define PCM_MODE        (PCM_BASE + 0x08)
#define PCM_RXC         (PCM_BASE + 0x0C)
#define PCM_TXC         (PCM_BASE + 0x10)
#define PCM_DREQ        (PCM_BASE + 0x14)
#define PCM_INTEN       (PCM_BASE + 0x18)
#define PCM_INTSTC      (PCM_BASE + 0x1C)

#define CS_EN           (1u << 0)
#define CS_RXON         (1u << 1)
#define CS_TXON         (1u << 2)
#define CS_TXCLR        (1u << 3)
#define CS_RXCLR        (1u << 4)
#define CS_TXTHR(x)     ((u32)(x) << 5)
#define CS_RXTHR(x)     ((u32)(x) << 7)
#define CS_DMAEN        (1u << 9)
#define CS_TXERR        (1u << 15)
#define CS_RXERR        (1u << 16)
#define CS_TXE          (1u << 21)
#define CS_SYNC         (1u << 24)
#define CS_STBY         (1u << 25)

#define MODE_FSLEN(x)   ((u32)(x) << 0)
#define MODE_FLEN(x)    ((u32)(x) << 10)
#define MODE_FSI        (1u << 20)
#define MODE_FSM        (1u << 21)
#define MODE_CLKI       (1u << 22)
#define MODE_CLKM       (1u << 23)
#define MODE_FTXP       (1u << 24)
#define MODE_FRXP       (1u << 25)

#define CH_WID(bits)    ((u32)(((bits) - 8) & 0xF))
#define CH_WEX          (1u << 15)
#define CH_EN           (1u << 14)
#define CH_POS(x)       ((u32)(x) << 4)
#define XC_CH1(v)       ((u32)(v) << 16)
#define XC_CH2(v)       ((u32)(v))

#define DREQ_RX(x)       ((u32)(x) << 0)
#define DREQ_TX(x)       ((u32)(x) << 8)
#define DREQ_RX_PANIC(x) ((u32)(x) << 16)
#define DREQ_TX_PANIC(x) ((u32)(x) << 24)

/* DMA channel: remaining length of the current CB (read only, for queued()) */
#define DMA_TXFR_LEN(ch) (CZ_PERIPH_BASE + 0x7000 + (uintptr_t)(ch) * 0x100 + 0x14)

#define PERIOD_BYTES    (PCM_PERIOD_FRAMES * 4)

static struct {
    int  dma_ch;
    bool use_irq;
    cz_dma_cb_t *cb;
    u32  cb_bus[PCM_PERIODS];
    u32 *buf;                      /* PCM_PERIODS * PCM_PERIOD_FRAMES words  */
    volatile u32 play_cnt;
    volatile u32 last_idx;         /* CB the DMA was in at the last service  */
    volatile u32 wr_cnt;
    u32  wr_off;
    u32  data_end;                 /* period after the last one holding data */
    volatile bool running;
    volatile bool streaming, starving;
    volatile u32 underruns;
    u32  rate, fs;
    cz_waitq_t wq;
    cz_timer_t poll;
} pcm = { .dma_ch = -1 };

static struct {
    int  dma_ch;
    cz_dma_cb_t *cb;
    u32  cb_bus[PCM_RX_PERIODS];
    u32 *buf;
    volatile u32 quiet;            /* samples before this one read as silence */
    bool want;                     /* between pcm_rx_start and pcm_rx_stop    */
    volatile bool running;
    volatile u32 done;             /* periods completed                       */
    volatile u32 last_idx;
    u32  rd;                       /* frames read                             */
    u32  overruns;
    cz_waitq_t wq;
} rx = { .dma_ch = -1 };

static void rx_run(void);
static void rx_halt(void);


/* ---- clock ---------------------------------------------------------------------- */
static int clk_start(u32 hz)
{
    u32 actual = 0;
    int r = cz_clk_set(CZ_CM_PCM, hz, &actual);
    if (r < 0) {
        CZ_LOGE(AUDIO_TAG, "pcm clock %u Hz: %d", (unsigned)hz, r);
        return r;
    }
    CZ_LOGD(AUDIO_TAG, "pcm bit clock %u Hz (actual %u)", (unsigned)hz, (unsigned)actual);
    return 0;
}

/* ---- PCM block helpers -------------------------------------------------------------- */
static void pcm_sync_wait(void)
{
    /* SYNC reads back the written value after 2 PCM clocks */
    u32 cs = mmio_read32(PCM_CS);
    u32 s = cs & CS_SYNC;
    mmio_write32(PCM_CS, (cs & ~(CS_SYNC | CS_TXERR | CS_RXERR | CS_TXCLR | CS_RXCLR)) | (s ^ CS_SYNC));
    for (int i = 0; i < 1000; i++) {
        if ((mmio_read32(PCM_CS) & CS_SYNC) != s)
            return;
        cz_delay_us(1);
    }
    CZ_LOGW(AUDIO_TAG, "pcm SYNC timeout");
}

/* ---- ring service: IRQs masked ----------------------------------------------------- */
static void pcm_service(void)
{
    if (!pcm.running)
        return;
    u32 cur = cz_dma_current_cb(pcm.dma_ch);
    u32 idx = PCM_PERIODS;
    for (u32 k = 0; k < PCM_PERIODS; k++)
        if (pcm.cb_bus[k] == cur)
            idx = k;
    if (idx == PCM_PERIODS)
        return;
    bool moved = false;
    while (pcm.last_idx != idx) {
        memset(pcm.buf + (size_t)pcm.last_idx * PCM_PERIOD_FRAMES, 0, PERIOD_BYTES);
        pcm.last_idx = (pcm.last_idx + 1) % PCM_PERIODS;
        pcm.play_cnt++;
        moved = true;
        if (pcm.streaming && (i32)(pcm.wr_cnt - pcm.play_cnt) <= 0 && !pcm.starving) {
            pcm.starving = true;
            pcm.underruns++;
        }
    }
    if (moved)
        cz_waitq_wake_all(&pcm.wq);
}

/* DMA completion callback: IRQ context, INT already acknowledged */
static void pcm_dma_done(int ch, void *arg)
{
    pcm_service();
}

static void pcm_poll_cb(cz_timer_t *t, void *arg)
{
    cz_irqflags_t f = cz_irq_save();
    pcm_service();
    cz_irq_restore(f);
}

/* ---- API ---------------------------------------------------------------------------- */
int pcm_init(void)
{
    if (pcm.buf)
        return 0;
    cz_waitq_init(&pcm.wq);
    int ch = cz_dma_channel_alloc();
    if (ch < 0) {
        CZ_LOGE(AUDIO_TAG, "pcm: no DMA channel (%d)", ch);
        return -CZ_EBUSY;
    }
    pcm.dma_ch = ch;
    pcm.cb = cz_dma_alloc(sizeof(cz_dma_cb_t) * PCM_PERIODS, 64);
    pcm.buf = cz_dma_alloc(PERIOD_BYTES * PCM_PERIODS, 64);
    if (!pcm.cb || !pcm.buf) {
        CZ_LOGE(AUDIO_TAG, "pcm: out of DMA memory");
        return -CZ_ENOMEM;
    }
    for (int k = 0; k < PCM_PERIODS; k++) {
        cz_dma_cb_t *cb = &pcm.cb[k];
        cz_dma_cb_setup(cb, CZ_DMA_TI_INTEN | CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_DEST_DREQ |
                            CZ_DMA_TI_SRC_INC | CZ_DMA_TI_PERMAP(CZ_DREQ_PCM_TX) |
                            CZ_DMA_TI_NO_WIDE_BURSTS,
                        CZ_PHYS_TO_BUS(pcm.buf + (size_t)k * PCM_PERIOD_FRAMES),
                        (u32)CZ_PERIPH_BUS(PCM_FIFO_OFF), PERIOD_BYTES,
                        &pcm.cb[(k + 1) % PCM_PERIODS]);   /* looped */
        pcm.cb_bus[k] = CZ_PHYS_TO_BUS(cb);
    }
    pcm.use_irq = cz_dma_set_callback(ch, pcm_dma_done, NULL) == 0;
    CZ_LOGI(AUDIO_TAG, "pcm: DMA channel %d, %s, %d x %d frames", ch,
            pcm.use_irq ? "irq" : "polled", PCM_PERIODS, PCM_PERIOD_FRAMES);
    return 0;
}

int pcm_start(u32 rate, u32 fs)
{
    if (!pcm.buf)
        return -CZ_ENODEV;
    if (fs != 32 && fs != 64)
        return -CZ_EINVAL;
    if (pcm.running)
        pcm_stop();
    for (unsigned p = CZ_GPIO_PCM_CLK; p <= CZ_GPIO_PCM_DOUT; p++)
        cz_gpio_fsel(p, CZ_GPIO_ALT0);
    memset(pcm.buf, 0, PERIOD_BYTES * PCM_PERIODS);
    pcm.play_cnt = 0;
    pcm.last_idx = 0;
    pcm.wr_cnt = 1;
    pcm.wr_off = 0;
    pcm.data_end = 0;
    pcm.starving = false;
    pcm.rate = rate;

    pcm.fs = fs;

    mmio_write32(PCM_CS, 0);
    int r = clk_start(rate * fs);
    if (r < 0)
        return r;
    mmio_write32(PCM_CS, CS_EN);
    mmio_write32(PCM_CS, CS_EN | CS_STBY);         /* RAM out of standby: >= 4 PCM clocks */
    cz_delay_us(50);
    const u32 fl = fs, half = fl / 2;
    /* master (CLKM/FSM = 0), I2S: data on falling, sampled on rising edge (CLKI),
     * frame starts with FS falling (FSI), 1 bit delay, packed 2x16 */
    mmio_write32(PCM_MODE, MODE_FLEN(fl - 1) | MODE_FSLEN(half) | MODE_CLKI | MODE_FSI |
                           MODE_FTXP | MODE_FRXP);
    u32 chf = CH_EN | CH_WID(16);
    mmio_write32(PCM_TXC, XC_CH1(chf | CH_POS(1)) | XC_CH2(chf | CH_POS(half + 1)));
    mmio_write32(PCM_RXC, XC_CH1(chf | CH_POS(1)) | XC_CH2(chf | CH_POS(half + 1)));   /* idle until RXON */
    mmio_write32(PCM_DREQ, DREQ_TX(0x30) | DREQ_TX_PANIC(0x10) | DREQ_RX(0x20) | DREQ_RX_PANIC(0x30));
    mmio_write32(PCM_INTEN, 0);
    mmio_write32(PCM_INTSTC, 0xF);
    const u32 cs = CS_EN | CS_STBY | CS_TXTHR(1) | CS_RXTHR(1);
    mmio_write32(PCM_CS, cs | CS_TXCLR | CS_RXCLR);
    pcm_sync_wait();
    mmio_write32(PCM_CS, cs | CS_DMAEN);

    pcm.running = true;
    cz_dma_start(pcm.dma_ch, &pcm.cb[0]);
    for (int i = 0; i < 1000 && (mmio_read32(PCM_CS) & CS_TXE); i++)
        cz_delay_us(1);                            /* let the DMA prefill the FIFO */
    if (mmio_read32(PCM_CS) & CS_TXE)              /* bring-up hint: DREQ/DMA path dead */
        CZ_LOGW(AUDIO_TAG, "pcm: DMA did not fill the TX FIFO (cs 0x%08x, dma cb 0x%08x)",
                (unsigned)mmio_read32(PCM_CS), (unsigned)cz_dma_current_cb(pcm.dma_ch));
    mmio_write32(PCM_CS, cs | CS_DMAEN | CS_TXON);
    if (!pcm.use_irq) {
        u32 period_ms = PCM_PERIOD_FRAMES * 1000 / rate;
        cz_timer_start(&pcm.poll, period_ms / 2, CZ_MAX(period_ms / 2, 1u), pcm_poll_cb, NULL);
    }
    CZ_LOGD(AUDIO_TAG, "pcm started %u Hz (%u fs)", (unsigned)rate, (unsigned)fl);
    if (rx.want)
        rx_run();
    return 0;
}

void pcm_stop(void)
{
    if (!pcm.running)
        return;
    if (!pcm.use_irq)
        cz_timer_stop(&pcm.poll);
    cz_irqflags_t f = cz_irq_save();
    pcm.running = false;
    cz_irq_restore(f);
    rx_halt();
    u32 cs = mmio_read32(PCM_CS);
    mmio_write32(PCM_CS, cs & ~(CS_TXON | CS_RXON | CS_DMAEN | CS_SYNC | CS_TXERR | CS_RXERR));
    cz_dma_stop(pcm.dma_ch);
    mmio_write32(PCM_CS, CS_EN | CS_STBY | CS_TXCLR | CS_RXCLR);
    pcm_sync_wait();
    mmio_write32(PCM_CS, 0);                       /* block off, RAM standby */
    cz_clk_stop(CZ_CM_PCM);
    cz_waitq_wake_all(&pcm.wq);
    CZ_LOGD(AUDIO_TAG, "pcm stopped");
}

/* ---- capture ------------------------------------------------------------------------- */
static void rx_service(void)                       /* IRQs masked */
{
    if (!rx.running)
        return;
    u32 cur = cz_dma_current_cb(rx.dma_ch), idx = PCM_RX_PERIODS;
    for (u32 k = 0; k < PCM_RX_PERIODS; k++)
        if (rx.cb_bus[k] == cur)
            idx = k;
    if (idx == PCM_RX_PERIODS || idx == rx.last_idx)
        return;
    rx.done += (idx + PCM_RX_PERIODS - rx.last_idx) % PCM_RX_PERIODS;
    rx.last_idx = idx;
    cz_waitq_wake_all(&rx.wq);
}

static void rx_dma_done(int ch, void *arg) { rx_service(); }

static int rx_init(void)
{
    if (rx.buf)
        return 0;
    int ch = cz_dma_channel_alloc();
    if (ch < 0)
        return -CZ_EBUSY;
    rx.cb = cz_dma_alloc(sizeof(cz_dma_cb_t) * PCM_RX_PERIODS, 64);
    u32 *buf = cz_dma_alloc(PCM_RX_PERIODS * PCM_RX_PERIOD_FRAMES * 4, 64);
    if (!rx.cb || !buf || cz_dma_set_callback(ch, rx_dma_done, NULL) < 0) {
        cz_dma_free(rx.cb);
        cz_dma_free(buf);
        cz_dma_channel_free(ch);
        return -CZ_ENOMEM;
    }
    cz_waitq_init(&rx.wq);
    rx.dma_ch = ch;
    for (int k = 0; k < PCM_RX_PERIODS; k++) {
        cz_dma_cb_t *cb = &rx.cb[k];
        cz_dma_cb_setup(cb, CZ_DMA_TI_INTEN | CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_SRC_DREQ | CZ_DMA_TI_DEST_INC |
                            CZ_DMA_TI_PERMAP(CZ_DREQ_PCM_RX) | CZ_DMA_TI_NO_WIDE_BURSTS,
                        (u32)CZ_PERIPH_BUS(PCM_FIFO_OFF), CZ_PHYS_TO_BUS(buf + (size_t)k * PCM_RX_PERIOD_FRAMES),
                        PCM_RX_PERIOD_FRAMES * 4, &rx.cb[(k + 1) % PCM_RX_PERIODS]);
        rx.cb_bus[k] = CZ_PHYS_TO_BUS(cb);
    }
    rx.buf = buf;
    CZ_LOGI(AUDIO_TAG, "pcm: capture on DMA channel %d", ch);
    return 0;
}

/* the block runs: empty the RX FIFO, arm the ring, switch the receiver on */
static void rx_run(void)
{
    rx.done = rx.last_idx = rx.rd = 0;
    u32 keep = CS_SYNC | CS_TXERR | CS_RXERR | CS_TXCLR;
    mmio_write32(PCM_CS, (mmio_read32(PCM_CS) & ~keep) | CS_RXCLR);
    pcm_sync_wait();
    rx.running = true;
    cz_dma_start(rx.dma_ch, &rx.cb[0]);
    mmio_write32(PCM_CS, (mmio_read32(PCM_CS) & ~(keep | CS_RXCLR)) | CS_RXERR | CS_RXON);
}

static void rx_halt(void)
{
    if (!rx.running)
        return;
    cz_irqflags_t f = cz_irq_save();
    rx.running = false;
    cz_irq_restore(f);
    mmio_write32(PCM_CS, mmio_read32(PCM_CS) & ~(CS_RXON | CS_SYNC | CS_TXERR | CS_RXERR | CS_TXCLR | CS_RXCLR));
    cz_dma_stop(rx.dma_ch);
}

int pcm_rx_start(void)
{
    int r = rx_init();
    if (r < 0)
        return r;
    rx.want = true;
    rx.overruns = 0;
    rx.quiet = 0;
    if (pcm.running && !rx.running)
        rx_run();
    return 0;
}

void pcm_rx_stop(void)
{
    rx.want = false;
    rx_halt();
    if (rx.buf)
        cz_waitq_wake_all(&rx.wq);
}

/* The codec restarts under a running capture: silence instead of its
 * transients, until 3 periods (64 ms at 48 kHz) after the end. */
void pcm_rx_quiet(bool on)
{
    rx.quiet = on ? UINT32_MAX : (rx.done + 3) * PCM_RX_PERIOD_FRAMES;
}

u32 pcm_rx_overruns(void) { return rx.overruns; }

int pcm_rx_read(i16 *left, size_t n, int timeout_ms)
{
    if (!rx.buf || !rx.want)
        return -CZ_EINVAL;
    cz_irqflags_t f = cz_irq_save();
    u64 end = cz_time_ms() + (u64)CZ_MAX(timeout_ms, 0);
    while (rx.want && rx.done * PCM_RX_PERIOD_FRAMES == rx.rd) {
        u64 now = cz_time_ms();
        if (timeout_ms >= 0 && now >= end) {
            cz_irq_restore(f);
            return 0;
        }
        cz_waitq_wait(&rx.wq, timeout_ms < 0 ? -1 : (int)(end - now));
    }
    u32 done = rx.done;
    cz_irq_restore(f);
    if (!rx.want)
        return -CZ_EIO;
    u32 avail = done * PCM_RX_PERIOD_FRAMES - rx.rd;
    if (avail > (PCM_RX_PERIODS - 1) * PCM_RX_PERIOD_FRAMES) {      /* the DMA came round: skip to the newest half */
        rx.overruns++;
        rx.rd = (done - PCM_RX_PERIODS / 2) * PCM_RX_PERIOD_FRAMES;
        avail = PCM_RX_PERIODS / 2 * PCM_RX_PERIOD_FRAMES;
    }
    u32 off = rx.rd % (PCM_RX_PERIODS * PCM_RX_PERIOD_FRAMES);
    size_t k = CZ_MIN(n, (size_t)CZ_MIN(avail, PCM_RX_PERIODS * PCM_RX_PERIOD_FRAMES - off));
    for (size_t i = 0; i < k; i++)
        left[i] = rx.rd + (u32)i < rx.quiet ? 0 : (i16)rx.buf[off + i];
    rx.rd += (u32)k;
    return (int)k;
}

void pcm_get_regs(pcm_regs_t *r)
{
    r->cs = mmio_read32(PCM_CS);
    r->mode = mmio_read32(PCM_MODE);
    r->txc = mmio_read32(PCM_TXC);
    r->dreq = mmio_read32(PCM_DREQ);
    r->clk_hz = cz_clk_get(CZ_CM_PCM);
    r->fs = pcm.running ? pcm.fs : 0;
    r->dma_ch = pcm.dma_ch;
    r->irq = pcm.use_irq;
}

bool pcm_running(void) { return pcm.running; }
u32  pcm_rate(void) { return pcm.rate; }
u32  pcm_underruns(void) { return pcm.underruns; }

void pcm_set_streaming(bool on)
{
    pcm.streaming = on;
    pcm.starving = false;
}

static inline void put_frames(u32 *dst, const i16 *src, size_t n, bool downmix)
{
    if (!downmix) {
        memcpy(dst, src, n * 4);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        u16 m = (u16)(i16)(((i32)src[2 * i] + src[2 * i + 1]) >> 1);
        dst[i] = (u32)m | ((u32)m << 16);
    }
}

int pcm_write(const i16 *frames, size_t n, bool downmix)
{
    size_t done = 0;
    while (done < n) {
        cz_irqflags_t f = cz_irq_save();
        if (!pcm.use_irq)
            pcm_service();
        while (pcm.running && (i32)(pcm.wr_cnt - pcm.play_cnt) >= PCM_PERIODS) {
            /* all periods queued: sleep until the DMA IRQ frees one */
            if (cz_waitq_wait(&pcm.wq, 500) < 0 && (i32)(pcm.wr_cnt - pcm.play_cnt) >= PCM_PERIODS) {
                cz_irq_restore(f);
                CZ_LOGE(AUDIO_TAG, "pcm: DMA stalled");
                return done ? (int)done : -CZ_ETIMEDOUT;
            }
        }
        if (!pcm.running) {
            cz_irq_restore(f);
            return done ? (int)done : -CZ_EIO;
        }
        if ((i32)(pcm.wr_cnt - pcm.play_cnt) <= 0) {  /* DMA overtook us */
            pcm.wr_cnt = pcm.play_cnt + 1;
            pcm.wr_off = 0;
        }
        pcm.starving = false;
        u32 cnt = pcm.wr_cnt, off = pcm.wr_off;
        cz_irq_restore(f);

        size_t k = CZ_MIN(n - done, (size_t)(PCM_PERIOD_FRAMES - off));
        u32 *dst = pcm.buf + (size_t)(cnt % PCM_PERIODS) * PCM_PERIOD_FRAMES + off;
        put_frames(dst, frames + done * 2, k, downmix);

        f = cz_irq_save();
        if (pcm.wr_cnt == cnt) {                   /* not resynced meanwhile */
            pcm.data_end = cnt + 1;
            pcm.wr_off += (u32)k;
            if (pcm.wr_off == PCM_PERIOD_FRAMES) {
                pcm.wr_cnt++;
                pcm.wr_off = 0;
            }
        }
        cz_irq_restore(f);
        done += k;
    }
    return (int)n;
}

/* Drop the queue (IRQs masked for < 0.5 ms: copy + clear of at most the
 * whole ring in non-cacheable memory).  The playing period is cut just ahead
 * of the DMA read position; new writes start at the next period boundary. */
#define PCM_FLUSH_MARGIN 32       /* frames: DMA burst in flight + read latency */
size_t pcm_flush(i16 *save, size_t cap)
{
    if (!pcm.running)
        return 0;
    size_t saved = 0;
    cz_irqflags_t f = cz_irq_save();
    if (!pcm.use_irq)
        pcm_service();
    u32 play = pcm.play_cnt;
    u32 rem = CZ_MIN(mmio_read32(DMA_TXFR_LEN(pcm.dma_ch)) / 4, (u32)PCM_PERIOD_FRAMES);
    u32 cut = CZ_MIN((u32)PCM_PERIOD_FRAMES - rem + PCM_FLUSH_MARGIN, (u32)PCM_PERIOD_FRAMES);
    u32 *cur = pcm.buf + (size_t)(play % PCM_PERIODS) * PCM_PERIOD_FRAMES;
    bool cur_data = (i32)(pcm.data_end - play) > 0;
    if (save && cur_data) {
        size_t k = CZ_MIN((size_t)(PCM_PERIOD_FRAMES - cut), cap - saved);
        memcpy(save + saved * 2, cur + cut, k * 4);
        saved += k;
    }
    memset(cur + cut, 0, (size_t)(PCM_PERIOD_FRAMES - cut) * 4);
    for (u32 p = play + 1; (i32)(pcm.wr_cnt - p) >= 0; p++) {
        u32 *b = pcm.buf + (size_t)(p % PCM_PERIODS) * PCM_PERIOD_FRAMES;
        size_t n = p == pcm.wr_cnt ? pcm.wr_off : PCM_PERIOD_FRAMES;
        if (save && n) {
            size_t k = CZ_MIN(n, cap - saved);
            memcpy(save + saved * 2, b, k * 4);
            saved += k;
        }
        memset(b, 0, PERIOD_BYTES);
    }
    pcm.wr_cnt = play + 1;
    pcm.wr_off = 0;
    pcm.data_end = cur_data ? play + 1 : play;
    pcm.starving = true;                       /* silence by request: no underrun */
    cz_irq_restore(f);
    return saved;
}

size_t pcm_queued(void)
{
    if (!pcm.running)
        return 0;
    cz_irqflags_t f = cz_irq_save();
    i32 ahead = (i32)(pcm.wr_cnt - pcm.play_cnt);
    u32 rem = mmio_read32(DMA_TXFR_LEN(pcm.dma_ch)) / 4;   /* left in current period */
    size_t q = 0;
    if (ahead > 0)
        q = (size_t)(ahead - 1) * PCM_PERIOD_FRAMES + pcm.wr_off + CZ_MIN(rem, (u32)PCM_PERIOD_FRAMES);
    cz_irq_restore(f);
    return q;
}

void pcm_drain(void)
{
    if (!pcm.running)
        return;
    cz_irqflags_t f = cz_irq_save();
    if (pcm.wr_off && (i32)(pcm.wr_cnt - pcm.play_cnt) > 0) {
        pcm.wr_cnt++;                              /* rest of the period is silence */
        pcm.wr_off = 0;
    }
    u32 target = pcm.data_end;                     /* nothing written: no wait */
    u64 deadline = cz_time_ms() + (u64)(PCM_PERIODS + 1) * PCM_PERIOD_FRAMES * 1000 / pcm.rate + 100;
    while (pcm.running && (i32)(target - pcm.play_cnt) > 0 && cz_time_ms() < deadline) {
        if (!pcm.use_irq) {
            cz_irq_restore(f);
            cz_sleep_ms(5);
            f = cz_irq_save();
            pcm_service();
            continue;
        }
        cz_waitq_wait(&pcm.wq, 100);
    }
    cz_irq_restore(f);
}
