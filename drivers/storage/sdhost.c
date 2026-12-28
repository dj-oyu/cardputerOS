/* BCM2835 "SDHOST" (MMCI0) controller at 0x3F202000 — the SD card slot of
 * the Cardputer Zero (GPIO48-53 ALT0).  Register sequences follow Linux
 * drivers/mmc/host/bcm2835.c (mainline) and bcm2835-sdhost.c (rpi tree):
 *   - SLOW_CARD always on, FIFO read/write thresholds 4 (silicon bug),
 *   - the firmware can own the clock divider (mailbox tag 0x00038042) so the
 *     SD clock stays right when the VPU core clock changes,
 *   - DMA (DREQ 13) leaves the tail of multi-block reads to PIO,
 *   - "hazardous sectors" (rpi bcm2835-sdhost.c): without CMD23 the
 *     controller may keep reading past the last requested block until CMD12
 *     arrives; when a multi-block read touches sector (capacity - 64) or
 *     (capacity - 32), the next data command must wait >= 250 us after its
 *     CMD12 (cards misbehave otherwise).  Same block arithmetic as the rpi
 *     driver (first = start, last = start + blocks, inclusive).
 *   - interrupt (IRQ 56), for the waits that take milliseconds:
 *       R1b commands (CMD12 after a multi-block write = the card programming
 *       flash, CMD7, ...): SDCMD_NEW_FLAG stays set until the card releases
 *       DAT0, so, as Linux does, the thread sleeps until SDHSTS_BUSY_IRPT
 *       and only then checks NEW_FLAG;
 *       end of a write (the card programs a single block ~1.5 ms on the
 *       Kioxia card): SDHCFG_BLOCK_IRPT_EN while waiting for the data state
 *       machine to come back to rest.
 *     Short waits (command response, DMA tail) spin and then poll.  The ISR
 *     acknowledges BUSY/BLOCK/SDIO (write-1-to-clear) and records them in
 *     sirq.seen, so the waiters check that as well as SDHSTS.  The conditions
 *     are always re-read from the hardware: the interrupt only says "look
 *     again", and a lost one costs at most SDH_SLICE_MS.  A line that keeps
 *     interrupting with nothing to acknowledge is switched off (polling).
 *     `sdinfo irq on|busy|off` switches at run time (A/B measurements).
 * (owner: drivers/storage)                                                  */
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <cz/soc.h>
#include <string.h>
#include "sd_priv.h"

#define SDHOST_BASE (CZ_PERIPH_BASE + 0x202000)
#define SDHOST_DATA_BUS CZ_PERIPH_BUS(0x202040)

#define SDCMD  0x00
#define SDARG  0x04
#define SDTOUT 0x08
#define SDCDIV 0x0c
#define SDRSP0 0x10
#define SDHSTS 0x20
#define SDVDD  0x30
#define SDEDM  0x34
#define SDHCFG 0x38
#define SDHBCT 0x3c
#define SDDATA 0x40
#define SDHBLC 0x50

#define SDCMD_NEW_FLAG      0x8000
#define SDCMD_FAIL_FLAG     0x4000
#define SDCMD_BUSYWAIT      0x0800
#define SDCMD_NO_RESPONSE   0x0400
#define SDCMD_LONG_RESPONSE 0x0200
#define SDCMD_WRITE_CMD     0x0080
#define SDCMD_READ_CMD      0x0040
#define SDCMD_CMD_MASK      0x003f

#define SDCDIV_MAX_CDIV     0x7ff

