/* Host unit tests for drivers/soc.
 *
 * Compiles the real driver sources (soc_calc.c, gpio.c, i2c.c, spi.c) with
 * -DCZ_SOC_HOST_TEST: every register access goes to the models below.
 *   - soc_calc: clock manager / SPI / I2C / UART dividers, revision decoding
 *   - GPIO: FSEL / SET / CLR / LEV, pulls, event dispatch, one-shot levels
 *   - I2C: a BSC model with the *hardware* semantics QEMU lacks: 16-byte
 *     FIFO, transfers progressing over time, repeated START when ST is
 *     written while TA=1, NACK, clock-stretch timeout, stuck bus
 *   - SPI: polled transfers + the DMA write path with a mock DMA engine
 *     (CB contents, DLEN, chunking, chip select continuity, tail bytes)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include "../../../drivers/soc/soc_priv.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ======================================================================
 * kernel mocks
 * ====================================================================== */
static u64 now_us;
static int irq_masked;          /* 1 = masked */
static int in_irq;
static cz_irq_handler_t irq_h[CZ_IRQ_MAX];
static void *irq_arg[CZ_IRQ_MAX];
static unsigned wake_count;
static void sim_step(void);     /* advance the hardware models a bit */
static void deliver_irqs(void);

u64 cz_time_us(void) { return now_us; }
u64 cz_time_ms(void) { return now_us / 1000; }
void cz_delay_us(u32 us) { now_us += us; }
void cz_sleep_us(u64 us) { now_us += us; sim_step(); deliver_irqs(); }
void cz_sleep_ms(u32 ms) { cz_sleep_us((u64)ms * 1000); }
void cz_yield(void) { sim_step(); deliver_irqs(); }
static int dummy_thread;
cz_thread_t *cz_thread_self(void) { return (cz_thread_t *)&dummy_thread; }
const char *cz_thread_name(cz_thread_t *t) { (void)t; return "test"; }
static cz_thread_fn created_fn;
cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t st, int prio)
{
    (void)name; (void)arg; (void)st; (void)prio;
    created_fn = fn;               /* never run: the loop is infinite */
    return (cz_thread_t *)&dummy_thread;
}
bool cz_in_irq(void) { return in_irq > 0; }
bool soc_irqs_masked(void) { return irq_masked != 0; }
cz_irqflags_t cz_irq_save(void) { int o = irq_masked; irq_masked = 1; return (cz_irqflags_t)o; }
void cz_irq_restore(cz_irqflags_t f)
{
    irq_masked = (int)f;
    if (!irq_masked && !in_irq)
        deliver_irqs();
}
int cz_irq_register(int irq, cz_irq_handler_t h, void *arg) { irq_h[irq] = h; irq_arg[irq] = arg; return 0; }
void cz_irq_unregister(int irq) { irq_h[irq] = NULL; }
void cz_irq_enable(int irq) { (void)irq; }
void cz_irq_disable(int irq) { (void)irq; }
void cz_waitq_init(cz_waitq_t *wq) { cz_list_init(&wq->waiters); }
void cz_waitq_wake_one(cz_waitq_t *wq) { (void)wq; wake_count++; }
void cz_waitq_wake_all(cz_waitq_t *wq) { (void)wq; wake_count++; }
int cz_waitq_wait_until(cz_waitq_t *wq, u64 deadline_us)
{
    (void)wq;
    unsigned w0 = wake_count;
    while (now_us < deadline_us) {
        now_us += 10;
        sim_step();
        int m = irq_masked;
        irq_masked = 0;              /* the wait releases the mask */
        deliver_irqs();
        irq_masked = m;
        if (wake_count != w0)
            return 0;
    }
    return -CZ_ETIMEDOUT;
}
int cz_waitq_wait(cz_waitq_t *wq, int timeout_ms)
{
    return cz_waitq_wait_until(wq, timeout_ms < 0 ? ~0ULL : now_us + (u64)timeout_ms * 1000);
}
void cz_mutex_init(cz_mutex_t *m) { m->owner = NULL; m->depth = 0; }
void cz_mutex_lock(cz_mutex_t *m) { m->depth++; }
bool cz_mutex_trylock(cz_mutex_t *m) { m->depth++; return true; }
void cz_mutex_unlock(cz_mutex_t *m) { m->depth--; }
static int sem_posts;
void cz_sem_init(cz_sem_t *s, int initial) { s->count = initial; }
void cz_sem_post(cz_sem_t *s) { s->count++; sem_posts++; }
int cz_sem_wait(cz_sem_t *s, int timeout_ms) { (void)timeout_ms; if (s->count > 0) { s->count--; return 0; } return -CZ_ETIMEDOUT; }
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (level > CZ_LOG_WARN)
        return;
    va_list ap;
    va_start(ap, fmt);
    printf("  [log %s] ", tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
static cz_platform_t platform = CZ_PLATFORM_HW;
cz_platform_t cz_platform(void) { return platform; }
void cz_dcache_clean(const void *a, size_t l) { (void)a; (void)l; }
void cz_dcache_invalidate(void *a, size_t l) { (void)a; (void)l; }
void cz_dcache_clean_invalidate(const void *a, size_t l) { (void)a; (void)l; }
void *cz_dma_alloc(size_t size, size_t align) { void *p = NULL; return posix_memalign(&p, align < 16 ? 16 : align, size) ? NULL : p; }
void cz_dma_free(void *p) { free(p); }
u32 cz_soc_core_clock(void) { return 250000000u; }

/* ======================================================================
 * register models
 * ====================================================================== */
#define P(off) ((uintptr_t)CZ_PERIPH_BASE + (off))

/* ---- GPIO ---- */
static u32 g_fsel[6], g_lev[2], g_eds[2], g_ren[2], g_fen[2], g_hen[2], g_len[2], g_pud, g_pudclk[2];
static u32 pud_latched_pin_pull[64];
static unsigned fsel_of(unsigned pin) { return (g_fsel[pin / 10] >> ((pin % 10) * 3)) & 7; }
static bool lev_of(unsigned pin) { return (g_lev[pin / 32] >> (pin % 32)) & 1; }

/* ---- SPI ---- */
static u32 spi_cs, spi_clk, spi_dlen;
static int spi_rx_count;
static u8 spi_rx_fifo[1024];
static int spi_rx_rd, spi_rx_wr;
typedef struct { u8 byte; u8 ce; } wire_t;   /* ce bit0 = CE0, bit1 = CE1, bit2 = CS2 */
static wire_t wire[300000];
static size_t wire_n;
static int ce0_falls, ce0_rises;
static u8 ce_prev;

static u8 ce_state(void)
{
    u8 ce = 0;
    bool ta = spi_cs & (1u << 7);
    unsigned field = spi_cs & 3;
    unsigned pins[3] = { 8, 7, 22 };
    for (int i = 0; i < 3; i++) {
        unsigned f = fsel_of(pins[i]);
        if (f == CZ_GPIO_ALT0 && i < 2)
            ce |= (ta && field == (unsigned)i) ? (1u << i) : 0;
        else if (f == CZ_GPIO_OUT)
            ce |= !lev_of(pins[i]) ? (1u << i) : 0;
    }
    return ce;
}
static void ce_track(void)
{
    u8 ce = ce_state();
    if ((ce & 1) && !(ce_prev & 1))
        ce0_falls++;
    if (!(ce & 1) && (ce_prev & 1))
        ce0_rises++;
    ce_prev = ce;
}
static void wire_put(u8 b)
{
    if (wire_n < sizeof(wire) / sizeof(wire[0]))
        wire[wire_n++] = (wire_t){ b, ce_state() };
}

/* ---- BSC (I2C) model with hardware semantics ---- */
static struct {
    u32 c, s_latched, dlen, a, div, del, clkt;
    u8 fifo[16];
    int fcount;
    bool ta, rd;
    int phase;          /* 0 = address, 1 = data */
    u32 len, done_bytes, queued;
    u8 addr;
    bool restart_pending;
    bool restart_rd;
    u32 restart_len;
    u8 restart_addr;
    /* device at 0x50: 256 byte register file with pointer */
    u8 mem[256];
    u8 ptr;
    bool ptr_set;
    int restarts, stops;
    int unsafe_rs;      /* read queued with >= 12 bytes in the FIFO (could look like RXR) */
} bsc;
/* IRQ 53 is shared by the BSC controllers: while another one is busy, the
 * handler also runs when this one did not ask (deliver_irqs). */
static bool bsc_shared_irq;
#define BS_TA 1u
#define BS_DONE 2u
#define BS_ERR (1u << 8)
#define BS_CLKT (1u << 9)

static u32 bsc_status(void)
{
    u32 s = bsc.s_latched;
    if (bsc.ta)
        s |= BS_TA;
    if (bsc.ta && !bsc.rd && bsc.fcount < 4 && bsc.queued < bsc.len)
        s |= 1u << 2;                         /* TXW */
    if (bsc.ta && bsc.rd && bsc.fcount >= 12)
        s |= 1u << 3;                         /* RXR */
    /* TXD, RXD, TXE are FIFO levels, whatever the direction: the FIFO is
     * shared, so the unsent bytes of a write show as RXD (BCM2835 ARM
     * Peripherals: "RXD: FIFO contains at least 1 byte"). */
    if (bsc.fcount < 16)
        s |= 1u << 4;                         /* TXD */
    if (bsc.fcount > 0)
        s |= 1u << 5;                         /* RXD */
    if (bsc.fcount == 0)
        s |= 1u << 6;                         /* TXE */
    return s;
}
static bool bsc_irq_line(void)
{
    u32 s = bsc_status();
    return ((bsc.c & (1u << 8)) && (s & BS_DONE)) || ((bsc.c & (1u << 9)) && (s & (1u << 2))) ||
           ((bsc.c & (1u << 10)) && (s & (1u << 3)));
}
static void bsc_begin(bool rd, u32 len, u8 addr)
{
    bsc.ta = true;
    bsc.rd = rd;
    bsc.len = len;
    bsc.addr = addr;
    bsc.phase = 0;
    bsc.done_bytes = 0;
    bsc.queued = rd ? 0 : (u32)bsc.fcount;
}
static void bsc_finish(void)
{
    bsc.ta = false;
    bsc.s_latched |= BS_DONE;
    bsc.stops++;
    bsc.restart_pending = false;
}
static void bsc_step_one(void)
{
    if (!bsc.ta)
        return;
    if (bsc.phase == 0) {
        if (bsc.addr == 0x52)
            return;                           /* stuck bus: nothing ever happens */
        if (bsc.addr == 0x51) {               /* slave stretches SCL forever */
            bsc.s_latched |= BS_CLKT;
            bsc_finish();
            return;
        }
        if (bsc.addr != 0x50) {
            bsc.s_latched |= BS_ERR;          /* NACK; controller sends STOP */
            bsc_finish();
            return;
        }
        bsc.phase = 1;
        if (!bsc.rd)
            bsc.ptr_set = false;
        if (bsc.len == 0)
            bsc_finish();
        return;
    }
    if (!bsc.rd) {
        if (!bsc.fcount)
            return;                           /* master stretches, waits for data */
        u8 b = bsc.fifo[0];
        memmove(bsc.fifo, bsc.fifo + 1, (size_t)--bsc.fcount);
        if (!bsc.ptr_set) {
            bsc.ptr = b;
            bsc.ptr_set = true;
        } else {
            bsc.mem[bsc.ptr++] = b;
        }
        if (++bsc.done_bytes == bsc.len) {
            if (bsc.restart_pending) {
                bsc.restarts++;
                bsc.restart_pending = false;
                bsc_begin(bsc.restart_rd, bsc.restart_len, bsc.restart_addr);
            } else {
                bsc_finish();
            }
        }
    } else {
        if (bsc.fcount >= 16)
            return;                           /* FIFO full: master stops clocking */
        bsc.fifo[bsc.fcount++] = bsc.mem[bsc.ptr++];
        if (++bsc.done_bytes == bsc.len)
            bsc_finish();
    }
}
static void bsc_write_c(u32 v)
{
    if (v & (3u << 4))
        bsc.fcount = 0;                       /* CLEAR */
    if (!(v & (1u << 15))) {                  /* controller disabled: abort */
        bsc.c = v & ~(1u << 7);
        if (bsc.ta)
            bsc.ta = false;
        return;
    }
    if (v & (1u << 7)) {
        bool rd = v & 1;
        if (bsc.ta) {
            /* ST while active: repeated START after the current message */
            if (rd && bsc.fcount >= 12)
                bsc.unsafe_rs++;
            bsc.restart_pending = true;
            bsc.restart_rd = rd;
            bsc.restart_len = bsc.dlen;
            bsc.restart_addr = (u8)bsc.a;
        } else {
            bsc_begin(rd, bsc.dlen, (u8)bsc.a);
        }
    }
    bsc.c = v & ~(1u << 7);
}

/* ---- dispatch ---- */
u32 soc_rd(uintptr_t a)
{
    if (a >= P(0x200000) && a < P(0x200100)) {
        u32 o = (u32)(a - P(0x200000));
        if (o < 0x18) return g_fsel[o / 4];
        if (o == 0x34) return g_lev[0];
        if (o == 0x38) return g_lev[1];
        if (o == 0x40) return g_eds[0];
        if (o == 0x44) return g_eds[1];
        if (o == 0x4C) return g_ren[0];
        if (o == 0x50) return g_ren[1];
        if (o == 0x58) return g_fen[0];
        if (o == 0x5C) return g_fen[1];
        if (o == 0x64) return g_hen[0];
        if (o == 0x68) return g_hen[1];
        if (o == 0x70) return g_len[0];
        if (o == 0x74) return g_len[1];
        return 0;
    }
    if (a >= P(0x204000) && a < P(0x204020)) {
        u32 o = (u32)(a - P(0x204000));
        if (o == 0x00) {
            u32 v = spi_cs & ~((1u << 16) | (1u << 17) | (1u << 18));
            if (spi_rx_count < 64)
                v |= 1u << 18;                /* TXD */
            if (spi_rx_count > 0)
                v |= 1u << 17;                /* RXD */
            if (spi_cs & (1u << 7))
                v |= 1u << 16;                /* DONE: TX FIFO drains instantly */
            return v;
        }
        if (o == 0x04) {
            if (!spi_rx_count)
                return 0;
            spi_rx_count--;
            return spi_rx_fifo[spi_rx_rd++ % sizeof(spi_rx_fifo)];
        }
        if (o == 0x08) return spi_clk;
        if (o == 0x0C) return spi_dlen;
        return 0;
    }
    if (a >= P(0x804000) && a < P(0x804020)) {
        u32 o = (u32)(a - P(0x804000));
        switch (o) {
        case 0x00: return bsc.c;
        case 0x04: return bsc_status();
        case 0x08: return bsc.dlen;
        case 0x0C: return bsc.a;
        case 0x10: {
            if (!bsc.fcount)
                return 0;
            u8 b = bsc.fifo[0];
            memmove(bsc.fifo, bsc.fifo + 1, (size_t)--bsc.fcount);
            return b;
        }
        case 0x14: return bsc.div;
        case 0x18: return bsc.del;
        case 0x1C: return bsc.clkt;
        }
    }
    return 0;
}

void soc_wr(uintptr_t a, u32 v)
{
    if (a >= P(0x200000) && a < P(0x200100)) {
        u32 o = (u32)(a - P(0x200000));
        if (o < 0x18) g_fsel[o / 4] = v;
        else if (o == 0x1C) g_lev[0] |= v;
        else if (o == 0x20) g_lev[1] |= v;
        else if (o == 0x28) g_lev[0] &= ~v;
        else if (o == 0x2C) g_lev[1] &= ~v;
        else if (o == 0x40) g_eds[0] &= ~v;
        else if (o == 0x44) g_eds[1] &= ~v;
        else if (o == 0x4C) g_ren[0] = v;
        else if (o == 0x50) g_ren[1] = v;
        else if (o == 0x58) g_fen[0] = v;
        else if (o == 0x5C) g_fen[1] = v;
        else if (o == 0x64) g_hen[0] = v;
        else if (o == 0x68) g_hen[1] = v;
        else if (o == 0x70) g_len[0] = v;
        else if (o == 0x74) g_len[1] = v;
        else if (o == 0x94) g_pud = v;
        else if (o == 0x98 || o == 0x9C) {
            g_pudclk[(o - 0x98) / 4] = v;
            for (int b = 0; b < 32; b++)
                if (v & (1u << b))
                    pud_latched_pin_pull[((o - 0x98) / 4) * 32 + b] = g_pud;
        }
        ce_track();
        return;
    }
    if (a >= P(0x204000) && a < P(0x204020)) {
        u32 o = (u32)(a - P(0x204000));
        if (o == 0x00) {
            if (v & (1u << 5))
                spi_rx_count = 0, spi_rx_rd = spi_rx_wr = 0;
            spi_cs = v & ~(3u << 4);
            ce_track();
        } else if (o == 0x04) {
            if ((spi_cs & (1u << 7)) && !(spi_cs & (1u << 8))) {
                wire_put((u8)v);
                spi_rx_fifo[spi_rx_wr++ % sizeof(spi_rx_fifo)] = (u8)(v ^ 0xFF);
                spi_rx_count++;
            }
        } else if (o == 0x08) spi_clk = v;
        else if (o == 0x0C) spi_dlen = v;
        return;
    }
    if (a >= P(0x804000) && a < P(0x804020)) {
        u32 o = (u32)(a - P(0x804000));
        switch (o) {
        case 0x00: bsc_write_c(v); break;
        case 0x04: bsc.s_latched &= ~(v & (BS_DONE | BS_ERR | BS_CLKT)); break;
        case 0x08: bsc.dlen = v; break;
        case 0x0C: bsc.a = v; break;
        case 0x10:
            if (bsc.fcount < 16) {
                bsc.fifo[bsc.fcount++] = (u8)v;
                if (bsc.ta && !bsc.rd)
                    bsc.queued++;
            }
            break;
        case 0x14: bsc.div = v; break;
        case 0x18: bsc.del = v; break;
        case 0x1C: bsc.clkt = v; break;
        }
    }
}

/* ======================================================================
 * mock DMA engine (cz_dma_* API) for the SPI DMA path
 * ====================================================================== */
static cz_dma_irq_fn dma_fn[16];
static void *dma_fn_arg[16];
static int dma_next = 4;
static bool dma_pending[16];
static const u8 *dma_buf_base;      /* test buffer, to decode bus addresses */
static size_t dma_buf_len;
static int dma_chunks;
static u32 dma_chunk_lens[16];
static int dma_bad;
static cz_dma_cb_t rx_cb_seen;
static bool rx_started;
static bool dma_hold;               /* abort test: do not complete */

int cz_dma_channel_alloc(void) { return dma_next < 16 ? dma_next++ : -CZ_EBUSY; }
void cz_dma_channel_free(int ch) { (void)ch; }
int cz_dma_set_callback(int ch, cz_dma_irq_fn fn, void *arg) { dma_fn[ch] = fn; dma_fn_arg[ch] = arg; return 0; }
void cz_dma_stop(int ch) { dma_pending[ch] = false; }
bool cz_dma_active(int ch) { (void)ch; return false; }
bool cz_dma_error(int ch) { (void)ch; return false; }
static bool dma_lite;
bool cz_dma_is_lite(int ch) { (void)ch; return dma_lite; }

void cz_dma_start(int ch, cz_dma_cb_t *cb)
{
    u32 tx_ti = CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_TX);
    if (cb->ti & CZ_DMA_TI_SRC_DREQ) {        /* RX channel */
        rx_cb_seen = *cb;
        rx_started = true;
        if ((cb->ti & 0x1F0000) != CZ_DMA_TI_PERMAP(CZ_DREQ_SPI_RX) || !(cb->ti & CZ_DMA_TI_INTEN) ||
            cb->source_ad != (u32)CZ_PERIPH_BUS(0x204004) || (cb->ti & CZ_DMA_TI_DEST_INC))
            dma_bad++;
        return;
    }
    /* TX channel: must come after RX, same length, SPI in DMA mode */
    const bool td = cb->ti & CZ_DMA_TI_TDMODE;
    const u32 xl = td ? cb->txfr_len & 0xFFFF : cb->txfr_len, rows = td ? (cb->txfr_len >> 16 & 0x3FFF) + 1 : 1;
    const u32 total = xl * rows, step = xl + (td ? (u32)(i16)(cb->stride & 0xFFFF) : 0);
    if (!rx_started || (cb->ti & tx_ti) != tx_ti || (cb->ti & CZ_DMA_TI_INTEN) ||
        cb->dest_ad != (u32)CZ_PERIPH_BUS(0x204004) || total != rx_cb_seen.txfr_len ||
        total != spi_dlen || (xl & 3) || total > 65532 ||
        !(spi_cs & (1u << 8)) || !(spi_cs & (1u << 7)))
        dma_bad++;
    rx_started = false;
    u32 off = (cb->source_ad & 0x3FFFFFFFu) - (u32)((uintptr_t)dma_buf_base & 0x3FFFFFFFu);
    if (off + step * (rows - 1) + xl > dma_buf_len) {
        dma_bad++;
        return;
    }
    for (u32 i = 0; i < total; i++)
        wire_put(dma_buf_base[off + i / xl * step + i % xl]);
    if (dma_chunks < 16)
        dma_chunk_lens[dma_chunks] = total;
    dma_chunks++;
    /* RX completes (its CB has INTEN) */
    for (int c = 0; c < 16; c++)
        if (dma_fn[c] && c != ch && !dma_hold)
            dma_pending[c] = true;
}

