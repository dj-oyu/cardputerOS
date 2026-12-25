/* Unicam CSI-2 receiver, instance CSI1 (2 data lanes on the CM0).  Hardware
 * only; written from the Raspberry Pi Linux bcm2835-unicam driver and its
 * register header (tools/cache/ref/rpi-linux/, read only).
 *
 * Registers: 0x7E801000 (0x800), lane clock gate 0x7E802004 ("cmi").  GPU
 * interrupt 39 (DT <2 7>).  Firmware power domain UNICAM1 = 14.  The "lp"
 * clock is the CPRMAN CAM1 clock at 100 MHz; the VPU (core) clock must be at
 * least 250 MHz for the data rate.
 *
 * Buffers: four frame buffers in cacheable RAM (invalidated before the CPU
 * reads them; the CPU never writes them).  The receiver writes `cur`; `next`
 * sits in the shadow address registers (latched at frame start); `latest` is
 * the newest complete frame; `reading` is locked by the reader.  The four
 * are distinct, so a free buffer for `next` always exists.  No buffer free
 * at a frame start (cannot happen with four) -> the frame goes to a dummy
 * buffer, as in Linux. */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/mem.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <string.h>
#include "unicam.h"

#define UC_BASE        ((uintptr_t)CZ_PERIPH_BASE + 0x801000u)
#define UC_CLKGATE     ((uintptr_t)CZ_PERIPH_BASE + 0x802004u)
#define UC_IRQ         39
#define UC_DOMAIN      14

#define CTRL    0x000
#define STA     0x004
#define ANA     0x008
#define PRI     0x00c
#define CLK     0x010
#define CLT     0x014
#define DAT0    0x018
#define DAT1    0x01c
#define DLT     0x028
#define CMP0    0x02c
#define ICTL    0x100
#define ISTA    0x104
#define IDI0    0x108
#define IPIPE   0x10c
#define IBSA0   0x110
#define IBEA0   0x114
#define IBLS    0x118
#define IBWP    0x11c
#define IHWIN   0x120
#define IVWIN   0x128
#define DCS     0x200
#define MISC    0x400

/* CTRL */
#define CPE     (1u << 0)
#define MEM     (1u << 1)
#define CPR     (1u << 2)
#define SOE     (1u << 4)
#define PFT(x)  ((u32)(x) << 8)
#define OET(x)  ((u32)(x) << 12)
/* STA */
#define STA_SBE  (1u << 2)
#define STA_PBE  (1u << 3)
#define STA_HOE  (1u << 4)
#define STA_PLE  (1u << 5)
#define STA_SSC  (1u << 6)
#define STA_CRCE (1u << 7)
#define STA_OES  (1u << 8)
#define STA_IFO  (1u << 9)
#define STA_OFO  (1u << 10)
#define STA_BFO  (1u << 11)
#define STA_IS   (1u << 14)
#define STA_PI0  (1u << 15)
#define STA_ERRORS (STA_SBE | STA_PBE | STA_HOE | STA_PLE | STA_SSC | STA_CRCE | STA_OES | STA_IFO | STA_OFO | STA_BFO)
#define STA_DL   (1u << 12)
#define STA_PS   (1u << 13)
#define STA_PI1  (1u << 16)
/* write-1-to-clear status bits (Linux UNICAM_STA_MASK_ALL) */
#define STA_MASK_ALL (STA_DL | STA_SBE | STA_PBE | STA_HOE | STA_PLE | STA_SSC | STA_CRCE | STA_IFO | STA_OFO | \
                      STA_PS | STA_PI0 | STA_PI1)