#define SDHSTS_BUSY_IRPT    0x400
#define SDHSTS_BLOCK_IRPT   0x200
#define SDHSTS_SDIO_IRPT    0x100
#define SDHSTS_REW_TIME_OUT 0x080
#define SDHSTS_CMD_TIME_OUT 0x040
#define SDHSTS_CRC16_ERROR  0x020
#define SDHSTS_CRC7_ERROR   0x010
#define SDHSTS_FIFO_ERROR   0x008
#define SDHSTS_DATA_FLAG    0x001
#define SDHSTS_CLEAR_MASK   0x7f8
#define SDHSTS_ERROR_MASK   (SDHSTS_CMD_TIME_OUT | SDHSTS_CRC16_ERROR | SDHSTS_REW_TIME_OUT | \
                             SDHSTS_FIFO_ERROR | SDHSTS_CRC7_ERROR)
#define SDHSTS_XFER_ERROR   (SDHSTS_CRC16_ERROR | SDHSTS_REW_TIME_OUT | SDHSTS_FIFO_ERROR)

#define SDHCFG_BUSY_IRPT_EN (1u << 10)
#define SDHCFG_BLOCK_IRPT_EN (1u << 8)
#define SDHCFG_SDIO_IRPT_EN (1u << 5)
#define SDHCFG_DATA_IRPT_EN (1u << 4)
#define SDHCFG_SLOW_CARD    (1u << 3)
#define SDHCFG_WIDE_EXT_BUS (1u << 2)
#define SDHCFG_WIDE_INT_BUS (1u << 1)

#define SDEDM_FORCE_DATA_MODE (1u << 19)
#define SDEDM_WRITE_THRESHOLD_SHIFT 9
#define SDEDM_READ_THRESHOLD_SHIFT 14
#define SDEDM_THRESHOLD_MASK 0x1f
#define SDEDM_FSM_MASK       0xf
#define SDEDM_FSM_IDENTMODE  0x0
#define SDEDM_FSM_DATAMODE   0x1
#define SDEDM_FSM_READWAIT   0x4
#define SDEDM_FSM_WRITESTART1 0xa
#define FIFO_THRESHOLD       4
#define FIFO_WORDS           16

#define MBOX_TAG_SET_SDHOST_CLOCK 0x00038042

#define DMA_MIN_BYTES 2048     /* below this PIO is as fast and needs no setup */

static inline u32 rd(u32 off) { return mmio_read32(SDHOST_BASE + off); }
static inline void wr(u32 off, u32 v) { mmio_write32(SDHOST_BASE + off, v); }

/* ---------------------------------------------------------------- interrupt */
#define SDHOST_IRQ      56                 /* GPU IRQ 56 (DT: <2 24>)        */
#define SDH_IRQ_BITS    (SDHSTS_BUSY_IRPT | SDHSTS_BLOCK_IRPT | SDHSTS_SDIO_IRPT)
#define SDH_SLICE_MS    4                  /* re-check if an interrupt is lost */
#define SDH_XFER_SLICE_MS 1                /* same, end of a data transfer   */
#define SDH_STORM       64                 /* empty interrupts in a row -> off */

static struct {
    cz_waitq_t   wq;
    volatile u32 seen;                     /* SDHSTS bits the ISR acknowledged */
    bool registered, enabled, use, block;
    u32  count, empty, storms;
} sirq = { .use = true, .block = true };

static void sdhost_isr(int irq, void *arg)
{
    (void)irq; (void)arg;
    u32 s = rd(SDHSTS);
    u32 b = s & SDH_IRQ_BITS;
    sirq.count++;
    if (b) {
        wr(SDHSTS, b);                     /* write 1 to clear (as Linux)    */
        sirq.seen |= s;
        sirq.empty = 0;
        cz_waitq_wake_all(&sirq.wq);
        return;
    }
    if (++sirq.empty >= SDH_STORM) {       /* stuck line: poll from now on   */
        cz_irq_disable(SDHOST_IRQ);
        sirq.enabled = false;
        sirq.storms++;
        cz_waitq_wake_all(&sirq.wq);
    }
}