/* ======================================================================
 * simulation glue
 * ====================================================================== */
static void sim_step(void)
{
    for (int i = 0; i < 2; i++)
        bsc_step_one();
}

static void deliver_irqs(void)
{
    if (irq_masked || in_irq)
        return;
    if (bsc_shared_irq && irq_h[CZ_IRQ_I2C]) {
        in_irq++;
        irq_h[CZ_IRQ_I2C](CZ_IRQ_I2C, irq_arg[CZ_IRQ_I2C]);
        in_irq--;
    }
    for (int guard = 0; guard < 1000; guard++) {
        bool any = false;
        if (irq_h[CZ_IRQ_I2C] && bsc_irq_line()) {
            in_irq++;
            irq_h[CZ_IRQ_I2C](CZ_IRQ_I2C, irq_arg[CZ_IRQ_I2C]);
            if (bsc_shared_irq)               /* line still held by the other one */
                irq_h[CZ_IRQ_I2C](CZ_IRQ_I2C, irq_arg[CZ_IRQ_I2C]);
            in_irq--;
            any = true;
        }
        for (int c = 0; c < 16; c++) {
            if (dma_pending[c]) {
                dma_pending[c] = false;
                in_irq++;
                dma_fn[c](c, dma_fn_arg[c]);
                in_irq--;
                any = true;
            }
        }
        if (!any)
            return;
    }
}