/* ANA */
#define AR      (1u << 2)
#define DDL     (1u << 3)
/* PRI */
#define PE      (1u << 0)
/* CLK / DAT */
#define CLE     (1u << 0)
#define CLLPE   (1u << 2)
#define CLHSE   (1u << 3)
#define CLTRE   (1u << 4)
#define DLE     (1u << 0)
#define DLLPE   (1u << 2)
#define DLHSE   (1u << 3)
#define DLTRE   (1u << 4)
/* ICTL / ISTA */
#define FSIE    (1u << 0)
#define FEIE    (1u << 1)
#define IBOB    (1u << 2)
#define LIP(x)  ((u32)(x) << 5)
#define LCIE(x) ((u32)(x) << 16)
#define FSI     (1u << 0)
#define FEI     (1u << 1)
#define LCI     (1u << 2)
/* CMP0 */
#define PCE     (1u << 31)
#define GI      (1u << 9)
#define CPH     (1u << 8)
/* MISC */
#define FL0     (1u << 6)
#define FL1     (1u << 9)

#define NBUF    4

static inline u32 rd(u32 off) { return mmio_read32(UC_BASE + off); }
static inline void wr(u32 off, u32 v) { mmio_write32(UC_BASE + off, v); }
static inline void clk_gate(u32 v) { mmio_write32(UC_CLKGATE, 0x5A000000u | v); }

static struct {
    bool running;
    unicam_cfg_t cfg;
    size_t size;                  /* bytes per frame buffer          */
    u8  *buf[NBUF];
    u8  *dummy;
    volatile int cur, next, latest, reading;
    volatile u32 latest_seq;
    volatile u64 latest_time;
    volatile bool frame_started;
    volatile u32 frames, errors, dropped;
    cz_waitq_t wq;
} uc;

static void program(int b)
{
    if (b < 0) {
        u32 a = CZ_PHYS_TO_BUS(uc.dummy);
        wr(IBSA0, a);
        wr(IBEA0, a);             /* size 0, like Linux's dummy buffer */
    } else {
        u32 a = CZ_PHYS_TO_BUS(uc.buf[b]);
        wr(IBSA0, a);
        wr(IBEA0, a + (u32)uc.size);
    }
}

static int pick_free(void)
{
    for (int i = 0; i < NBUF; i++)
        if (i != uc.cur && i != uc.latest && i != uc.reading)
            return i;
    return -1;
}

static void uc_isr(int irq, void *arg)
{
    (void)irq;
    (void)arg;
    u32 sta = rd(STA);
    wr(STA, sta);
    u32 ista = rd(ISTA);
    wr(ISTA, ista);
    if (sta & STA_ERRORS)
        uc.errors++;
    if (!(sta & (STA_IS | STA_PI0)))
        return;
    bool fe = (ista & FEI) || (sta & STA_PI0);
    if (fe) {
        /* cur == next: buffers not swapped yet (FE + FS together) -> keep */
        if (uc.cur >= 0 && uc.cur != uc.next && uc.frame_started) {
            uc.latest = uc.cur;
            uc.latest_seq++;
            uc.latest_time = cz_time_us();
            uc.frames++;
            uc.cur = uc.next;
            uc.next = -1;
            cz_waitq_wake_all(&uc.wq);
        } else if (uc.cur != uc.next) {
            uc.cur = uc.next;
            uc.next = -1;
        }
        uc.frame_started = false;
    }
    if (ista & FSI) {
        if (uc.next < 0 || uc.next == uc.cur) {
            program(-1);
            uc.next = -1;
        } else if (uc.cur >= 0) {
            /* repeated FS without FE: the hardware moved on to next */
            uc.dropped++;
            uc.cur = uc.next;
            uc.next = -1;
        }
        uc.frame_started = true;
    }
    /* never swap at frame end: the new frame may already have started */
    if ((ista & (FSI | LCI)) && !fe && uc.next < 0) {
        int f = pick_free();
        if (f >= 0) {
            program(f);
            uc.next = f;
        }
    }
}

static void free_buffers(void)
{
    for (int i = 0; i < NBUF; i++) {
        cz_free(uc.buf[i]);
        uc.buf[i] = NULL;
    }
    cz_free(uc.dummy);
    uc.dummy = NULL;
}

