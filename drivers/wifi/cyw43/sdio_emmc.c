/* SDIO host driver for the Arasan SDHCI ("EMMC", 0x3F300000) of the
 * BCM2837 / RP3A0, connected to the CYW43436 WiFi chip on GPIO34-39 ALT3.
 *
 * Hardware only.  Data is moved by PIO through the 32-bit DATA port (the
 * transfers are short: control frames, Ethernet frames, 64/512 byte blocks).
 * Only the SDIO card interrupt (DAT1) raises a CPU interrupt; command and
 * data completion are short and polled with a timeout.
 *
 * Callers serialise access (cyw43 bus mutex).  Written from the SD Host
 * Controller simplified spec v3 and the BCM2835 peripherals datasheet. */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mmio.h>
#include <cz/soc.h>
#include <string.h>
#include "cyw43_sdio.h"

#define EMMC_BASE   (CZ_PERIPH_BASE + 0x300000)

/* registers */
#define R_ARG2       0x00
#define R_BLKSIZECNT 0x04
#define R_ARG1       0x08
#define R_CMDTM      0x0C
#define R_RESP0      0x10
#define R_DATA       0x20
#define R_STATUS     0x24
#define R_CONTROL0   0x28
#define R_CONTROL1   0x2C
#define R_INTERRUPT  0x30
#define R_IRPT_MASK  0x34
#define R_IRPT_EN    0x38
#define R_CONTROL2   0x3C
#define R_SLOTISR    0xFC

/* CMDTM */
#define CMD_ISDATA    (1u << 21)
#define CMD_IXCHK     (1u << 20)
#define CMD_CRCCHK    (1u << 19)
#define CMD_RSP_NONE  (0u << 16)
#define CMD_RSP_136   (1u << 16)
#define CMD_RSP_48    (2u << 16)
#define CMD_RSP_48B   (3u << 16)
#define TM_MULTI      (1u << 5)
#define TM_READ       (1u << 4)
#define TM_BLKCNT_EN  (1u << 1)

/* STATUS */
#define ST_CMD_INHIBIT (1u << 0)
#define ST_DAT_INHIBIT (1u << 1)

/* CONTROL0 */
#define C0_DWIDTH4    (1u << 1)
#define C0_HISPEED    (1u << 2)

/* CONTROL1 */
#define C1_CLK_INTLEN (1u << 0)
#define C1_CLK_STABLE (1u << 1)
#define C1_CLK_EN     (1u << 2)
#define C1_DTO_SHIFT  16
#define C1_SRST_HC    (1u << 24)
#define C1_SRST_CMD   (1u << 25)
#define C1_SRST_DATA  (1u << 26)

/* INTERRUPT */
#define INT_CMD_DONE  (1u << 0)
#define INT_DATA_DONE (1u << 1)
#define INT_WRITE_RDY (1u << 4)
#define INT_READ_RDY  (1u << 5)
#define INT_CARD      (1u << 8)
#define INT_ERR       (1u << 15)
#define INT_ERR_MASK  0xFFFF8000u

#define CMD_TIMEOUT_US   100000
#define DATA_TIMEOUT_US  500000

int cz_wifi_sdio_debug;

static u32 base_hz;           /* EMMC reference clock */
static u32 cur_hz;            /* SD clock */
static bool irq_registered;
static volatile bool card_fired, card_kicked;
static volatile u32 card_irqs;             /* card interrupts taken by emmc_isr */
static cz_waitq_t card_wq = CZ_WAITQ_INIT(card_wq);

static inline u32 rd(u32 reg) { return mmio_read32(EMMC_BASE + reg); }

/* The Arasan block may drop register writes issued within a few SD clock
 * cycles of each other; at identification speed (<= 400 kHz) wait 4 cycles. */
static void wr(u32 reg, u32 v)
{
    CZ_DSB();
    mmio_write32(EMMC_BASE + reg, v);
    if (cur_hz && cur_hz <= 400000)
        cz_delay_us(10);
    else
        cz_delay_us(1);
}

/* Spin until (INTERRUPT & mask) or an error, yielding after 1 ms. */
static u32 wait_int(u32 mask, u32 timeout_us)
{
    u64 t0 = cz_time_us(), spin_until = t0 + 1000;
    for (;;) {
        u32 i = rd(R_INTERRUPT);
        if (i & (mask | INT_ERR_MASK))
            return i;
        u64 now = cz_time_us();
        if (now - t0 > timeout_us)
            return 0;
        if (now > spin_until)
            cz_yield();
    }
}