/* ======================================================================
 * tests
 * ====================================================================== */
static void test_calc(void)
{
    soc_cm_div_t d;
    /* PCM bit clocks: PLLD with MASH-1 (lowest jitter), within 1 ppm */
    CHECK(soc_cm_calc(64 * 48000, &d) == 0);
    CHECK(d.src == SOC_CM_SRC_PLLD && d.mash == 1 && d.divi == 162 && d.divf == 3115);
    CHECK(d.actual >= 3071997 && d.actual <= 3072003);
    CHECK(soc_cm_calc(64 * 44100, &d) == 0);
    CHECK(d.src == SOC_CM_SRC_PLLD && d.mash == 1 && d.divi == 177);
    CHECK(d.actual >= 2822400 - 3 && d.actual <= 2822400 + 3);
    CHECK(soc_cm_calc(32 * 48000, &d) == 0 && d.src == SOC_CM_SRC_PLLD);
    /* exact integer dividers: no MASH; prefer the oscillator when both exact */
    CHECK(soc_cm_calc(19200000, &d) == 0 && d.src == SOC_CM_SRC_OSC && d.mash == 0 && d.divi == 1);
    CHECK(soc_cm_calc(4800000, &d) == 0 && d.src == SOC_CM_SRC_OSC && d.divi == 4 && d.mash == 0);
    CHECK(soc_cm_calc(1000000, &d) == 0 && d.src == SOC_CM_SRC_PLLD && d.divi == 500 && d.mash == 0);
    CHECK(soc_cm_calc(12288000, &d) == 0 && d.actual >= 12288000 - 123 && d.actual <= 12288000 + 123);
    CHECK(soc_cm_calc(100000000, &d) == 0 && d.divi == 5 && d.mash == 0);
    CHECK(soc_cm_calc(5000, &d) == 0 && d.src == SOC_CM_SRC_OSC);     /* PLLD divider too big */
    CHECK(soc_cm_calc(1000, &d) < 0);                                 /* below range */
    CHECK(soc_cm_calc(200000000, &d) < 0);                            /* above 125 MHz */
    CHECK(soc_cm_calc(0, &d) < 0);

    u32 a;
    CHECK(soc_spi_cdiv(250000000, 60000000, &a) == 6 && a == 41666666);
    CHECK(soc_spi_cdiv(250000000, CZ_LCD_SPI_HZ, &a) == 4 && a == 62500000);
    CHECK(soc_spi_cdiv(400000000, CZ_LCD_SPI_HZ, &a) == 8 && a == 50000000);   /* never above the limit */
    CHECK(soc_spi_cdiv(250000000, 62500000, &a) == 4 && a == 62500000);
    CHECK(soc_spi_cdiv(250000000, 1000000, &a) == 250 && a == 1000000);
    CHECK(soc_spi_cdiv(250000000, 125000000, &a) == 2);
    CHECK(soc_spi_cdiv(250000000, 500000000, &a) == 2);
    CHECK(soc_spi_cdiv(250000000, 3000, &a) == 0 && a == 250000000 / 65536);
    CHECK(soc_spi_cdiv(250000000, 0, &a) == 0);
    CHECK(soc_spi_cdiv(250000000, 9000000, &a) == 28 && a <= 9000000);   /* 27.8 -> 28 (even) */
    CHECK(soc_spi_cdiv(250000000, 10000000, &a) == 26 && a <= 10000000);  /* 25 -> 26 */

    u32 div, del, clkt;
    soc_i2c_timing(250000000, 100000, &div, &del, &clkt, &a);
    CHECK(div == 2500 && a == 100000);
    CHECK(del == ((2500u / 16) << 16 | 2500u / 4));
    CHECK(clkt == 3500);                                   /* 35 ms at 100 kHz */
    soc_i2c_timing(250000000, 400000, &div, &del, &clkt, &a);
    CHECK(div == 626 && a <= 400000 && clkt == 35 * a / 1000);
    soc_i2c_timing(350000000, 100000, &div, NULL, NULL, &a);
    CHECK(div == 3500 && a == 100000);
    soc_i2c_timing(250000000, 1000, &div, NULL, &clkt, &a);
    CHECK(div == 0xFFFE && clkt == 35 * a / 1000);           /* clamped: ~3.8 kHz */

    u32 ib, fb, ab;
    CHECK(soc_uart_divisor(48000000, 115200, &ib, &fb, &ab) == 0 && ib == 26 && fb == 3);
    CHECK(ab > 115000 && ab < 115400);
    CHECK(soc_uart_divisor(48000000, 3000000, &ib, &fb, &ab) == 0 && ib == 1 && fb == 0 && ab == 3000000);
    CHECK(soc_uart_divisor(48000000, 921600, &ib, &fb, NULL) == 0 && ib == 3 && fb == 16);
    CHECK(soc_uart_divisor(3000000, 115200, &ib, &fb, NULL) == 0 && ib == 1 && fb == 40);
    CHECK(soc_uart_divisor(3000000, 3000000, &ib, &fb, NULL) < 0);  /* clk < 16 x baud */
    CHECK(soc_uart_divisor(48000000, 0, &ib, &fb, NULL) < 0);

    CHECK(soc_rsts_partition(63) == 0x555);
    CHECK(soc_rsts_partition(0) == 0);
    CHECK(soc_rsts_partition(1) == 1 && soc_rsts_partition(2) == 4);

    soc_board_info_t bi;
    soc_decode_revision(0x9020e0, &bi);          /* QEMU raspi3ap */
    CHECK(bi.new_style && bi.type == 0x0e && strcmp(bi.type_name, "3A+") == 0);
    CHECK(strcmp(bi.processor_name, "BCM2837") == 0 && bi.mem_mb == 512 && bi.revision == 0);
    soc_decode_revision(0x902120, &bi);          /* Zero 2 W */
    CHECK(strcmp(bi.type_name, "Zero 2 W") == 0 && bi.mem_mb == 512);
    soc_decode_revision(0xa02082, &bi);
    CHECK(strcmp(bi.type_name, "3B") == 0 && bi.mem_mb == 1024 && strcmp(bi.manufacturer_name, "Sony UK") == 0);
    soc_decode_revision(0x000e, &bi);
    CHECK(!bi.new_style);

    char buf[200];
    soc_throttled_str(0, buf, sizeof(buf));
    CHECK(strcmp(buf, "ok") == 0);
    soc_throttled_str(0x50005, buf, sizeof(buf));
    CHECK(strcmp(buf, "under-voltage,throttled,under-voltage-occurred,throttled-occurred") == 0);
    soc_throttled_str(0xF000F, buf, 20);
    CHECK(strlen(buf) < 20);
}