int unicam_start(const unicam_cfg_t *cfg)
{
    if (uc.running)
        return -CZ_EBUSY;
    if (!cfg->width || !cfg->height || cfg->stride < cfg->width || (cfg->stride & 15) || cfg->lanes < 1 ||
        cfg->lanes > 2)
        return -CZ_EINVAL;
    memset(&uc, 0, sizeof(uc));
    cz_waitq_init(&uc.wq);
    uc.cfg = *cfg;
    uc.size = (size_t)cfg->stride * cfg->height;
    for (int i = 0; i < NBUF; i++) {
        uc.buf[i] = cz_memalign(64, CZ_ALIGN_UP(uc.size, (size_t)64));
        if (!uc.buf[i]) {
            free_buffers();
            return -CZ_ENOMEM;
        }
        /* no dirty line may be written back over DMA data later */
        cz_dcache_clean_invalidate(uc.buf[i], uc.size);
    }
    uc.dummy = cz_memalign(64, 4096);
    if (!uc.dummy) {
        free_buffers();
        return -CZ_ENOMEM;
    }
    cz_dcache_clean_invalidate(uc.dummy, 4096);

    u32 core = 0;
    if (cz_mbox_get_clock_rate(CZ_CLK_CORE, &core) == 0 && core && core < 250000000u)
        CZ_LOGW("unicam", "core clock %u MHz < 250 MHz: frames may be lost", core / 1000000u);
    int r = cz_mbox_set_domain_state(UC_DOMAIN, true);
    if (r < 0) {
        CZ_LOGE("unicam", "power domain on failed (%d)", r);
        free_buffers();
        return r;
    }
    u32 hz = 0;
    if ((r = cz_clk_set(CZ_CM_CAM1, 100000000u, &hz)) < 0) {
        CZ_LOGE("unicam", "cam1 clock failed (%d)", r);
        cz_mbox_set_domain_state(UC_DOMAIN, false);
        free_buffers();
        return r;
    }

    /* lane clocks: clock lane + data lanes */
    u32 v = 1;
    for (int i = 0; i < cfg->lanes; i++)
        v = v << 2 | 1;
    clk_gate(v);

    wr(CTRL, MEM);
    wr(ANA, AR | (7u << 4) | (7u << 8));          /* analogue on, in reset */
    cz_sleep_ms(1);
    wr(ANA, rd(ANA) & ~AR);
    wr(CTRL, rd(CTRL) | CPR);                      /* peripheral reset */
    wr(CTRL, rd(CTRL) & ~CPR);
    wr(CTRL, rd(CTRL) & ~CPE);
    v = rd(CTRL);
    v &= ~((1u << 3) | (1u << 5) | (0xFu << 8) | (0x1FFu << 12));   /* CPM, DCM, PFT, OET */
    v |= PFT(0xF) | OET(128);                      /* CSI-2, strobe mode */
    wr(CTRL, v);
    wr(IHWIN, 0);
    wr(IVWIN, 0);
    v = rd(PRI);
    v &= ~(0x3u << 16 | 0xFu << 12 | 0xFu << 8 | 0xFu << 4 | 0x3u << 1);
    v |= (0xEu << 8) | (8u << 4) | (2u << 1) | PE; /* AXI QoS as in Linux */
    wr(PRI, v);
    wr(ANA, rd(ANA) & ~DDL);
    u32 lci = cfg->height >> 2;
    if (lci < 128)
        lci = 128;
    wr(ICTL, FSIE | FEIE | IBOB | LCIE(lci));
    wr(STA, STA_MASK_ALL);
    wr(ISTA, FSI | FEI | LCI);
    wr(CLT, (rd(CLT) & ~0xFFFFu) | 2u | (6u << 8));            /* tclk_term_en, tclk_settle */
    wr(DLT, (rd(DLT) & ~0xFFFFFFu) | 2u | (6u << 8));          /* td_term_en, ths_settle, trx 0 */
    wr(CTRL, rd(CTRL) & ~SOE);
    wr(CMP0, PCE | GI | CPH | 1u);                 /* catch frame ends (DT 1) */
    wr(CLK, CLE | CLLPE | CLTRE | CLHSE);          /* continuous clock */
    v = DLE | DLLPE | DLTRE | DLHSE;
    wr(DAT0, v);
    wr(DAT1, cfg->lanes == 2 ? v : 0);
    wr(IBLS, cfg->stride);
    uc.cur = 0;
    uc.next = -1;
    uc.latest = -1;
    uc.reading = -1;
    program(0);
    wr(IPIPE, 0);                                  /* no unpack / pack */
    wr(IDI0, cfg->data_type);                      /* virtual channel 0 */
    wr(MISC, rd(MISC) | FL0 | FL1);
    if ((r = cz_irq_register(UC_IRQ, uc_isr, NULL)) < 0) {
        CZ_LOGE("unicam", "irq %d failed (%d)", UC_IRQ, r);
        unicam_stop();
        return r;
    }
    uc.running = true;
    wr(CTRL, rd(CTRL) | CPE);
    wr(ICTL, rd(ICTL) | LIP(1));                   /* load image pointers */
    CZ_LOGI("unicam", "CSI1 %u lanes, %ux%u stride %u, dt 0x%02x, lp clock %u Hz", cfg->lanes, cfg->width,
            cfg->height, cfg->stride, cfg->data_type, hz);
    return 0;
}