static void reset_lines(u32 bits)
{
    wr(R_CONTROL1, rd(R_CONTROL1) | bits);
    u64 t0 = cz_time_us();
    while ((rd(R_CONTROL1) & bits) && cz_time_us() - t0 < 10000)
        ;
}

static void recover(const char *what, u32 cmd, u32 arg, u32 intr)
{
    if (cz_wifi_sdio_debug || !(intr & (1u << 16)))   /* command timeouts are normal while probing */
        CZ_LOGW("sdio", "%s CMD%u arg %08x intr %08x status %08x", what, cmd, arg, intr, rd(R_STATUS));
    wr(R_INTERRUPT, intr & ~INT_CARD);
    reset_lines(C1_SRST_CMD | C1_SRST_DATA);
    wr(R_INTERRUPT, 0xFFFFFFFFu & ~INT_CARD);
}

static u32 cmd_flags(u32 idx)
{
    switch (idx) {
    case 0:  return CMD_RSP_NONE;
    case 5:  return CMD_RSP_48;                               /* R4: no CRC / index */
    case 3:  return CMD_RSP_48 | CMD_CRCCHK | CMD_IXCHK;      /* R6 */
    case 7:  return CMD_RSP_48B | CMD_CRCCHK | CMD_IXCHK;     /* R1b */
    case 52: return CMD_RSP_48 | CMD_CRCCHK | CMD_IXCHK;      /* R5 */
    case 53: return CMD_RSP_48 | CMD_CRCCHK | CMD_IXCHK | CMD_ISDATA;
    default: return CMD_RSP_48 | CMD_CRCCHK | CMD_IXCHK;
    }
}

static int wait_idle(bool data)
{
    u32 m = ST_CMD_INHIBIT | (data ? ST_DAT_INHIBIT : 0);
    u64 t0 = cz_time_us();
    while (rd(R_STATUS) & m) {
        if (cz_time_us() - t0 > CMD_TIMEOUT_US) {
            CZ_LOGW("sdio", "bus stuck: status %08x", rd(R_STATUS));
            reset_lines(C1_SRST_CMD | C1_SRST_DATA);
            return -CZ_EBUSY;
        }
    }
    return 0;
}

/* Issue a command; for data commands the caller moves the data afterwards. */
static int issue(u32 idx, u32 arg, u32 extra, u32 *resp)
{
    u32 flags = cmd_flags(idx) | extra;
    int r = wait_idle((flags & CMD_ISDATA) || (flags & CMD_RSP_48B) == CMD_RSP_48B);
    if (r)
        return r;
    u32 stale = rd(R_INTERRUPT) & ~INT_CARD;
    if (stale)
        wr(R_INTERRUPT, stale);
    wr(R_ARG1, arg);
    wr(R_CMDTM, (idx << 24) | flags);
    u32 i = wait_int(INT_CMD_DONE, CMD_TIMEOUT_US);
    if ((i & (INT_CMD_DONE | INT_ERR_MASK)) != INT_CMD_DONE) {
        recover(i ? "cmd error" : "cmd timeout", idx, arg, i);
        return (i & (1u << 16)) || !i ? -CZ_ETIMEDOUT : -CZ_EIO;
    }
    wr(R_INTERRUPT, INT_CMD_DONE);
    if (resp)
        *resp = rd(R_RESP0);
    if ((flags & CMD_RSP_48B) == CMD_RSP_48B && !(flags & CMD_ISDATA)) {
        /* R1b (CMD7): transfer-complete marks the end of busy.  Plan 9's
         * emmc.c only warns when it never comes; Linux even sends CMD7 as R1.
         * So a missing DATA_DONE is not fatal once DAT0 is released. */
        i = wait_int(INT_DATA_DONE, DATA_TIMEOUT_US);
        if (i & INT_ERR_MASK) {
            recover("busy wait", idx, arg, i);
            return -CZ_EIO;
        }
        if (!(i & INT_DATA_DONE)) {
            CZ_LOGW("sdio", "CMD%u: no busy-end (status %08x), continuing", idx, rd(R_STATUS));
            if (rd(R_STATUS) & ST_DAT_INHIBIT)
                reset_lines(C1_SRST_DATA);
        }
        wr(R_INTERRUPT, INT_DATA_DONE);
    }
    return 0;
}

int sdio_cmd(u32 idx, u32 arg, u32 *resp)
{
    return issue(idx, arg, 0, resp);
}

#define R5_ERRORS 0xCB00u   /* CRC, illegal cmd, error, function number, out of range */

