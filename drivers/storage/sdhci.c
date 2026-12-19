/* Arasan SDHCI ("EMMC") controller at 0x3F300000 used as an SD card host.
 *
 * On the Cardputer Zero this controller drives the CYW43436 WiFi (SDIO on
 * GPIO34-39, drivers/wifi), so the SD card normally uses SDHOST.  In QEMU
 * raspi3ap the emulated card is routed to SDHCI when GPIO48-53 are inputs
 * (QEMU's bcm2835_gpio sd-bus switch), which lets us test this path.
 * On hardware GPIO48-53 ALT3 would select it (not used by default).
 *
 * BCM2835 quirks honoured: 32-bit register accesses only, a short delay
 * between register writes while the card clock is <= 400 kHz (Linux
 * sdhci-iproc), no SDHCI DMA (the BCM DMA engine with DREQ 11 is used).
 * (owner: drivers/storage)                                                  */
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <cz/soc.h>
#include <string.h>
#include "sd_priv.h"

#define EMMC_BASE      (CZ_PERIPH_BASE + 0x300000)
#define EMMC_DATA_BUS  CZ_PERIPH_BUS(0x300020)

#define BLKSIZECNT  0x04
#define ARG1        0x08
#define CMDTM       0x0C
#define RESP0       0x10
#define DATA        0x20
#define STATUS      0x24
#define CONTROL0    0x28
#define CONTROL1    0x2C
#define INTERRUPT   0x30
#define IRPT_MASK   0x34
#define IRPT_EN     0x38
#define CONTROL2    0x3C
#define CAPS        0x40
#define SLOTISR_VER 0xFC

/* CMDTM */
#define TM_BLKCNT_EN   (1u << 1)
#define TM_AUTO_CMD12  (1u << 2)
#define TM_DAT_DIR     (1u << 4)    /* 1 = card -> host */
#define TM_MULTI_BLOCK (1u << 5)
#define CMD_RSPNS_NONE (0u << 16)
#define CMD_RSPNS_136  (1u << 16)
#define CMD_RSPNS_48   (2u << 16)
#define CMD_RSPNS_48B  (3u << 16)
#define CMD_CRCCHK_EN  (1u << 19)
#define CMD_IXCHK_EN   (1u << 20)
#define CMD_ISDATA     (1u << 21)
#define CMD_INDEX(x)   ((u32)(x) << 24)

/* STATUS */
#define ST_CMD_INHIBIT (1u << 0)
#define ST_DAT_INHIBIT (1u << 1)

/* CONTROL0 */
#define C0_HCTL_DWIDTH (1u << 1)
#define C0_HCTL_HS_EN  (1u << 2)
#define C0_POWER_33V   (0xFu << 8)  /* bus power on, 3.3 V */

/* CONTROL1 */
#define C1_CLK_INTLEN  (1u << 0)
#define C1_CLK_STABLE  (1u << 1)
#define C1_CLK_EN      (1u << 2)
#define C1_CLK_FREQ_MASK 0xFFC0u
#define C1_TOUNIT_MASK (0xFu << 16)
#define C1_TOUNIT_MAX  (0xEu << 16)
#define C1_SRST_HC     (1u << 24)
#define C1_SRST_CMD    (1u << 25)
#define C1_SRST_DATA   (1u << 26)

/* INTERRUPT */
#define INT_CMD_DONE   (1u << 0)
#define INT_DATA_DONE  (1u << 1)
#define INT_WRITE_RDY  (1u << 4)
#define INT_READ_RDY   (1u << 5)
#define INT_ERR        (1u << 15)
#define INT_CTO_ERR    (1u << 16)
#define INT_DTO_ERR    (1u << 20)
#define INT_ERR_MASK   0x017F8000u
#define INT_ENABLE     (0x017F0000u | INT_CMD_DONE | INT_DATA_DONE | INT_WRITE_RDY | INT_READ_RDY)

#define DMA_MIN_BYTES 2048