static void sdhost_irq_setup(void)
{
    if (!sirq.registered) {
        cz_waitq_init(&sirq.wq);
        wr(SDHSTS, SDHSTS_CLEAR_MASK);
        if (cz_irq_register(SDHOST_IRQ, sdhost_isr, NULL) == 0)
            sirq.registered = sirq.enabled = true;
        else
            CZ_LOGW("sdhost", "IRQ %d unavailable: polling", SDHOST_IRQ);
    }
}

void sd_host_irq_info(sd_irq_info_t *o)
{
    o->irq = SDHOST_IRQ;
    o->registered = sirq.registered;
    o->enabled = sirq.enabled;
    o->use = sirq.use;
    o->block = sirq.block;
    o->count = sirq.count;
    o->empty = sirq.empty;
    o->storms = sirq.storms;
}

void sd_host_irq_use(int mode)
{
    bool on = mode > 0;
    sirq.use = on;
    sirq.block = mode > 1;
    if (on && sirq.registered && !sirq.enabled) {   /* also re-arms after a storm */
        sirq.empty = 0;
        sirq.enabled = true;
        cz_irq_enable(SDHOST_IRQ);
    }
}

/* Status bits of the current command: what the ISR took plus the register. */
static inline u32 hsts_now(void) { return rd(SDHSTS) | sirq.seen; }

/* Clear the status (and what the ISR recorded) before a new command. */
static void hsts_clear(void)
{
    cz_irqflags_t f = cz_irq_save();
    u32 hsts = rd(SDHSTS);
    if (hsts & SDHSTS_CLEAR_MASK)
        wr(SDHSTS, hsts & SDHSTS_CLEAR_MASK);
    sirq.seen = 0;
    cz_irq_restore(f);
}

static bool cmd_idle(void *a) { (void)a; return !(rd(SDCMD) & SDCMD_NEW_FLAG); }
static bool busy_done(void *a) { (void)a; return (hsts_now() & (SDHSTS_BUSY_IRPT | SDHSTS_ERROR_MASK)) != 0; }

static inline bool irq_usable(void) { return sirq.enabled && sirq.use && !cz_in_irq(); }

static bool wait_busy(u32 timeout_us)
{
    if (irq_usable())
        return sd_wait_irq(SDW_BUSY, busy_done, NULL, timeout_us, &sirq.wq, SDH_SLICE_MS);
    return sd_wait_at(SDW_BUSY, busy_done, NULL, timeout_us);
}

static void kick_fsm(void)
{
    u32 edm = rd(SDEDM);
    u32 fsm = edm & SDEDM_FSM_MASK;
    if (fsm == SDEDM_FSM_READWAIT || fsm == SDEDM_FSM_WRITESTART1)
        wr(SDEDM, edm | SDEDM_FORCE_DATA_MODE);
}

static void drain_fifo(void)
{
    for (int i = 0; i < 64; i++) {
        if (!((rd(SDEDM) >> 4) & 0x1f))
            break;
        (void)rd(SDDATA);
    }
}

static void write_clock(sd_host_t *h, u32 cdiv)
{
    if (!h->fw_clock)
        wr(SDCDIV, cdiv);
}

/* Soft recovery: abort the command state machine, clear status, empty the
 * FIFO and restore configuration (no power cycle — the card keeps its RCA). */
static void sdhost_reset_lines(sd_host_t *h)
{
    wr(SDCMD, 0);
    wr(SDARG, 0);
    kick_fsm();
    drain_fifo();
    wr(SDHSTS, SDHSTS_CLEAR_MASK);
    wr(SDHBCT, 0);
    wr(SDHBLC, 0);
    wr(SDHCFG, h->hcfg);
    write_clock(h, h->cdiv);
}