int sdio_read8(int fn, u32 addr, u8 *val)
{
    u32 resp = 0;
    int r = issue(52, ((u32)(fn & 7) << 28) | ((addr & 0x1FFFF) << 9), 0, &resp);
    if (r)
        return r;
    if (resp & R5_ERRORS) {
        CZ_LOGW("sdio", "CMD52 rd fn%d %05x: R5 %04x", fn, addr, resp & 0xFFFF);
        return -CZ_EIO;
    }
    *val = (u8)resp;
    return 0;
}

int sdio_write8(int fn, u32 addr, u8 val)
{
    u32 resp = 0;
    int r = -CZ_EIO;
    for (int retry = 0; retry < 3; retry++) {
        r = issue(52, (1u << 31) | ((u32)(fn & 7) << 28) | ((addr & 0x1FFFF) << 9) | val, 0, &resp);
        if (!r && !(resp & R5_ERRORS))
            return 0;
        if (!r)
            r = -CZ_EIO;
    }
    CZ_LOGW("sdio", "CMD52 wr fn%d %05x=%02x failed (%d, R5 %04x)", fn, addr, val, r, resp & 0xFFFF);
    return r;
}

/* Move nblk blocks through the DATA port. Returns 0 or the INTERRUPT value
 * that ended the transfer (0xFFFFFFFF on timeout). */
static u32 pio(bool write, u8 *buf, u32 blksz, u32 nblk)
{
    for (u32 b = 0; b < nblk; b++) {
        u32 want = write ? INT_WRITE_RDY : INT_READ_RDY;
        u32 i = wait_int(want, DATA_TIMEOUT_US);
        if ((i & (want | INT_ERR_MASK)) != want)
            return i ? i : 0xFFFFFFFFu;
        wr(R_INTERRUPT, want);
        u32 words = blksz / 4, rem = blksz & 3;
        if (write) {
            for (u32 w = 0; w < words; w++, buf += 4) {
                u32 v;
                memcpy(&v, buf, 4);
                mmio_write32(EMMC_BASE + R_DATA, v);
            }
            if (rem) {
                u32 v = 0;
                memcpy(&v, buf, rem);
                mmio_write32(EMMC_BASE + R_DATA, v);
                buf += rem;
            }
        } else {
            for (u32 w = 0; w < words; w++, buf += 4) {
                u32 v = mmio_read32(EMMC_BASE + R_DATA);
                memcpy(buf, &v, 4);
            }
            if (rem) {
                u32 v = mmio_read32(EMMC_BASE + R_DATA);
                memcpy(buf, &v, rem);
                buf += rem;
            }
        }
    }
    u32 i = wait_int(INT_DATA_DONE, DATA_TIMEOUT_US);
    if ((i & (INT_DATA_DONE | INT_ERR_MASK)) != INT_DATA_DONE)
        return i ? i : 0xFFFFFFFFu;
    wr(R_INTERRUPT, INT_DATA_DONE);
    return 0;
}

static int cmd53(bool write, int fn, u32 addr, bool incr, u8 *buf, bool block, u32 count, u32 blksz)
{
    u32 arg = (write ? 1u << 31 : 0) | ((u32)(fn & 7) << 28) | (block ? 1u << 27 : 0) |
              (incr ? 1u << 26 : 0) | ((addr & 0x1FFFF) << 9) | (count & 0x1FF);
    u32 nblk = block ? count : 1;
    u32 bsz = block ? blksz : (count ? count : 512);
    u32 tm = write ? 0 : TM_READ;
    if (nblk > 1)
        tm |= TM_MULTI | TM_BLKCNT_EN;
    int r = wait_idle(true);
    if (r)
        return r;
    wr(R_BLKSIZECNT, (nblk << 16) | bsz);
    u32 resp = 0;
    r = issue(53, arg, tm, &resp);
    if (r)
        return r;
    if (resp & R5_ERRORS) {
        CZ_LOGW("sdio", "CMD53 fn%d %05x: R5 %04x", fn, addr, resp & 0xFFFF);
        reset_lines(C1_SRST_DATA);
        return -CZ_EIO;
    }
    u32 e = pio(write, buf, bsz, nblk);
    if (e) {
        recover(write ? "CMD53 write" : "CMD53 read", 53, arg, e == 0xFFFFFFFFu ? 0 : e);
        return e == 0xFFFFFFFFu ? -CZ_ETIMEDOUT : -CZ_EIO;
    }
    if (cz_wifi_sdio_debug >= 2)
        CZ_LOGI("sdio", "CMD53 %c fn%d %05x %s%u x %u", write ? 'W' : 'R', fn, addr,
                block ? "blk " : "", nblk, bsz);
    return 0;
}