static u32 write_delay_us;

static inline u32 rd(u32 off) { return mmio_read32(EMMC_BASE + off); }
static inline void wr(u32 off, u32 v)
{
    mmio_write32(EMMC_BASE + off, v);
    if (write_delay_us)
        cz_delay_us(write_delay_us);
}

typedef struct { u32 mask; } irq_wait_t;
static bool irq_any(void *a) { return (rd(INTERRUPT) & ((irq_wait_t *)a)->mask) != 0; }
static bool not_inhibited(void *a) { return (rd(STATUS) & *(u32 *)a) == 0; }
static bool c1_bits_clear(void *a) { return (rd(CONTROL1) & *(u32 *)a) == 0; }
static bool clk_stable(void *a) { (void)a; return (rd(CONTROL1) & C1_CLK_STABLE) != 0; }

static void sdhci_reset_lines(sd_host_t *h)
{
    u32 bits = C1_SRST_CMD | C1_SRST_DATA;
    wr(CONTROL1, (h->clkctl & 0xFFFFFFu) | bits);
    sd_wait(c1_bits_clear, &bits, 100000);
    wr(INTERRUPT, 0xFFFFFFFFu);
}

static u32 sdhci_set_clock(sd_host_t *h, u32 hz)
{
    u32 base = h->base_clk, n, actual;
    if (hz >= base) {
        n = 0;
    } else {
        n = (base + 2 * hz - 1) / (2 * hz);
        if (n > 0x3FF)
            n = 0x3FF;
    }
    actual = n ? base / (2 * n) : base;
    u32 c1 = h->clkctl & ~(C1_CLK_EN | C1_CLK_FREQ_MASK | C1_TOUNIT_MASK);
    wr(CONTROL1, c1);                                   /* SD clock off */
    cz_delay_us(10);
    c1 |= ((n & 0xFF) << 8) | (((n >> 8) & 3) << 6) | C1_CLK_INTLEN | C1_TOUNIT_MAX;
    wr(CONTROL1, c1);
    if (!sd_wait(clk_stable, NULL, 100000))
        CZ_LOGW("sdhci", "clock not stable");
    if (!h->gated)
        c1 |= C1_CLK_EN;
    h->clkctl = c1 | C1_CLK_EN;
    wr(CONTROL1, c1);
    h->clock = actual;
    write_delay_us = actual <= 400000 ? (4000000 + actual - 1) / actual : 0;
    return actual;
}

static void sdhci_gate(sd_host_t *h, bool on)
{
    h->gated = !on;
    u32 c1 = h->clkctl & 0xFFFFFFu;
    wr(CONTROL1, on ? c1 : (c1 & ~C1_CLK_EN));
}

static void sdhci_set_bus_width(sd_host_t *h, int bits)
{
    h->width = bits;
    u32 c0 = rd(CONTROL0) & ~C0_HCTL_DWIDTH;
    if (bits == 4)
        c0 |= C0_HCTL_DWIDTH;
    wr(CONTROL0, c0);
}

static void sdhci_set_high_speed(sd_host_t *h, bool on)
{
    u32 c0 = rd(CONTROL0) & ~C0_HCTL_HS_EN;
    if (on)
        c0 |= C0_HCTL_HS_EN;
    wr(CONTROL0, c0);
}