static void reset_internal(sd_host_t *h)
{
    wr(SDVDD, 0);
    wr(SDCMD, 0);
    wr(SDARG, 0);
    wr(SDTOUT, 0xf00000);
    write_clock(h, 0);
    wr(SDHSTS, SDHSTS_CLEAR_MASK);
    wr(SDHCFG, 0);
    wr(SDHBCT, 0);
    wr(SDHBLC, 0);
    u32 edm = rd(SDEDM);
    edm &= ~((SDEDM_THRESHOLD_MASK << SDEDM_READ_THRESHOLD_SHIFT) |
             (SDEDM_THRESHOLD_MASK << SDEDM_WRITE_THRESHOLD_SHIFT));
    edm |= (FIFO_THRESHOLD << SDEDM_READ_THRESHOLD_SHIFT) |
           (FIFO_THRESHOLD << SDEDM_WRITE_THRESHOLD_SHIFT);
    wr(SDEDM, edm);
    cz_sleep_ms(cz_platform() == CZ_PLATFORM_HW ? 20 : 1);
    wr(SDVDD, 1);
    cz_sleep_ms(cz_platform() == CZ_PLATFORM_HW ? 20 : 1);
    wr(SDHCFG, h->hcfg);
    write_clock(h, h->cdiv);
}

static u32 sdhost_set_clock(sd_host_t *h, u32 hz)
{
    u32 actual;
    if (h->fw_clock) {
        u32 v[3] = { hz, 0, 0 };
        actual = hz;
        if (sd_mbox_call(MBOX_TAG_SET_SDHOST_CLOCK, v, 3) == 0)
            actual = CZ_MAX(v[1], v[2]) ? CZ_MAX(v[1], v[2]) : hz;
    } else {
        u32 div = h->base_clk / hz;
        if (div < 2)
            div = 2;
        if (h->base_clk / div > hz)
            div++;
        div -= 2;
        if (div > SDCDIV_MAX_CDIV)
            div = SDCDIV_MAX_CDIV;
        actual = h->base_clk / (div + 2);
        h->cdiv = div;
        if (!h->gated)
            wr(SDCDIV, div);
    }
    h->clock = actual;
    wr(SDTOUT, actual / 2);            /* data timeout: 500 ms */
    return actual;
}

static void sdhost_gate(sd_host_t *h, bool on)
{
    if (h->fw_clock) {
        /* The firmware rewrites the divider on core clock changes, so we
         * must not slow it ourselves; SDHOST cannot stop its clock anyway. */
        h->gated = false;
        return;
    }
    h->gated = !on;
    wr(SDCDIV, on ? h->cdiv : SDCDIV_MAX_CDIV);
}

static void sdhost_set_bus_width(sd_host_t *h, int bits)
{
    h->width = bits;
    h->hcfg &= ~SDHCFG_WIDE_EXT_BUS;
    if (bits == 4)
        h->hcfg |= SDHCFG_WIDE_EXT_BUS;
    wr(SDHCFG, h->hcfg);
}

static void sdhost_set_high_speed(sd_host_t *h, bool on) { (void)h; (void)on; }

static int sdhost_init(sd_host_t *h)
{
    /* Pins: CLK (48) no pull, CMD + DAT0-3 pull-up, ALT0 = SDHOST.  In
     * QEMU this also routes the emulated card to this controller.          */
    for (unsigned pin = 48; pin <= 53; pin++) {
        sd_gpio_pull(pin, pin == 48 ? CZ_PULL_NONE : CZ_PULL_UP);
        sd_gpio_fsel(pin, CZ_GPIO_ALT0);
    }
    u32 core = 0;
    if (sd_mbox_get_clock(CZ_CLK_CORE, &core) != 0 || core < 50000000)
        core = 250000000;
    h->base_clk = core;
    h->fw_clock = false;
    if (cz_platform() == CZ_PLATFORM_HW) {
        u32 v[3] = { 0, ~0u, ~0u };
        if (sd_mbox_call(MBOX_TAG_SET_SDHOST_CLOCK, v, 3) == 0 && v[1] != ~0u)
            h->fw_clock = true;
    }
    h->gated = false;
    h->width = 1;
    h->cdiv = SDCDIV_MAX_CDIV;
    h->hcfg = SDHCFG_BUSY_IRPT_EN | SDHCFG_WIDE_INT_BUS | SDHCFG_SLOW_CARD;
    reset_internal(h);
    sdhost_irq_setup();
    sdhost_set_clock(h, 400000);
    static bool told;                  /* once: this runs for every look into an empty slot */
    if (!told)
        CZ_LOGI("sdhost", "core clock %u Hz, divider set by %s", (unsigned)core,
                h->fw_clock ? "the firmware (SET_SDHOST_CLOCK)" : "the driver");
    told = true;
    return 0;
}