static int gpio_hits[64];
static bool gpio_level_at_cb;
static void gpio_cb(unsigned pin, void *arg)
{
    (void)arg;
    gpio_hits[pin]++;
    gpio_level_at_cb = (g_len[pin / 32] >> (pin % 32)) & 1;
}
void soc_gpio_test_isr(void);

static void test_gpio(void)
{
    cz_gpio_fsel(27, CZ_GPIO_ALT3);
    cz_gpio_fsel(25, CZ_GPIO_OUT);
    CHECK(fsel_of(27) == CZ_GPIO_ALT3 && fsel_of(25) == CZ_GPIO_OUT && cz_gpio_get_fsel(27) == CZ_GPIO_ALT3);
    cz_gpio_fsel(27, CZ_GPIO_IN);
    CHECK(fsel_of(25) == CZ_GPIO_OUT && fsel_of(27) == CZ_GPIO_IN);
    cz_gpio_fsel(53, CZ_GPIO_ALT0);
    CHECK(fsel_of(53) == CZ_GPIO_ALT0);
    cz_gpio_fsel(54, CZ_GPIO_OUT);                    /* ignored */
    cz_gpio_write(25, 1);
    CHECK(cz_gpio_read(25));
    cz_gpio_write(25, 0);
    CHECK(!cz_gpio_read(25));
    cz_gpio_write(40, 1);
    CHECK(cz_gpio_read(40) && (g_lev[1] & (1u << 8)));
    cz_gpio_pull(27, CZ_PULL_UP);
    CHECK(pud_latched_pin_pull[27] == CZ_PULL_UP && g_pud == 0 && g_pudclk[0] == 0);
    cz_gpio_pull(33, CZ_PULL_DOWN);
    CHECK(pud_latched_pin_pull[33] == CZ_PULL_DOWN && g_pudclk[1] == 0);

    /* edges */
    CHECK(cz_gpio_irq(27, CZ_EDGE_FALLING, gpio_cb, NULL) == 0);
    CHECK((g_fen[0] & (1u << 27)) && !(g_ren[0] & (1u << 27)));
    CHECK(irq_h[CZ_IRQ_GPIO0] != NULL);
    CHECK(cz_gpio_irq(6, CZ_EDGE_BOTH, gpio_cb, NULL) == 0);
    CHECK((g_fen[0] & (1u << 6)) && (g_ren[0] & (1u << 6)));
    g_eds[0] = (1u << 27) | (1u << 6) | (1u << 3);   /* pin 3: not ours */
    soc_gpio_test_isr();
    CHECK(gpio_hits[27] == 1 && gpio_hits[6] == 1 && gpio_hits[3] == 0);
    CHECK(g_eds[0] == (1u << 3));                     /* only our events acked */
    g_eds[0] = 0;
    /* one-shot level */
    CHECK(cz_gpio_irq(17, CZ_LEVEL_LOW, gpio_cb, NULL) == 0);
    CHECK(g_len[0] & (1u << 17));
    g_eds[0] = 1u << 17;
    soc_gpio_test_isr();
    CHECK(gpio_hits[17] == 1 && !gpio_level_at_cb && !(g_len[0] & (1u << 17)));
    cz_gpio_irq_rearm(17);
    CHECK(g_len[0] & (1u << 17));
    /* bank 1 pin */
    CHECK(cz_gpio_irq(33, CZ_EDGE_RISING, gpio_cb, NULL) == 0);
    CHECK(irq_h[CZ_IRQ_GPIO1] != NULL && (g_ren[1] & (1u << 1)));
    g_eds[1] = 1u << 1;
    soc_gpio_test_isr();
    CHECK(gpio_hits[33] == 1 && g_eds[1] == 0);
    /* removal */
    CHECK(cz_gpio_irq(27, CZ_EDGE_NONE, NULL, NULL) == 0);
    CHECK(!(g_fen[0] & (1u << 27)));
    g_eds[0] = 1u << 27;
    soc_gpio_test_isr();
    CHECK(gpio_hits[27] == 1);
    g_eds[0] = 0;
    CHECK(cz_gpio_irq(54, CZ_EDGE_RISING, gpio_cb, NULL) == -CZ_EINVAL);
}