static int sdhci_init(sd_host_t *h)
{
    /* Route the card: QEMU switches the sd-bus to SDHCI when GPIO48-53 are
     * all inputs; real silicon uses ALT3 on those pins.                    */
    for (unsigned pin = 48; pin <= 53; pin++) {
        if (cz_platform() == CZ_PLATFORM_HW) {
            sd_gpio_pull(pin, pin == 48 ? CZ_PULL_NONE : CZ_PULL_UP);
            sd_gpio_fsel(pin, CZ_GPIO_ALT3);
        } else {
            sd_gpio_fsel(pin, CZ_GPIO_IN);
        }
    }
    write_delay_us = 10;
    h->gated = false;
    h->width = 1;
    u32 bits = C1_SRST_HC;
    mmio_write32(EMMC_BASE + CONTROL1, C1_SRST_HC);
    if (!sd_wait(c1_bits_clear, &bits, 100000)) {
        CZ_LOGW("sdhci", "controller reset timeout");
        return -CZ_EIO;
    }
    u32 ver = rd(SLOTISR_VER);
    u32 caps = rd(CAPS);
    u32 base = 0;
    if (sd_mbox_get_clock(CZ_CLK_EMMC, &base) != 0 || base < 1000000) {
        base = ((caps >> 8) & 0xFF) * 1000000u;
        if (!base)
            base = 100000000;
    }
    h->base_clk = base;
    wr(CONTROL2, 0);
    wr(CONTROL0, C0_POWER_33V);
    wr(IRPT_EN, 0);                      /* polled: no IRQ signalling */
    wr(IRPT_MASK, INT_ENABLE);
    wr(INTERRUPT, 0xFFFFFFFFu);
    h->clkctl = 0;
    sdhci_set_clock(h, 400000);
    cz_sleep_ms(2);
    CZ_LOGD("sdhci", "version %08x caps %08x base clock %u Hz", (unsigned)ver, (unsigned)caps,
            (unsigned)base);
    return 0;
}

static void sdhci_shutdown(sd_host_t *h)
{
    wr(CONTROL1, 0);                     /* clocks off */
    wr(CONTROL0, 0);                     /* bus power off */
    h->clkctl = 0;
}

static int irq_wait(u32 mask, u32 timeout_us, u32 *out)
{
    irq_wait_t w = { mask | INT_ERR };
    bool ok = sd_wait(irq_any, &w, timeout_us);
    u32 irq = rd(INTERRUPT);
    *out = irq;
    if (irq & INT_ERR)
        return (irq & (INT_CTO_ERR | INT_DTO_ERR)) ? -CZ_ETIMEDOUT : -CZ_EIO;
    if (!ok)
        return -CZ_ETIMEDOUT;
    return 0;
}

static int pio_xfer(sd_cmd_t *c, u32 tmo)
{
    bool read = c->data == SD_DATA_READ;
    u8 *p = c->buf;
    u32 words = c->blksz / 4, irq;
    for (u32 b = 0; b < c->blocks; b++) {
        int r = irq_wait(read ? INT_READ_RDY : INT_WRITE_RDY, tmo, &irq);
        if (r)
            return r;
        wr(INTERRUPT, read ? INT_READ_RDY : INT_WRITE_RDY);
        if (read) {
            for (u32 i = 0; i < words; i++, p += 4) {
                u32 w = mmio_read32(EMMC_BASE + DATA);
                __builtin_memcpy(p, &w, 4);
            }
        } else {
            for (u32 i = 0; i < words; i++, p += 4) {
                u32 w;
                __builtin_memcpy(&w, p, 4);
                mmio_write32(EMMC_BASE + DATA, w);
            }
        }
    }
    return 0;
}

