/* BCM2837 / RP3A0 SoC peripheral drivers (owner: drivers/soc).
 * All functions are thread context unless marked [IRQ-safe].             */
#pragma once
#include <cz/types.h>

/* ======================= mailbox (VideoCore property interface) ========== */
#define CZ_MBOX_CH_PROP 8
/* Send a property buffer (u32 array, 16-byte aligned, total size in [0]).
 * Returns 0 on success (response code 0x80000000). */
int cz_mbox_property(u32 *buf);
/* Convenience helpers (return 0 / value on success, <0 on error) */
int  cz_mbox_get_board_revision(u32 *rev);
int  cz_mbox_get_board_serial(u64 *serial);
int  cz_mbox_get_mac(u8 mac[6]);
int  cz_mbox_get_arm_memory(u32 *base, u32 *size);
enum { CZ_CLK_EMMC = 1, CZ_CLK_UART = 2, CZ_CLK_ARM = 3, CZ_CLK_CORE = 4, CZ_CLK_V3D = 5,
       CZ_CLK_H264 = 6, CZ_CLK_ISP = 7, CZ_CLK_SDRAM = 8, CZ_CLK_PIXEL = 9, CZ_CLK_PWM = 10,
       CZ_CLK_EMMC2 = 12 };
int  cz_mbox_get_clock_rate(u32 clk, u32 *hz);
int  cz_mbox_get_clock_rate_measured(u32 clk, u32 *hz);
int  cz_mbox_get_max_clock_rate(u32 clk, u32 *hz);
int  cz_mbox_get_min_clock_rate(u32 clk, u32 *hz);
int  cz_mbox_set_clock_rate(u32 clk, u32 hz, bool skip_turbo);
enum { CZ_PWR_SDCARD = 0, CZ_PWR_UART0 = 1, CZ_PWR_UART1 = 2, CZ_PWR_USB = 3, CZ_PWR_I2C0 = 4,
       CZ_PWR_I2C1 = 5, CZ_PWR_I2C2 = 6, CZ_PWR_SPI = 7, CZ_PWR_CCP2TX = 8 };
int  cz_mbox_set_power_state(u32 dev, bool on, bool wait);
int  cz_mbox_get_temperature(u32 *millicelsius);
int  cz_mbox_get_throttled(u32 *flags);
/* "Expander" GPIOs owned by the firmware (Zero2W/CM0: 128+n). */
int  cz_mbox_set_gpio_state(u32 gpio, u32 state);
int  cz_mbox_get_gpio_state(u32 gpio, u32 *state);
int  cz_mbox_set_domain_state(u32 domain, bool on);

/* ======================= GPIO ============================================= */
enum { CZ_GPIO_IN = 0, CZ_GPIO_OUT = 1, CZ_GPIO_ALT0 = 4, CZ_GPIO_ALT1 = 5, CZ_GPIO_ALT2 = 6,
       CZ_GPIO_ALT3 = 7, CZ_GPIO_ALT4 = 3, CZ_GPIO_ALT5 = 2 };
enum { CZ_PULL_NONE = 0, CZ_PULL_DOWN = 1, CZ_PULL_UP = 2 };
enum { CZ_EDGE_NONE = 0, CZ_EDGE_RISING = 1, CZ_EDGE_FALLING = 2, CZ_EDGE_BOTH = 3,
       CZ_LEVEL_HIGH = 4, CZ_LEVEL_LOW = 8 };
void cz_gpio_fsel(unsigned pin, unsigned fn);
void cz_gpio_pull(unsigned pin, unsigned pull);
void cz_gpio_write(unsigned pin, bool v);              /* [IRQ-safe] */
bool cz_gpio_read(unsigned pin);                       /* [IRQ-safe] */
typedef void (*cz_gpio_cb_t)(unsigned pin, void *arg); /* called in IRQ context */
int  cz_gpio_irq(unsigned pin, unsigned edge, cz_gpio_cb_t cb, void *arg);  /* edge=NONE removes */

