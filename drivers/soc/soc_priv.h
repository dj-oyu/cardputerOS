/* drivers/soc private definitions.
 *
 * All register accesses go through soc_rd()/soc_wr() so that the drivers can
 * be compiled on the host against a register model (tests/host/soc, built
 * with -DCZ_SOC_HOST_TEST).                                                  */
#pragma once
#include <cz/types.h>
#include <cz/board.h>

#define SOC_PERIPH(off)   ((uintptr_t)CZ_PERIPH_BASE + (uintptr_t)(off))

#ifdef CZ_SOC_HOST_TEST
u32  soc_rd(uintptr_t addr);
void soc_wr(uintptr_t addr, u32 val);
bool soc_irqs_masked(void);
#define SOC_DMB() do { } while (0)
#define SOC_DSB() do { } while (0)
#ifdef CZ_INIT   /* host objects are Mach-O/ELF without the kernel's sections */
#undef CZ_INIT
#define CZ_INIT(fn, level) \
    __attribute__((used)) static const cz_initcall_fn __cz_init_##fn = fn
#endif
#else
#include <cz/mmio.h>
static inline u32 soc_rd(uintptr_t addr) { return mmio_read32(addr); }
static inline void soc_wr(uintptr_t addr, u32 val) { mmio_write32(addr, val); }
/* true with IRQs masked on this core (e.g. panic screen): never block then */
static inline bool soc_irqs_masked(void)
{
    u64 daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    return (daif & (1u << 7)) != 0;
}
#define SOC_DMB() CZ_DMB()
#define SOC_DSB() CZ_DSB()
#endif

/* ---- portable helpers (soc_calc.c, unit tested on the host) -------------- */
#define SOC_OSC_HZ        19200000u
#define SOC_PLLD_HZ       500000000u
#define SOC_CM_SRC_OSC    1u
#define SOC_CM_SRC_PLLD   6u
#define SOC_CM_MAX_HZ     125000000u

typedef struct {
    u32 src;        /* CM_xxCTL.SRC (1 = oscillator, 6 = PLLD_PER) */
    u32 src_hz;
    u32 divi, divf; /* 12.12 divisor */
    u32 mash;       /* 0 = integer, 1 = MASH-1 fractional */
    u32 actual;     /* average output rate */
} soc_cm_div_t;

/* Choose source + divider for a clock manager output. 0 or -CZ_EINVAL. */
int  soc_cm_calc(u32 hz, soc_cm_div_t *out);
/* SPI0 CDIV register value for hz (even, rounded up so SCLK <= hz). */
u32  soc_spi_cdiv(u32 core_hz, u32 hz, u32 *actual_hz);
/* BSC DIV / DEL / CLKT register values (Linux i2c-bcm2835 rules). */
void soc_i2c_timing(u32 core_hz, u32 hz, u32 *div, u32 *del, u32 *clkt, u32 *actual_hz);
/* PL011 integer / fractional baud divisor. 0 or -CZ_EINVAL. */
int  soc_uart_divisor(u32 uart_clk, u32 baud, u32 *ibrd, u32 *fbrd, u32 *actual_baud);
/* PM_RSTS partition encoding (partition bits are spread over even bits). */
u32  soc_rsts_partition(u32 partition);

/* Board revision code decoding (new-style codes, bit 23 set). */
typedef struct {
    bool new_style;
    u32  type, revision, processor, manufacturer, mem_mb;
    const char *type_name, *processor_name, *manufacturer_name;
} soc_board_info_t;
void soc_decode_revision(u32 rev, soc_board_info_t *info);
/* Human readable throttled flags into buf ("ok" when 0). */
void soc_throttled_str(u32 flags, char *buf, size_t len);

/* ---- shared driver internals ---------------------------------------------- */
static inline bool soc_is_dma_pool(const void *p)
{
    uintptr_t a = (uintptr_t)p;
    return a >= CZ_DMA_BASE && a < CZ_DMA_BASE + CZ_DMA_SIZE;
}
/* Cacheable RAM (needs cache maintenance for DMA): everything except the
 * non-cacheable DMA pool.  NOT "below CZ_DMA_BASE": on hardware the heap has a
 * second cacheable pool ABOVE the DMA pool (0x1B000000-RAM end, see
 * cz_mem_layout), and TLSF hands out large blocks from it first.  Cleaning /
 * invalidating a non-cacheable range (PV window in QEMU) is harmless. */
static inline bool soc_is_cacheable(const void *p)
{
    return !soc_is_dma_pool(p);
}
void soc_core_clock_invalidate(void);

/* GPIO numbers used by the SoC drivers */
#define SOC_GPIO_I2C0_SDA   44   /* camera connector, ALT1 */
#define SOC_GPIO_I2C0_SCL   45
#define SOC_GPIO_I2C1_SDA   2
#define SOC_GPIO_I2C1_SCL   3
#define SOC_GPIO_SPI_CE1    7
#define SOC_GPIO_SPI_CE0    8
#define SOC_GPIO_SPI_MISO   9
#define SOC_GPIO_SPI_MOSI   10
#define SOC_GPIO_SPI_SCLK   11
#define SOC_GPIO_SPI_CS2    22
#define SOC_GPIO_BT_CTS     30
#define SOC_GPIO_BT_RTS     31
#define SOC_GPIO_BT_TXD     32
#define SOC_GPIO_BT_RXD     33