static void sdhost_shutdown(sd_host_t *h)
{
    sdhost_reset_lines(h);
    write_clock(h, SDCDIV_MAX_CDIV);
    wr(SDVDD, 0);
}

/* ---------------------------------------------------------------- data */
static inline void put_word(u8 *p, u32 w) { __builtin_memcpy(p, &w, 4); }
static inline u32 get_word(const u8 *p) { u32 w; __builtin_memcpy(&w, p, 4); return w; }

static int pio_xfer(u8 *buf, size_t bytes, bool read, u32 timeout_us)
{
    u64 t0 = cz_time_us(), progress = t0;
    size_t words = bytes / 4;
    bool slept = false;
    while (words) {
        u32 edm = rd(SDEDM);
        u32 level = (edm >> 4) & 0x1f;
        u32 avail = read ? level : (level >= FIFO_WORDS ? 0 : FIFO_WORDS - level);
        if (!avail) {
            u32 hsts = rd(SDHSTS);
            if (hsts & (SDHSTS_XFER_ERROR | SDHSTS_CMD_TIME_OUT)) {
                CZ_LOGD("sdhost", "PIO %s error hsts %03x edm %08x", read ? "read" : "write",
                        (unsigned)hsts, (unsigned)edm);
                return (hsts & SDHSTS_REW_TIME_OUT) ? -CZ_ETIMEDOUT : -CZ_EIO;
            }
            u64 now = cz_time_us();
            if (now - t0 > timeout_us) {
                CZ_LOGD("sdhost", "PIO %s timeout edm %08x", read ? "read" : "write", (unsigned)edm);
                return -CZ_ETIMEDOUT;
            }
            if (now - progress > 100) {
                slept = true;
                sd_wstats[SDW_PIO].sleeps++;
                cz_sleep_us(50);       /* card access latency: let others run */
            }
            continue;
        }
        progress = cz_time_us();
        if (avail > words)
            avail = (u32)words;
        words -= avail;
        if (read) {
            while (avail--) {
                put_word(buf, rd(SDDATA));
                buf += 4;
            }
        } else {
            while (avail--) {
                wr(SDDATA, get_word(buf));
                buf += 4;
            }
        }
    }
    sd_wstat_note(SDW_PIO, t0, slept);
    return 0;
}

/* The data state machine back at rest (the alternate idle state is left
 * with FORCE_DATA_MODE, as Linux does). */
static bool xfer_idle(void *a)
{
    u32 alt_idle = *(const bool *)a ? SDEDM_FSM_READWAIT : SDEDM_FSM_WRITESTART1;
    u32 edm = rd(SDEDM);
    u32 fsm = edm & SDEDM_FSM_MASK;
    if (fsm == SDEDM_FSM_IDENTMODE || fsm == SDEDM_FSM_DATAMODE)
        return true;
    if (fsm == alt_idle) {
        wr(SDEDM, edm | SDEDM_FORCE_DATA_MODE);
        return true;
    }
    return false;
}