static int sdhci_cmd(sd_host_t *h, sd_cmd_t *c)
{
    u32 inhibit = ST_CMD_INHIBIT;
    if (c->data || c->rsp == SD_RSP_R1B)
        inhibit |= ST_DAT_INHIBIT;
    if (!sd_wait(not_inhibited, &inhibit, 100000)) {
        CZ_LOGD("sdhci", "inhibit stuck (status %08x)", (unsigned)rd(STATUS));
        sdhci_reset_lines(h);
    }
    wr(INTERRUPT, 0xFFFFFFFFu);
    u32 cmdtm = CMD_INDEX(c->idx);
    switch (c->rsp) {
    case SD_RSP_R1:  cmdtm |= CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN; break;
    case SD_RSP_R1B: cmdtm |= CMD_RSPNS_48B | CMD_CRCCHK_EN | CMD_IXCHK_EN; break;
    case SD_RSP_R2:  cmdtm |= CMD_RSPNS_136 | CMD_CRCCHK_EN; break;
    case SD_RSP_R3:  cmdtm |= CMD_RSPNS_48; break;
    default: break;
    }
    if (c->data) {
        wr(BLKSIZECNT, c->blksz | (c->blocks << 16));
        cmdtm |= CMD_ISDATA | TM_BLKCNT_EN;
        if (c->data == SD_DATA_READ)
            cmdtm |= TM_DAT_DIR;
        if (c->blocks > 1) {
            cmdtm |= TM_MULTI_BLOCK;
            if (c->stop)
                cmdtm |= TM_AUTO_CMD12;
        }
    }
    wr(ARG1, c->arg);
    wr(CMDTM, cmdtm);

    u32 irq;
    int r = irq_wait(INT_CMD_DONE, 100000, &irq);
    if (r || !(irq & INT_CMD_DONE)) {
        wr(INTERRUPT, irq);
        sdhci_reset_lines(h);
        return r ? r : -CZ_ETIMEDOUT;
    }
    wr(INTERRUPT, INT_CMD_DONE);
    if (c->rsp == SD_RSP_R2) {
        /* the controller strips the CRC byte: shift back to the canonical
         * layout (bits 7..0 = CRC7/end bit, left as 0)                     */
        u32 r0 = rd(RESP0), r1 = rd(RESP0 + 4), r2 = rd(RESP0 + 8), r3 = rd(RESP0 + 12);
        c->resp[0] = r0 << 8;
        c->resp[1] = (r1 << 8) | (r0 >> 24);
        c->resp[2] = (r2 << 8) | (r1 >> 24);
        c->resp[3] = (r3 << 8) | (r2 >> 24);
    } else if (c->rsp != SD_RSP_NONE) {
        c->resp[0] = rd(RESP0);
    }

    u32 tmo = (u32)(c->timeout_ms ? c->timeout_ms : 1000) * 1000;
    if (!c->data) {
        if (c->rsp == SD_RSP_R1B) {
            r = irq_wait(INT_DATA_DONE, tmo, &irq);
            wr(INTERRUPT, irq);
            if (r)
                sdhci_reset_lines(h);
        }
        return r;
    }

    size_t len = (size_t)c->blksz * c->blocks;
    r = -CZ_ENOSYS;
    if (h->use_dma && len >= DMA_MIN_BYTES && c->blksz == 512) {
        r = sd_dma_xfer(CZ_DREQ_EMMC, EMMC_DATA_BUS, c->buf, len, c->data == SD_DATA_READ, tmo);
        if (r == -CZ_ETIMEDOUT && !(rd(INTERRUPT) & INT_ERR)) {
            sd_dma_disable();
            h->use_dma = false;
        }
    }
    if (r == -CZ_ENOSYS || r == -CZ_ENOMEM)
        r = pio_xfer(c, tmo);
    if (r == 0)
        r = irq_wait(INT_DATA_DONE, tmo, &irq);
    if (r) {
        CZ_LOGD("sdhci", "CMD%u data error %d irq %08x", c->idx, r, (unsigned)rd(INTERRUPT));
        sdhci_reset_lines(h);
        if (c->blocks > 1 && c->stop) {
            sd_cmd_t stop = { .idx = 12, .rsp = SD_RSP_R1B, .timeout_ms = 1000 };
            (void)sdhci_cmd(h, &stop);
        }
        return r;
    }
    wr(INTERRUPT, 0xFFFFFFFFu);
    return 0;
}

const sd_host_ops_t cz_sdhci_ops = {
    .name = "sdhci",
    .init = sdhci_init,
    .shutdown = sdhci_shutdown,
    .cmd = sdhci_cmd,
    .set_clock = sdhci_set_clock,
    .set_bus_width = sdhci_set_bus_width,
    .set_high_speed = sdhci_set_high_speed,
    .gate = sdhci_gate,
    .reset_lines = sdhci_reset_lines,
};
