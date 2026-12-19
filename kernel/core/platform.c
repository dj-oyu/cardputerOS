/* Platform detection (real Cardputer Zero vs QEMU vs QEMU + emulator bridge)
 * and a tiny polled mailbox used before the full driver is up. */
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/pv.h>
#include "../arch/arch.h"

#define MBOX_BASE    (CZ_PERIPH_BASE + 0xB880)
#define MBOX0_READ   (MBOX_BASE + 0x00)   /* VC -> ARM */
#define MBOX0_STATUS (MBOX_BASE + 0x18)
#define MBOX1_WRITE  (MBOX_BASE + 0x20)   /* ARM -> VC */
#define MBOX1_STATUS (MBOX_BASE + 0x38)   /* FULL of the mailbox we write (Linux bcm2835-mailbox MAIL1_STA) */
#define MBOX_FULL    0x80000000u
#define MBOX_EMPTY   0x40000000u

static cz_platform_t platform = CZ_PLATFORM_UNKNOWN;
static u32 board_rev;
static uintptr_t arm_ram_size;

uintptr_t cz_arm_ram_size(void) { return arm_ram_size; }

cz_platform_t cz_platform(void) { return platform; }
bool cz_pv_present(void) { return platform == CZ_PLATFORM_EMU; }
u32 cz_board_revision(void) { return board_rev; }

/* buf: u32 property message, 16-byte aligned (mailbox requirement).  A buffer
 * in cacheable RAM is cleaned/invalidated here and MUST own its cache lines
 * (64-byte aligned, padded to 64 bytes: Cortex-A53 line size), otherwise the
 * invalidate after the reply could discard a neighbouring variable's dirty
 * data.  (DMA-pool buffers are non-cacheable; the maintenance is harmless.)
 * The VideoCore accesses it through the L2-uncached 0xC0000000 bus alias
 * (bcm2837.dtsi dma-ranges).  Polled; works before the time base and IRQs. */
int cz_early_mbox_call(u32 *buf)
{
    u32 size = buf[0];
    if (((uintptr_t)buf & 15) || size < 12 || size > 4096)
        return -CZ_EINVAL;
    cz_dcache_clean_invalidate(buf, size);
    u32 addr = CZ_PHYS_TO_BUS(buf) | 8;
    u32 spins = 0;
    while (mmio_read32(MBOX1_STATUS) & MBOX_FULL)
        if (++spins > 50000000)
            return -CZ_ETIMEDOUT;
    mmio_write32(MBOX1_WRITE, addr);
    for (spins = 0; spins < 50000000; spins++) {
        while (mmio_read32(MBOX0_STATUS) & MBOX_EMPTY)
            if (++spins > 50000000)
                return -CZ_ETIMEDOUT;
        if (mmio_read32(MBOX0_READ) == addr) {
            cz_dcache_invalidate(buf, size);
            return buf[1] == 0x80000000u ? 0 : -CZ_EIO;
        }
    }
    return -CZ_ETIMEDOUT;
}

void cz_platform_detect(void)
{
    static u32 msg[16] CZ_ALIGNED(64);    /* one private cache line */
    msg[0] = 12 * 4;
    msg[1] = 0;
    msg[2] = 0x00010002;   /* get board revision */
    msg[3] = 4;
    msg[4] = 0;
    msg[5] = 0;
    msg[6] = 0x00010005;   /* get ARM memory: base, size */
    msg[7] = 8;
    msg[8] = 0;
    msg[9] = 0;
    msg[10] = 0;
    msg[11] = 0;           /* end tag */
    if (cz_early_mbox_call(msg) == 0) {
        board_rev = msg[5];
        if ((msg[8] & 0x80000000u) && msg[9] == 0)
            arm_ram_size = msg[10];
    }

    /* QEMU is recognised ONLY by the exact revision codes its raspi3ap /
     * raspi3b models report (Pi 3A+ 0x9020e0, 3B 0xa02082 / 0xa22082).  Anything
     * else - including a failed mailbox (rev 0) - is real hardware.  A real
     * Cardputer Zero reports type 0x1b (CM0) in bits 4-11, e.g. 0x9021b0
     * (new-style, 512 MB, BCM2837; raspberrypi/documentation revision-codes),
     * which can never match.  Keep this an exact-match allow-list: never infer
     * "QEMU" from a missing feature or a decoded field. */
    bool qemu = board_rev == 0x9020e0 || board_rev == 0xa02082 || board_rev == 0xa22082;
#ifdef CZ_FORCE_PLATFORM_HW
    /* Test build: run the real-hardware driver paths under plain QEMU
     * (console on the mini UART = QEMU's second serial port). */
    qemu = false;
#endif
    volatile struct czpv_header *h = (volatile struct czpv_header *)(uintptr_t)CZPV_PHYS_BASE;
    if (qemu && h->magic == CZPV_MAGIC && h->version == CZPV_VERSION)
        platform = CZ_PLATFORM_EMU;
    else if (qemu)
        platform = CZ_PLATFORM_QEMU;
    else
        platform = CZ_PLATFORM_HW;
}