/* ======================= I2C (BSC1 on GPIO2/3) ============================ */
/* Thread context; serialised with an internal mutex. Returns 0 or -CZ_EIO / -CZ_ETIMEDOUT. */
int cz_i2c_write(u8 addr, const u8 *data, size_t len);
int cz_i2c_read(u8 addr, u8 *data, size_t len);
int cz_i2c_write_read(u8 addr, const u8 *wdata, size_t wlen, u8 *rdata, size_t rlen);
int cz_i2c_reg_write8(u8 addr, u8 reg, u8 val);
int cz_i2c_reg_read8(u8 addr, u8 reg, u8 *val);
int cz_i2c_probe(u8 addr);   /* 0 if a device ACKs */
void cz_i2c_set_speed(u32 hz);

/* ======================= SPI0 ============================================= */
typedef struct {
    u32 hz;
    u8  mode;        /* CPOL/CPHA 0-3 */
    u8  cs;          /* 0,1 hardware CE; 2 = GPIO22 forwarded CS */
} cz_spi_cfg_t;
int cz_spi_transfer(const cz_spi_cfg_t *cfg, const u8 *tx, u8 *rx, size_t len);  /* polled */
/* DMA transfer, tx only. Buffer must be DMA-able (cz_dma_alloc or cleaned).
 * done() called in thread context when complete (NULL = block until done). */
int cz_spi_write_dma(const cz_spi_cfg_t *cfg, const void *tx, size_t len,
                     void (*done)(void *arg), void *arg);
/* One DMA write in several parts, with something else to do in between (a display window for each):
 * when a part is out, next(arg, &part) fills in the next one, false after the last.  next runs in the
 * IRQ, with the chip select low and the bus idle: it may send a few bytes with cz_spi_part_cmd() and must
 * be short.  A part is rows of row bytes, pitch bytes apart (a rectangle of a larger picture: row, pitch
 * and p multiples of 4); rows = 1 for plain memory.  The caller has cleaned the cache.  total: bytes of
 * all parts, for the watchdog.  done(): once, as for cz_spi_write_dma.  -CZ_ENOSYS without a DMA channel
 * that can do it: nothing was sent. */
typedef struct {
    const void *p;
    u32 row, rows, pitch;
} cz_spi_part_t;
typedef bool (*cz_spi_next_fn)(void *arg, cz_spi_part_t *part);
int cz_spi_write_dma_parts(const cz_spi_cfg_t *cfg, const cz_spi_part_t *first, size_t total,
                           cz_spi_next_fn next, void (*done)(void *arg), void *arg);
void cz_spi_part_cmd(u32 hz, const u8 *tx, size_t len);   /* only inside next(); polled */
bool cz_spi_busy(void);
/* Lend the whole bus to a DMA chain that programs the SPI registers itself
 * (drivers/vc/v3d_dma_chain.c): waits for the bus, sets the data clock,
 * holds the chip select low and gives the register values to use.  Every
 * other cz_spi_* caller waits until cz_spi_lease_end(). */
typedef struct {
    u32 cs_base;              /* SPI CS value: mode bits + a CS field with no pin */
    u32 cdiv_data, cdiv_cmd;  /* SPI CLK values for cfg->hz and cmd_hz         */
} cz_spi_lease_t;
int  cz_spi_lease(const cz_spi_cfg_t *cfg, u32 cmd_hz, cz_spi_lease_t *out);
void cz_spi_lease_end(void);

/* ======================= DMA controller =================================== */
typedef struct CZ_ALIGNED(32) {
    u32 ti, source_ad, dest_ad, txfr_len, stride, nextconbk, debug, reserved;
} cz_dma_cb_t;
int  cz_dma_channel_alloc(void);           /* returns channel 0-14 or <0 */
void cz_dma_channel_free(int ch);
void cz_dma_start(int ch, cz_dma_cb_t *first_cb);   /* cb in DMA pool */
void cz_dma_stop(int ch);
bool cz_dma_active(int ch);
u32  cz_dma_current_cb(int ch);            /* bus address of current CB */
#define CZ_DREQ_PCM_TX 2
#define CZ_DREQ_PCM_RX 3
#define CZ_DREQ_SPI_TX 6
#define CZ_DREQ_SPI_RX 7
#define CZ_DREQ_EMMC   11
#define CZ_DREQ_SDHOST 13

/* ======================= UARTs ============================================ */
/* Console UART is handled by the kernel (cz_console_*). This is the PL011 used
 * for Bluetooth HCI on hardware. */
int  cz_uart0_init(u32 baud, bool flow_control);
int  cz_uart0_set_baud(u32 baud);
int  cz_uart0_write(const u8 *data, size_t len);
int  cz_uart0_read(u8 *buf, size_t len, int timeout_ms);   /* buffered RX via IRQ */