int sdio_rw_ext(bool write, int fn, u32 addr, bool incr, void *buf, size_t len, u32 blksz)
{
    u8 *p = buf;
    while (len) {
        u32 n;
        int r;
        if (blksz && len > blksz) {
            u32 nblk = (u32)(len / blksz);
            if (nblk > 511)
                nblk = 511;
            n = nblk * blksz;
            r = cmd53(write, fn, addr, incr, p, true, nblk, blksz);
        } else {
            n = (u32)len;                     /* byte mode: 1..512 bytes */
            if (n > 512)
                n = 512;
            r = cmd53(write, fn, addr, incr, p, false, n == 512 ? 0 : n, 0);
        }
        if (r)
            return r;
        p += n;
        len -= n;
        if (incr)
            addr += n;
    }
    return 0;
}

/* ---- clock / bus configuration -------------------------------------------- */
void sdio_host_set_clock(u32 hz)
{
    u32 c1 = rd(R_CONTROL1);
    wr(R_CONTROL1, c1 & ~C1_CLK_EN);
    u32 div = 0;                      /* 0 = undivided reference clock */
    if (hz < base_hz) {
        div = (base_hz + 2 * hz - 1) / (2 * hz);   /* round up: never faster than hz */
        if (div > 0x3FF)
            div = 0x3FF;
    }
    c1 &= ~(0xFFC0u | C1_CLK_EN | (0xFu << C1_DTO_SHIFT));
    c1 |= ((div & 0xFF) << 8) | (((div >> 8) & 3) << 6) | (0xEu << C1_DTO_SHIFT) | C1_CLK_INTLEN;
    wr(R_CONTROL1, c1);
    u64 t0 = cz_time_us();
    while (!(rd(R_CONTROL1) & C1_CLK_STABLE)) {
        if (cz_time_us() - t0 > 100000) {
            CZ_LOGE("sdio", "clock not stable (div %u)", div);
            break;
        }
    }
    wr(R_CONTROL1, c1 | C1_CLK_EN);
    cur_hz = div ? base_hz / (2 * div) : base_hz;
    cz_delay_us(100);
    if (cz_wifi_sdio_debug)
        CZ_LOGI("sdio", "clock %u Hz (base %u, div %u)", cur_hz, base_hz, div);
}

u32 sdio_host_clock(void) { return cur_hz; }

void sdio_host_set_bus_width4(bool on)
{
    u32 c0 = rd(R_CONTROL0);
    wr(R_CONTROL0, on ? (c0 | C0_DWIDTH4) : (c0 & ~C0_DWIDTH4));
}

void sdio_host_set_highspeed(bool on)
{
    u32 c0 = rd(R_CONTROL0);
    wr(R_CONTROL0, on ? (c0 | C0_HISPEED) : (c0 & ~C0_HISPEED));
}

/* ---- card interrupt -------------------------------------------------------- */
static void emmc_isr(int irq, void *arg)
{
    u32 i = mmio_read32(EMMC_BASE + R_INTERRUPT);
    u32 en = mmio_read32(EMMC_BASE + R_IRPT_EN);
    /* The card interrupt is level triggered: switch off both its signal
     * (IRPT_EN) and its status (IRPT_MASK = SDHCI "status enable") until the
     * thread has serviced the chip; sdio_cardirq_arm() turns them back on.
     * With the status left enabled, the controller latches DAT1 activity of
     * our own CMD53 transfers as a card interrupt, and the SDHCI card
     * interrupt status is not write-1-to-clear: an endless interrupt storm on
     * real hardware (Linux sdhci_enable_sdio_irq_nolock toggles both too). */
    mmio_write32(EMMC_BASE + R_IRPT_EN, en & ~INT_CARD & ~(i & ~INT_CARD));
    mmio_write32(EMMC_BASE + R_IRPT_MASK, mmio_read32(EMMC_BASE + R_IRPT_MASK) & ~INT_CARD);
    if (i & INT_CARD) {
        card_irqs++;
        card_fired = true;
        cz_waitq_wake_all(&card_wq);
    }
}