void unicam_stop(void)
{
    if (uc.running) {
        cz_irqflags_t f = cz_irq_save();
        uc.running = false;
        cz_irq_restore(f);
    }
    wr(ANA, rd(ANA) | DDL);
    wr(CTRL, rd(CTRL) | SOE);
    wr(DAT0, 0);
    wr(DAT1, 0);
    wr(CTRL, rd(CTRL) | CPR);
    cz_delay_us(60);
    wr(CTRL, rd(CTRL) & ~CPR);
    wr(CTRL, rd(CTRL) & ~CPE);
    wr(DCS, 0);
    wr(ICTL, 0);
    clk_gate(0);
    cz_irq_unregister(UC_IRQ);
    cz_clk_stop(CZ_CM_CAM1);
    cz_mbox_set_domain_state(UC_DOMAIN, false);
    cz_waitq_wake_all(&uc.wq);
    free_buffers();
    CZ_LOGI("unicam", "stopped: %u frames, %u errors, %u dropped", uc.frames, uc.errors, uc.dropped);
}

int unicam_get(cam_raw_t *raw, u32 after_seq, int timeout_ms)
{
    if (!uc.running)
        return -CZ_EIO;
    int r = cz_wait_event(&uc.wq, !uc.running || uc.latest_seq > after_seq, timeout_ms);
    if (r < 0)
        return r;
    cz_irqflags_t f = cz_irq_save();
    if (!uc.running || uc.latest < 0) {
        cz_irq_restore(f);
        return -CZ_EIO;
    }
    int b = uc.latest;
    uc.reading = b;
    raw->seq = uc.latest_seq;
    raw->time_us = uc.latest_time;
    cz_irq_restore(f);
    cz_dcache_invalidate(uc.buf[b], uc.size);      /* drop stale (speculative) lines */
    raw->data = uc.buf[b];
    raw->stride = uc.cfg.stride;
    raw->slot = b;
    raw->exposure_us = 0;
    raw->gain_x256 = 0;
    return 0;
}

void unicam_put(cam_raw_t *raw)
{
    (void)raw;
    cz_irqflags_t f = cz_irq_save();
    uc.reading = -1;
    cz_irq_restore(f);
}

void unicam_stats(u32 *frames, u32 *errors)
{
    *frames = uc.frames;
    *errors = uc.errors;
}