/* ======================= misc ============================================= */
int  cz_hwrng_read(void *buf, size_t len);   /* hardware RNG (bcm2835-rng) */
void cz_watchdog_reboot(void);
void cz_watchdog_poweroff(void);            /* "halt" partition trick, firmware power off */

/* ==========================================================================
 * Additions (soc agent).  Everything below is additive; see
 * docs/modules/soc.md for details and the QEMU / hardware test status.
 * ========================================================================== */
#include <cz/board.h>

/* ---- mailbox extras ------------------------------------------------------ */
/* Send ONE property tag.  data = value buffer of buf_len bytes (in/out); the
 * first req_len bytes are the request.  Returns the response length in bytes
 * (can exceed buf_len when the buffer was too small; the copy is truncated),
 * -CZ_ENOSYS if the firmware did not process the tag, <0 on mailbox error.
 * Thread context, serialised by an internal mutex, buffer in the DMA pool.  */
int  cz_mbox_call_tag(u32 tag, void *data, u32 req_len, u32 buf_len);
int  cz_mbox_get_firmware_revision(u32 *rev);
int  cz_mbox_get_board_model(u32 *model);
int  cz_mbox_get_vc_memory(u32 *base, u32 *size);
int  cz_mbox_get_dma_channels(u32 *mask);    /* tag 0x00060001: channels usable by the ARM */
int  cz_mbox_get_max_temperature(u32 *millicelsius);
int  cz_mbox_get_power_state(u32 dev, bool *on);
/* Firmware expander GPIO direction (+ initial output state). gpio < 128 is
 * taken as expander index n and mapped to 128+n (same for set/get_gpio_state). */
int  cz_mbox_set_gpio_config(u32 gpio, bool output, u32 state);
#define CZ_MBOX_EXP_GPIO_BASE 128
/* cz_mbox_get_throttled() flags */
#define CZ_THROTTLED_UNDERVOLT       (1u << 0)
#define CZ_THROTTLED_FREQ_CAPPED     (1u << 1)
#define CZ_THROTTLED_THROTTLED       (1u << 2)
#define CZ_THROTTLED_SOFT_TEMP       (1u << 3)
#define CZ_THROTTLED_UNDERVOLT_SEEN  (1u << 16)
#define CZ_THROTTLED_CAPPED_SEEN     (1u << 17)
#define CZ_THROTTLED_THROTTLED_SEEN  (1u << 18)
#define CZ_THROTTLED_SOFT_TEMP_SEEN  (1u << 19)

/* VPU core clock used by SPI/I2C dividers (mailbox CZ_CLK_CORE, cached;
 * refreshed after cz_mbox_set_clock_rate(CZ_CLK_CORE, ...)). */
u32  cz_soc_core_clock(void);

/* ---- clock manager (general purpose / PCM / PWM clocks) ------------------ */
/* Sources: PLLD_PER (500 MHz) or the 19.2 MHz crystal.  An exact integer
 * divider is used when one exists (no jitter); otherwise a MASH-1 fractional
 * divider, preferring PLLD (smallest period jitter, ~2 ns).  Typical:
 * cz_clk_set(CZ_CM_PCM, 64 * 48000, &hz) for an I2S bit clock.
 * Returns 0 (actual_hz = average output rate) or -CZ_EINVAL if impossible.
 * hz = 0 stops the clock.  Thread or IRQ context (busy-waits a few us).    */
enum { CZ_CM_GP0 = 0, CZ_CM_GP1 = 1, CZ_CM_GP2 = 2, CZ_CM_PCM = 3, CZ_CM_PWM = 4,
       CZ_CM_CAM1 = 5 /* Unicam CSI1 "lp" clock (4-bit integer divider) */ };
int  cz_clk_set(int id, u32 hz, u32 *actual_hz);
void cz_clk_stop(int id);
u32  cz_clk_get(int id);          /* configured average rate, 0 when stopped */

/* ---- GPIO extras ----------------------------------------------------------- */
unsigned cz_gpio_get_fsel(unsigned pin);
/* Level triggers (CZ_LEVEL_HIGH / CZ_LEVEL_LOW) are ONE-SHOT: the IRQ handler
 * disables level detection for the pin before calling the callback (the line
 * usually stays asserted until a thread talks to the device).  Re-arm with
 * cz_gpio_irq_rearm() once the source is quiet.  Edge triggers need nothing. */