void sdio_cardirq_arm(void)
{
    card_fired = false;
    card_kicked = false;
    /* Drop a stale card-interrupt status before unmasking (Plan 9 emmc.c
     * sdiocardintr() writes Cardintr first): if the BCM2835 Arasan latches
     * it, the IRQ would otherwise re-fire at once although the chip already
     * released DAT1.  A still-pending interrupt is seen again immediately. */
    wr(R_INTERRUPT, INT_CARD);
    wr(R_IRPT_MASK, rd(R_IRPT_MASK) | INT_CARD);       /* status on: set again if DAT1 is low */
    if (irq_registered)
        wr(R_IRPT_EN, rd(R_IRPT_EN) | INT_CARD);
}

bool sdio_cardirq_pending(void)
{
    return card_fired || (rd(R_INTERRUPT) & INT_CARD);
}

int sdio_cardirq_wait(int timeout_ms)
{
    return cz_wait_event(&card_wq, card_fired || card_kicked, timeout_ms);
}

u32 sdio_cardirq_count(void) { return card_irqs; }

void sdio_cardirq_kick(void)
{
    card_kicked = true;
    cz_waitq_wake_all(&card_wq);
}

/* ---- init / shutdown --------------------------------------------------------- */
int sdio_host_init(u32 init_hz)
{
    /* Route EMMC to the WiFi chip: CLK without pull, CMD/DAT0-3 pull-up. */
    for (unsigned pin = CZ_GPIO_WL_SDIO_FIRST; pin < CZ_GPIO_WL_SDIO_FIRST + 6; pin++) {
        cz_gpio_fsel(pin, CZ_GPIO_ALT3);
        cz_gpio_pull(pin, pin == CZ_GPIO_WL_SDIO_FIRST ? CZ_PULL_NONE : CZ_PULL_UP);
    }
    base_hz = 0;
    if (cz_mbox_get_clock_rate(CZ_CLK_EMMC, &base_hz) < 0 || base_hz < 1000000) {
        /* Over-estimating the reference only makes the SD clock slower. */
        base_hz = 250000000;
        CZ_LOGW("sdio", "EMMC clock unknown, assuming %u Hz", base_hz);
    }
    cur_hz = 0;
    wr(R_CONTROL1, C1_SRST_HC);
    u64 t0 = cz_time_us();
    while (rd(R_CONTROL1) & C1_SRST_HC) {
        if (cz_time_us() - t0 > 100000) {
            CZ_LOGE("sdio", "controller reset timeout");
            return -CZ_EIO;
        }
    }
    wr(R_CONTROL0, 0);
    wr(R_CONTROL2, 0);
    u32 ver = rd(R_SLOTISR) >> 16;
    CZ_LOGI("sdio", "Arasan SDHCI vendor %02x spec %02x, ref clock %u Hz", ver >> 8, ver & 0xFF, base_hz);
    sdio_host_set_clock(init_hz);
    wr(R_IRPT_EN, 0);
    wr(R_IRPT_MASK, 0xFFFFFFFFu & ~INT_CARD);   /* card interrupt status: only while armed */
    wr(R_INTERRUPT, 0xFFFFFFFFu);
    if (!irq_registered) {
        if (cz_irq_register(CZ_IRQ_EMMC, emmc_isr, NULL) == 0)
            irq_registered = true;
        else
            CZ_LOGW("sdio", "no EMMC IRQ: falling back to polling");
    }
    return 0;
}

void sdio_host_shutdown(void)
{
    if (irq_registered) {
        cz_irq_unregister(CZ_IRQ_EMMC);
        irq_registered = false;
    }
    wr(R_IRPT_EN, 0);
    wr(R_INTERRUPT, 0xFFFFFFFFu);
    wr(R_CONTROL0, 0);
    wr(R_CONTROL1, 0);                     /* internal + SD clocks off */
    cur_hz = 0;
    /* Pins: inputs with pull-down so the unpowered chip is not back-fed. */
    for (unsigned pin = CZ_GPIO_WL_SDIO_FIRST; pin < CZ_GPIO_WL_SDIO_FIRST + 6; pin++) {
        cz_gpio_fsel(pin, CZ_GPIO_IN);
        cz_gpio_pull(pin, CZ_PULL_DOWN);
    }
    card_kicked = true;
    cz_waitq_wake_all(&card_wq);
}

void sdio_host_dump(void)
{
    CZ_LOGI("sdio", "C0 %08x C1 %08x C2 %08x ST %08x INT %08x MASK %08x EN %08x BLK %08x clk %u",
            rd(R_CONTROL0), rd(R_CONTROL1), rd(R_CONTROL2), rd(R_STATUS), rd(R_INTERRUPT),
            rd(R_IRPT_MASK), rd(R_IRPT_EN), rd(R_BLKSIZECNT), cur_hz);
}