extern bool soc_i2c_force_poll;

static void test_i2c(void)
{
    memset(&bsc, 0, sizeof(bsc));
    for (int i = 0; i < 256; i++)
        bsc.mem[i] = (u8)(i * 3);
    /* pass 2: the shared IRQ line also fires for another controller, as on
     * the device while the camera bus is busy */
    for (int pass = 0; pass < 3; pass++) {
        soc_i2c_force_poll = pass == 1;
        bsc_shared_irq = pass == 2;
        const char *mode = pass == 0 ? "irq" : pass == 1 ? "polled" : "irq, shared line busy";
        /* register write, 1 byte */
        CHECK(cz_i2c_reg_write8(0x50, 0x10, 0xAB) == 0);
        CHECK(bsc.mem[0x10] == 0xAB);
        /* repeated start read of one register */
        int rs0 = bsc.restarts, st0 = bsc.stops;
        u8 v = 0;
        CHECK(cz_i2c_reg_read8(0x50, 0x10, &v) == 0 && v == 0xAB);
        CHECK(bsc.restarts == rs0 + 1 && bsc.stops == st0 + 1);
        /* write longer than the FIFO, then read it back (> FIFO) */
        u8 w[40], r[100];
        for (int i = 0; i < 40; i++)
            w[i] = (u8)(0x40 + i + pass);
        CHECK(cz_i2c_reg_write(0x50, 0x20, w, 40) == 0);
        CHECK(memcmp(&bsc.mem[0x20], w, 40) == 0);
        memset(r, 0, sizeof(r));
        rs0 = bsc.restarts;
        CHECK(cz_i2c_reg_read(0x50, 0x20, r, 40) == 0);
        CHECK(memcmp(r, w, 40) == 0);
        CHECK(bsc.restarts == rs0 + 1);
        /* long write then repeated start read: the write side spans many FIFO refills */
        u8 cmd[30];
        cmd[0] = 0x80;
        for (int i = 1; i < 30; i++)
            cmd[i] = (u8)(0x90 + i);
        CHECK(cz_i2c_write_read(0x50, cmd, 30, r, 100) == 0);
        CHECK(r[0] == bsc.mem[(0x80 + 29) & 0xFF] && r[99] == bsc.mem[(0x80 + 29 + 99) & 0xFF]);
        CHECK(bsc.mem[0x80] == 0x91 && bsc.mem[0x80 + 28] == 0x90 + 29);
        /* plain read */
        CHECK(cz_i2c_read(0x50, r, 5) == 0);
        /* NACK, quick write probe */
        CHECK(cz_i2c_probe(0x50) == 0);
        CHECK(cz_i2c_probe(0x34) == -CZ_EIO);
        CHECK(cz_i2c_reg_read8(0x34, 0, &v) == -CZ_EIO);
        CHECK(cz_i2c_write(0x34, w, 30) == -CZ_EIO);
        /* clock stretch timeout -> CLKT */
        CHECK(cz_i2c_reg_read8(0x51, 0, &v) == -CZ_ETIMEDOUT);
        /* stuck bus: software timeout, controller cleared */
        u64 t0 = now_us;
        CHECK(cz_i2c_reg_read8(0x52, 0, &v) == -CZ_ETIMEDOUT);
        CHECK(now_us - t0 < 300000);
        CHECK(!(bsc.c & (1u << 15)));
        bsc.ta = false;
        /* afterwards the bus works again */
        CHECK(cz_i2c_reg_read8(0x50, 0x10, &v) == 0 && v == 0xAB);
        printf("  i2c %s: ok (restarts %d, stops %d)\n", mode, bsc.restarts, bsc.stops);
    }
    soc_i2c_force_poll = false;
    bsc_shared_irq = false;
    CHECK(bsc.unsafe_rs == 0);
    CHECK(cz_i2c_probe(0x80) == -CZ_EINVAL);
    CHECK(cz_i2c_read(0x50, NULL, 0) == -CZ_EINVAL);
    cz_i2c_set_speed(400000);
    CHECK(bsc.div == 626);
    cz_i2c_set_speed(0);
    CHECK(bsc.div == 2500);
}