void cz_gpio_irq_rearm(unsigned pin);    /* [IRQ-safe] */

/* ---- I2C extras ------------------------------------------------------------- */
/* Register block helpers (8-bit register address, auto-increment devices). */
int  cz_i2c_reg_read(u8 addr, u8 reg, u8 *buf, size_t len);
int  cz_i2c_reg_write(u8 addr, u8 reg, const u8 *buf, size_t len);   /* len <= 64 */
u32  cz_i2c_get_speed(void);     /* actual SCL rate */
/* Other BSC controllers.  CZ_I2C_BUS_BOARD is the bus of cz_i2c_* above;
 * CZ_I2C_BUS_CAM is BSC0 on GPIO44 (SDA) / GPIO45 (SCL), ALT1: the camera
 * connector (CZ_I2C_CAM_HZ).  It is set up on its first transfer;
 * cz_i2c_bus_release() returns its pins to inputs (camera powered down).
 * Same rules and errors as cz_i2c_*.                                        */
enum { CZ_I2C_BUS_CAM = 0, CZ_I2C_BUS_BOARD = 1 };
int  cz_i2c_bus_write(int bus, u8 addr, const u8 *data, size_t len);
int  cz_i2c_bus_read(int bus, u8 addr, u8 *data, size_t len);
int  cz_i2c_bus_write_read(int bus, u8 addr, const u8 *wdata, size_t wlen, u8 *rdata, size_t rlen);
void cz_i2c_bus_release(int bus);
void cz_i2c_bus_stats(int bus, u32 *xfers, u32 *nacks, u32 *timeouts);
/* Notes: cz_i2c_write(addr, NULL, 0) is an SMBus "quick write" (what
 * cz_i2c_probe uses).  NACK -> -CZ_EIO, clock-stretch timeout (35 ms) or a
 * stuck transfer -> -CZ_ETIMEDOUT.  write_read uses a repeated START.        */

/* ---- SPI extras ------------------------------------------------------------- */
u32  cz_spi_actual_hz(u32 hz);   /* SCLK that cz_spi_* will use for cfg->hz */
int  cz_spi_wait_idle(int timeout_ms);   /* wait until no transfer is in flight */
/* Notes: polled transfers return 0 / -CZ_ETIMEDOUT / -CZ_EINVAL / -CZ_EBUSY.
 * cz_spi_write_dma() returns immediately when done != NULL (0 = queued; done
 * runs later in the "spi" thread) or blocks and returns 0 / <0 when NULL.
 * Bytes go out in memory order (MSB of each byte first).  See soc.md for the
 * DMA method (TX + RX DMA channels, DLEN register, chunks of 65532 bytes with
 * the chip select held by GPIO for the whole transfer).                     */

/* ---- DMA extras --------------------------------------------------------------- */
/* Transfer information (TI) bits of a control block */
#define CZ_DMA_TI_INTEN          (1u << 0)
#define CZ_DMA_TI_TDMODE         (1u << 1)    /* 2D mode (full channels only).  txfr_len = YLENGTH << 16 | XLENGTH; YLENGTH n moves n + 1 rows (measured on the BCM2710A1), so pass rows - 1 or the last row runs past the buffer */
#define CZ_DMA_TI_WAIT_RESP      (1u << 3)
#define CZ_DMA_TI_DEST_INC       (1u << 4)
#define CZ_DMA_TI_DEST_WIDTH     (1u << 5)    /* 128-bit (not in QEMU) */
#define CZ_DMA_TI_DEST_DREQ      (1u << 6)
#define CZ_DMA_TI_DEST_IGNORE    (1u << 7)
#define CZ_DMA_TI_SRC_INC        (1u << 8)
#define CZ_DMA_TI_SRC_WIDTH      (1u << 9)
#define CZ_DMA_TI_SRC_DREQ       (1u << 10)
#define CZ_DMA_TI_SRC_IGNORE     (1u << 11)
#define CZ_DMA_TI_BURST(n)       (((u32)(n) & 0xF) << 12)
#define CZ_DMA_TI_PERMAP(n)      (((u32)(n) & 0x1F) << 16)
#define CZ_DMA_TI_WAITS(n)       (((u32)(n) & 0x1F) << 21)
#define CZ_DMA_TI_NO_WIDE_BURSTS (1u << 26)
#define CZ_DREQ_PWM     5
#define CZ_DREQ_UART_TX 12
#define CZ_DREQ_UART_RX 14
/* Fill a control block (bus addresses; next = NULL ends the chain). */
static inline void cz_dma_cb_setup(cz_dma_cb_t *cb, u32 ti, u32 src_bus, u32 dst_bus,
                                   u32 len, const cz_dma_cb_t *next)
{
    cb->ti = ti; cb->source_ad = src_bus; cb->dest_ad = dst_bus; cb->txfr_len = len;
    cb->stride = 0; cb->nextconbk = next ? CZ_PHYS_TO_BUS(next) : 0;
    cb->debug = 0; cb->reserved = 0;
}
/* Completion interrupt: called in IRQ context each time a CB with
 * CZ_DMA_TI_INTEN finishes (the INT flag is already acknowledged). */