static int wait_transfer_complete(sd_host_t *h, bool read, u32 timeout_us)
{
    bool ok;
    if (irq_usable() && sirq.block) {
        wr(SDHCFG, h->hcfg | SDHCFG_BLOCK_IRPT_EN);       /* wake on the block end */
        ok = sd_wait_irq(SDW_XFER, xfer_idle, &read, timeout_us, &sirq.wq, SDH_XFER_SLICE_MS);
        wr(SDHCFG, h->hcfg);
    } else {
        ok = sd_wait_at(SDW_XFER, xfer_idle, &read, timeout_us);
    }
    if (!ok) {
        CZ_LOGD("sdhost", "transfer complete timeout edm %08x", (unsigned)rd(SDEDM));
        return -CZ_ETIMEDOUT;
    }
    u32 hsts = rd(SDHSTS);
    if (hsts & SDHSTS_XFER_ERROR) {
        wr(SDHSTS, hsts & SDHSTS_CLEAR_MASK);
        return -CZ_EIO;
    }
    return 0;
}

static int data_phase(sd_host_t *h, sd_cmd_t *c)
{
    bool read = c->data == SD_DATA_READ;
    size_t len = (size_t)c->blksz * c->blocks;
    u32 tmo = (u32)(c->timeout_ms ? c->timeout_ms : 500) * 1000;
    u8 *buf = c->buf;
    int r = -CZ_ENOSYS;

    if (h->use_dma && len >= DMA_MIN_BYTES && c->blksz == 512) {
        /* The FIFO's DREQ is unreliable for the last words of multi-block
         * reads: DMA all but the final block, then fetch it with PIO.      */
        size_t dlen = (read && c->blocks > 1) ? len - c->blksz : len;
        r = sd_dma_xfer(CZ_DREQ_SDHOST, SDHOST_DATA_BUS, buf, dlen, read, tmo);
        if (r == 0 && dlen < len)
            r = pio_xfer(buf + dlen, len - dlen, read, tmo);
        if (r == -CZ_ETIMEDOUT && !(rd(SDHSTS) & SDHSTS_ERROR_MASK)) {
            /* engine did not move: do not trust it again */
            sd_dma_disable();
            h->use_dma = false;
        }
        if (r == -CZ_ENOSYS || r == -CZ_ENOMEM)
            r = pio_xfer(buf, len, read, tmo);
    } else {
        r = pio_xfer(buf, len, read, tmo);
    }
    return r;
}

/* ---------------------------------------------------------------- commands */
#define HAZARD_STOP_DELAY_US 250

static bool hazardous_read(const sd_host_t *h, const sd_cmd_t *c)
{
    u64 first = h->byte_addr ? c->arg / 512u : c->arg;
    u64 last = first + c->blocks;             /* includes the run-on block */
    u64 s64 = h->card_blocks - 64, s32 = h->card_blocks - 32;
    return (last >= s64 && first <= s64) || (last >= s32 && first <= s32);
}