static bool no_more(void *arg, cz_spi_part_t *part) { (void)arg; (void)part; return false; }

static int parts_i;
static const u8 *parts_buf;
static bool parts_next(void *arg, cz_spi_part_t *part)
{
    static const u8 cmd[3] = { 0x2A, 1, 2 };
    CHECK(arg == parts_buf);
    if (++parts_i == 4)
        return false;
    cz_spi_part_cmd(10000000, cmd, 3);
    CHECK(spi_clk == 6);
    *part = (cz_spi_part_t){ parts_buf, parts_i == 3 ? 2 : 102, 1, 0 };   /* the last one is too short for DMA */
    return true;
}

static int spi_done_calls;
static void spi_done(void *arg) { (void)arg; spi_done_calls++; }

static void test_spi(void)
{
    cz_spi_cfg_t cfg = { .hz = 10000000, .mode = 3, .cs = 0 };
    u8 tx[200], rx[200];
    for (int i = 0; i < 200; i++)
        tx[i] = (u8)(i * 5 + 1);
    wire_n = 0;
    CHECK(cz_spi_transfer(&cfg, tx, rx, 200) == 0);
    CHECK(wire_n == 200);
    bool ok = true;
    for (int i = 0; i < 200; i++)
        ok &= wire[i].byte == tx[i] && wire[i].ce == 1 && rx[i] == (u8)(tx[i] ^ 0xFF);
    CHECK(ok);
    CHECK(spi_clk == 26 && (spi_cs & 0xC) == 0xC && !(spi_cs & (1u << 7)));   /* CPOL|CPHA, TA off */
    CHECK(ce_state() == 0);
    /* cs 1 (native CE1) and cs 2 (GPIO22) */
    cfg.cs = 1;
    cfg.mode = 0;
    wire_n = 0;
    CHECK(cz_spi_transfer(&cfg, tx, NULL, 10) == 0);
    CHECK(wire_n == 10 && wire[0].ce == 2 && wire[9].ce == 2);
    cfg.cs = 2;
    wire_n = 0;
    CHECK(cz_spi_transfer(&cfg, NULL, rx, 10) == 0);
    CHECK(wire_n == 10 && wire[0].ce == 4 && wire[0].byte == 0 && rx[0] == 0xFF);
    CHECK(fsel_of(22) == CZ_GPIO_OUT && lev_of(22));
    CHECK(fsel_of(8) == CZ_GPIO_ALT0 && fsel_of(7) == CZ_GPIO_ALT0 && fsel_of(11) == CZ_GPIO_ALT0);
    cfg.cs = 3;
    CHECK(cz_spi_transfer(&cfg, tx, rx, 1) == -CZ_EINVAL);

    /* DMA: an LCD frame (2 full chunks + remainder) + 2-byte tail */
    const size_t n = 320 * 170 * 2 + 2;
    u8 *buf = cz_dma_alloc(n, 64);
    for (size_t i = 0; i < n; i++)
        buf[i] = (u8)(i * 13 + (i >> 9));
    dma_buf_base = buf;
    dma_buf_len = n;
    wire_n = 0;
    ce0_falls = ce0_rises = 0;
    ce_prev = ce_state();
    cz_spi_cfg_t lcd = { .hz = 60000000, .mode = 0, .cs = 0 };
    CHECK(cz_spi_write_dma(&lcd, buf, n, NULL, NULL) == 0);
    CHECK(dma_bad == 0);
    CHECK(dma_chunks == 2 && dma_chunk_lens[0] == 65532 && dma_chunk_lens[1] == (u32)((n & ~3u) - 65532));
    CHECK(wire_n == n);
    ok = true;
    for (size_t i = 0; i < n && i < wire_n; i++)
        ok &= wire[i].byte == buf[i] && wire[i].ce == 1;
    CHECK(ok);                                           /* every byte with only CE0 low */
    CHECK(ce0_falls == 1 && ce0_rises == 1);             /* one continuous CS burst */
    CHECK(fsel_of(8) == CZ_GPIO_ALT0 && ce_state() == 0);
    CHECK(!cz_spi_busy());
    CHECK(spi_clk == 6);                                 /* 250 MHz / 6 = 41.7 MHz */
    CHECK(rx_cb_seen.txfr_len == dma_chunk_lens[1]);

    /* async: completion is queued for the "spi" thread, bus released */
    dma_chunks = 0;
    wire_n = 0;
    int posts = sem_posts;
    CHECK(cz_spi_write_dma(&lcd, buf, 4096, spi_done, NULL) == 0);
    /* +1 arms the done thread's watchdog, +1 queues the completion */
    CHECK(sem_posts == posts + 2 && !cz_spi_busy() && wire_n == 4096 && dma_chunks == 1);
    CHECK(created_fn != NULL);
    /* small writes go polled and call done directly */
    CHECK(cz_spi_write_dma(&lcd, buf, 3, spi_done, NULL) == 0 && spi_done_calls == 1);

    /* parts: commands in between, slower, the chip select low from the first byte to the last, tails sent */
    dma_chunks = 0;
    wire_n = 0;
    ce0_falls = ce0_rises = 0;
    ce_prev = ce_state();
    spi_done_calls = 0;
    parts_i = 0;
    parts_buf = buf;
    CHECK(cz_spi_write_dma_parts(&lcd, &(cz_spi_part_t){ buf, 102, 1, 0 }, 102 * 3 + 2, parts_next, spi_done, buf) == 0);
    CHECK(dma_bad == 0 && dma_chunks == 3 && dma_chunk_lens[0] == 100 && !cz_spi_busy());
    CHECK(parts_i == 4 && wire_n == 3 * 3 + 102 * 3 + 2);    /* 3 commands */
    ok = true;
    for (size_t i = 0; i < wire_n; i++)
        ok &= wire[i].ce == 1;
    CHECK(ok && ce0_falls == 1 && ce0_rises == 1 && spi_clk == 6);
    CHECK(wire[101].byte == buf[101] && wire[102].byte == 0x2A && wire[105].byte == buf[0] && wire[wire_n - 1].byte == buf[1]);

    /* a rectangle of a larger picture: rows with gaps, split between rows when longer than DLEN allows */
    static const cz_spi_part_t rects[] = { { NULL, 32, 170, 640 }, { NULL, 500, 170, 640 }, { NULL, 4, 1, 640 }, { NULL, 640, 170, 640 } };
    for (int k = 0; k < 4; k++) {
        cz_spi_part_t p = rects[k];
        p.p = buf + (k == 3 ? 0 : 64);
        dma_chunks = 0;
        wire_n = 0;
        CHECK(cz_spi_write_dma_parts(&lcd, &p, p.row * p.rows, no_more, spi_done, buf) == 0);
        CHECK(dma_bad == 0 && !cz_spi_busy() && wire_n == p.row * p.rows && dma_chunks == (k & 1 ? 2 : 1));
        ok = true;
        for (size_t i = 0; i < wire_n; i++)
            ok &= wire[i].byte == ((const u8 *)p.p)[i / p.row * p.pitch + i % p.row];
        CHECK(ok);
    }
    CHECK(cz_spi_write_dma_parts(&lcd, &(cz_spi_part_t){ buf + 2, 32, 9, 640 }, 288, no_more, spi_done, buf) == -CZ_EINVAL);
    CHECK(cz_spi_write_dma_parts(&lcd, &(cz_spi_part_t){ buf, 34, 9, 640 }, 306, no_more, spi_done, buf) == -CZ_EINVAL);
    dma_lite = true;
    CHECK(cz_spi_write_dma_parts(&lcd, &(cz_spi_part_t){ buf, 32, 9, 640 }, 288, no_more, spi_done, buf) == -CZ_ENOSYS && !cz_spi_busy());
    dma_lite = false;

    /* abort: DMA never completes; cz_spi_abort frees the bus from "IRQ" */
    dma_hold = true;
    posts = sem_posts;
    CHECK(cz_spi_write_dma(&lcd, buf, 8192, spi_done, NULL) == 0);
    CHECK(cz_spi_busy() && fsel_of(8) == CZ_GPIO_OUT && !lev_of(8));
    in_irq++;
    cz_spi_abort();
    in_irq--;
    CHECK(!cz_spi_busy() && fsel_of(8) == CZ_GPIO_ALT0 && lev_of(8));
    CHECK(sem_posts == posts + 1);                      /* watchdog arm only: no callback for an abort */
    in_irq++;
    wire_n = 0;
    cfg.cs = 0;
    int tr = cz_spi_transfer(&cfg, tx, rx, 4);
    if (tr || wire_n != 4)
        printf("  spi from irq: r=%d wire_n=%zu\n", tr, wire_n);
    CHECK(tr == 0 && wire_n == 4);                      /* usable from IRQ context */
    in_irq--;
    dma_hold = false;
    /* panic screen: thread context with IRQs masked, DMA in flight */
    dma_hold = true;
    CHECK(cz_spi_write_dma(&lcd, buf, 8192, spi_done, NULL) == 0 && cz_spi_busy());
    cz_irqflags_t pf = cz_irq_save();
    CHECK(cz_spi_transfer(&cfg, tx, rx, 4) == -CZ_EBUSY);   /* does not block */
    cz_spi_abort();
    wire_n = 0;
    CHECK(cz_spi_transfer(&cfg, tx, rx, 4) == 0 && wire_n == 4);
    cz_irq_restore(pf);
    dma_hold = false;
    /* blocking DMA that never completes times out cleanly */
    dma_hold = true;
    CHECK(cz_spi_write_dma(&lcd, buf, 8192, NULL, NULL) == -CZ_ETIMEDOUT);
    CHECK(!cz_spi_busy() && fsel_of(8) == CZ_GPIO_ALT0);
    dma_hold = false;
    cz_dma_free(buf);
}

int main(void)
{
    printf("soc host tests\n");
    test_calc();
    printf("  calc: done\n");
    test_gpio();
    printf("  gpio: done\n");
    test_i2c();
    test_spi();
    printf("  spi: done\n");
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