typedef void (*cz_dma_irq_fn)(int ch, void *arg);
int  cz_dma_set_callback(int ch, cz_dma_irq_fn fn, void *arg);
/* Block until the channel is idle (0), -CZ_EIO on a DMA error, -CZ_ETIMEDOUT. */
int  cz_dma_wait(int ch, int timeout_ms);
bool cz_dma_error(int ch);                 /* CS.ERROR or DEBUG error bits */
bool cz_dma_is_lite(int ch);               /* lite: no 2D, max 65535 bytes/CB */
u32  cz_dma_max_len(int ch);
u32  cz_dma_channel_mask(void);            /* firmware mask & ~allocated */
/* Blocking memory-to-memory copy with DMA (any buffers; cache maintenance
 * and unaligned edges handled).  Returns 0 or <0. */
int  cz_dma_memcpy(void *dst, const void *src, size_t len);
/* Notes: cz_dma_start() cleans the cache for first_cb if it is not in the DMA
 * pool (chained CBs must be DMA-able).  cz_dma_active() = channel has a CB
 * loaded and ACTIVE set (the reliable test, as in Linux).  Channels 0-10 have
 * their own IRQ (16+ch), 11-14 share IRQ 27; the driver owns these IRQs.  */

/* ---- UART0 extras --------------------------------------------------------------- */
/* All cz_uart0_* return -CZ_ENODEV unless cz_platform() == CZ_PLATFORM_HW
 * (in QEMU the PL011 is the kernel console).  cz_uart0_read returns the
 * number of bytes (>0), 0 on timeout (timeout_ms: -1 forever, 0 poll).
 * cz_uart0_write returns the number of bytes queued to the FIFO.         */
void   cz_uart0_close(void);           /* disable UART + IRQ (power) */
size_t cz_uart0_rx_avail(void);
int    cz_uart0_drain(int timeout_ms); /* wait until TX FIFO + shifter empty */

/* ---- RNG / SPI requests from other agents ----------------------------------- */
/* cz_hwrng_read() never sleeps: it returns the bytes the RNG FIFO holds right
 * now (short read, 0 during the warm-up after power on) or <0.  [IRQ-safe]
 * cz_hwrng_read_full() waits (sleeping) until len bytes were read. */
int  cz_hwrng_read_full(void *buf, size_t len, int timeout_ms);
/* Stop an in-flight SPI DMA transfer and free the bus (panic screen).  The
 * pending done() callback is not called.  [IRQ-safe]  Afterwards
 * cz_spi_transfer() also works from IRQ / exception context (polled). */
void cz_spi_abort(void);
/* Result of an async cz_spi_write_dma(): 0, -CZ_EIO (DMA error) or
 * -CZ_ETIMEDOUT (the spi thread's watchdog aborted a transfer that never
 * completed; done() is still called).  Called from inside done() it returns
 * the result of THAT transfer; elsewhere the result of the most recently
 * finished DMA transfer (blocking ones included).  Transfers that went polled
 * (len < 4, no DMA channels) do not change it. */
int  cz_spi_last_dma_result(void);

/* ---- watchdog extras ------------------------------------------------------------ */
/* PM watchdog: resets the SoC unless kicked within timeout_ms (max ~15999). */
int  cz_watchdog_start(u32 timeout_ms);
void cz_watchdog_kick(void);
void cz_watchdog_stop(void);