static int sdhost_cmd(sd_host_t *h, sd_cmd_t *c)
{
    if (!sd_wait_at(SDW_CMD, cmd_idle, NULL, 100000)) {
        CZ_LOGD("sdhost", "previous command never completed");
        sdhost_reset_lines(h);
    }
    hsts_clear();
    u32 hsts;

    u32 this_stop_delay = 0;
    if (c->data) {
        if (h->stop_delay_us) {
            u64 since = cz_time_us() - h->stop_us;
            if (since < h->stop_delay_us)
                cz_delay_us((u32)(h->stop_delay_us - since));
            h->stop_delay_us = 0;
        }
        if (c->data == SD_DATA_READ && c->blocks > 1 && c->stop && h->card_blocks > 64)
            this_stop_delay = hazardous_read(h, c) ? HAZARD_STOP_DELAY_US : 0;
        wr(SDHBCT, c->blksz);
        wr(SDHBLC, c->blocks);
    }
    wr(SDARG, c->arg);
    u32 sdcmd = c->idx & SDCMD_CMD_MASK;
    switch (c->rsp) {
    case SD_RSP_NONE: sdcmd |= SDCMD_NO_RESPONSE; break;
    case SD_RSP_R2:   sdcmd |= SDCMD_LONG_RESPONSE; break;
    case SD_RSP_R1B:  sdcmd |= SDCMD_BUSYWAIT; break;
    default: break;
    }
    if (c->data == SD_DATA_READ)
        sdcmd |= SDCMD_READ_CMD;
    else if (c->data == SD_DATA_WRITE)
        sdcmd |= SDCMD_WRITE_CMD;
    wr(SDCMD, sdcmd | SDCMD_NEW_FLAG);

    /* R1b: NEW_FLAG clears only when the card ends its busy signal, which
     * raises BUSY_IRPT: sleep on that first (a failed command sets an error
     * bit instead, which ends the wait too). */
    if (c->rsp == SD_RSP_R1B && irq_usable()) {
        u32 tmo = (u32)(c->timeout_ms ? c->timeout_ms : 1000) * 1000;
        (void)wait_busy(tmo);
    }
    if (!sd_wait_at(SDW_CMD, cmd_idle, NULL, 100000)) {
        CZ_LOGD("sdhost", "CMD%u never completed", c->idx);
        sdhost_reset_lines(h);
        return -CZ_ETIMEDOUT;
    }
    sdcmd = rd(SDCMD);
    if (sdcmd & SDCMD_FAIL_FLAG) {
        hsts = hsts_now();
        wr(SDHSTS, SDHSTS_ERROR_MASK);
        /* R3 (OCR) carries no valid CRC: a CRC7 error there is expected. */
        if (!((hsts & SDHSTS_CRC7_ERROR) && c->rsp == SD_RSP_R3)) {
            kick_fsm();
            if (c->data)
                sdhost_reset_lines(h);
            return (hsts & SDHSTS_CMD_TIME_OUT) ? -CZ_ETIMEDOUT : -CZ_EIO;
        }
    }
    if (c->rsp == SD_RSP_R2) {
        for (int i = 0; i < 4; i++)
            c->resp[i] = rd(SDRSP0 + 4 * i);
    } else if (c->rsp != SD_RSP_NONE) {
        c->resp[0] = rd(SDRSP0);
    }

    if (c->rsp == SD_RSP_R1B) {
        u32 tmo = (u32)(c->timeout_ms ? c->timeout_ms : 1000) * 1000;
        if (!wait_busy(tmo))
            return -CZ_ETIMEDOUT;
        hsts = hsts_now();
        wr(SDHSTS, SDHSTS_BUSY_IRPT);
        if (hsts & SDHSTS_ERROR_MASK) {
            wr(SDHSTS, SDHSTS_ERROR_MASK);
            return -CZ_EIO;
        }
    }

    if (!c->data)
        return 0;

    int r = data_phase(h, c);
    bool read = c->data == SD_DATA_READ;
    if (c->blocks > 1 && c->stop) {
        sd_cmd_t stop = { .idx = 12, .rsp = SD_RSP_R1B, .timeout_ms = read ? 100 : 1000 };
        if (r == 0) {
            /* make sure the last block left the FIFO before stopping */
            if (!read)
                r = wait_transfer_complete(h, false, 500000);
        } else {
            kick_fsm();
            drain_fifo();
        }
        int rs = sdhost_cmd(h, &stop);
        if (this_stop_delay) {
            h->stop_us = cz_time_us();
            h->stop_delay_us = this_stop_delay;
        }
        if (r == 0)
            r = rs;
    } else if (r == 0) {
        r = wait_transfer_complete(h, read, 500000);
    }
    if (r) {
        kick_fsm();
        drain_fifo();
        wr(SDHSTS, SDHSTS_CLEAR_MASK);
    }
    return r;
}

const sd_host_ops_t cz_sdhost_ops = {
    .name = "sdhost",
    .init = sdhost_init,
    .shutdown = sdhost_shutdown,
    .cmd = sdhost_cmd,
    .set_clock = sdhost_set_clock,
    .set_bus_width = sdhost_set_bus_width,
    .set_high_speed = sdhost_set_high_speed,
    .gate = sdhost_gate,
    .reset_lines = sdhost_reset_lines,
};
