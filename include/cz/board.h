/* Cardputer Zero board description.
 *
 * SoC: Raspberry Pi Compute Module 0 (RP3A0 = BCM2710A1, 4x Cortex-A53, 512 MiB)
 * Source of truth for wiring: m5stack-linux-dtoverlays cardputerzero-v5-overlay.dts
 * (see docs/HARDWARE.md).
 */
#pragma once
#include <cz/types.h>

/* ---- physical memory map (identity mapped by kernel/arch/mmu.c) ---------- */
#define CZ_PERIPH_BASE      0x3F000000UL   /* BCM2837 peripherals (ARM view)  */
#define CZ_PERIPH_SIZE      0x01000000UL
#define CZ_LOCAL_BASE       0x40000000UL   /* BCM2836 per-core local periph.   */
#define CZ_BUS_TO_PHYS(a)   ((uintptr_t)(a) & 0x3FFFFFFFUL)
#define CZ_PHYS_TO_BUS(a)   ((u32)((uintptr_t)(a) | 0xC0000000UL))  /* uncached alias for DMA */
#define CZ_PERIPH_BUS(off)  (0x7E000000UL + (off))                  /* peripheral bus address */

/* RAM layout (real hardware with gpu_mem=64 + start_x=1, and QEMU raspi3ap 512MiB):
 *   0x00000000-0x00001000  firmware armstub8 + spin tables of the parked cores
 *                          1-3 (0xd8-0xf0) + ATAGs at 0x100 when no DTB: never
 *                          touched (page unmapped)
 *   0x00080000-__image_end kernel image, boot stacks, page tables
 *                          (config.txt kernel_address=0x80000 is required)
 *   __heap_start-CZ_HEAP_END  kmalloc heap (cacheable)
 *   CZ_DMA_BASE  (16 MiB)  non-cacheable pool for DMA descriptors/buffers and
 *                          the VCHIQ slot ring (drivers/vc)
 *   CZ_PV_BASE   (16 MiB)  paravirtual device window (emulator only; see cz/pv.h).
 *                          On HW (gpu_mem=64: ARM RAM ends at 0x1C000000) the
 *                          RAM from here to the end of ARM RAM is a second,
 *                          CACHEABLE heap pool (16 MiB): a DMA buffer that is not
 *                          from cz_dma_alloc() always needs cz_dcache_* maintenance,
 *                          whatever its address.
 *   0x1C000000-  VideoCore memory (64 MiB) on QEMU and on HW alike; the kernel
 *                leaves it unmapped (the VPU owns it; VCHIQ talks through the
 *                mailbox + doorbells, never by touching VPU RAM, docs/vc.md).
 * DMA engines / the VideoCore get bus addresses: CZ_PHYS_TO_BUS (0xC0000000
 * L2-uncached alias, bcm2837.dtsi dma-ranges) for RAM, CZ_PERIPH_BUS for
 * peripheral FIFOs (0x7E000000).
 */
#define CZ_HEAP_END         0x1A000000UL
#define CZ_DMA_BASE         0x1A000000UL
#define CZ_DMA_SIZE         0x01000000UL
#define CZ_PV_BASE          0x1B000000UL
#define CZ_PV_SIZE          0x01000000UL

/* ---- display: ST7789V 320x170 on SPI0 CE0 ------------------------------- */
#define CZ_LCD_WIDTH        320
#define CZ_LCD_HEIGHT       170
#define CZ_LCD_SPI_CS       0      /* SPI0 CE0 = GPIO8 */
#define CZ_LCD_SPI_HZ       62500000   /* the ST7789V's limit: 16 ns a bit */
#define CZ_LCD_GPIO_DC      25
#define CZ_LCD_Y_OFFSET     35     /* panel RAM row offset (vback-porch = 35) */
#define CZ_LCD_BL_IOE_PWM   3      /* backlight: m5ioe1 PWM channel 3, 50us period */

/* ---- I2C1 (GPIO2 SDA / GPIO3 SCL), 100 kHz ------------------------------- */
#define CZ_I2C_BUS          1
#define CZ_I2C_HZ           100000
#define CZ_I2C_ADDR_ES8389  0x10   /* audio codec (everest es8389, "es8390")  */
#define CZ_I2C_ADDR_RX8130  0x32   /* RTC                                     */
#define CZ_I2C_ADDR_TCA8418 0x34   /* keyboard matrix controller (5x10)       */
#define CZ_I2C_ADDR_M5IOE1  0x4F   /* M5Stack IO expander (16 GPIO + PWM)     */

/* ---- motion sensor (not on the Cardputer Zero Lite) ------------------------ */
#define CZ_I2C_ADDR_BMI270  0x68   /* IMU (SDO low); INT1/INT2 not connected  */
#define CZ_I2C_ADDR_BMM150  0x10   /* magnetometer on the BMI270's aux bus    */

/* ---- camera (not on the Cardputer Zero Lite) ------------------------------ */
/* CSI connector: 2 data lanes into Unicam CSI1, control on I2C0 = BSC0 on
 * GPIO44/45 ALT1 (CZ_I2C_BUS_CAM), CAM_GPIO = GPIO40 enables the camera
 * module's regulators and releases the sensor reset (active high), as the
 * Linux bcm2710-rpi-cm0.dts says (cam1_reg).  CAM_3V3 itself is always on. */
#define CZ_GPIO_CAM_EN      40
#define CZ_I2C_CAM_HZ       100000
#define CZ_I2C_ADDR_IMX219  0x10
#define CZ_CAM_CSI_LANES    2

/* ---- keyboard ------------------------------------------------------------ */
#define CZ_KBD_GPIO_INT     27     /* TCA8418 INT, active low, pull-up        */
#define CZ_KBD_ROWS         5
#define CZ_KBD_COLS         10
/* CZ_IOE_* are 0-based m5ioe1 GPIO offsets as in the vendor DT (<&m5ioe1 N
 * flags>); the vendor pinctrl names are "IO(N+1)", e.g. offset 2 = "IO3".   */
#define CZ_IOE_KBD_RESET    2      /* m5ioe1 offset 2 (pinctrl IO3) = TCA8418 reset, active low */
#define CZ_IOE_LED_SYM      10     /* "tables-sel" (Sym) LED, active low      */
#define CZ_IOE_LED_CAPS     7      /* Caps LED                                */
#define CZ_IOE_LED_FN       8      /* Fn LED                                  */

/* ---- audio: ES8389 over I2S (PCM block, GPIO18-21 ALT0) ------------------ */
#define CZ_AUDIO_MCLK_HZ    12288000
#define CZ_GPIO_SPK_EN      24     /* speaker amplifier enable, active high   */
#define CZ_GPIO_HP_DET      17     /* headphone detect, pull-up               */
#define CZ_GPIO_PCM_CLK     18
#define CZ_GPIO_PCM_FS      19
#define CZ_GPIO_PCM_DIN     20
#define CZ_GPIO_PCM_DOUT    21

#define CZ_IOE_MIC_SW       5      /* headset jack: low = CTIA, high = OMTP (pull-down) */

/* ---- power --------------------------------------------------------------- */
#define CZ_GPIO_POWERFAIL   6      /* M5Stack "SW_DET": power slide switch, high = ON;
                                      falling edge = switched off, power about to fail */
/* m5ioe1 offset 11 = pin PYG12 "LCD_RST" (active low).  The vendor powerfail
 * driver lists it as "disabled-gpios" to hold the panel in reset while power
 * collapses.  It does NOT cut power: there is no software power latch; the
 * slide switch disconnects the battery. */
#define CZ_IOE_LCD_RST      11
#define CZ_IOE_POWER_DIS    CZ_IOE_LCD_RST   /* old, misleading name (kept for compatibility) */
/* Other expander pins (M5Stack pin table), for reference only:
 * offset 1 PYG2 HW_DET, 4 PYG5 PWR_DET, 5 PYG6 MIC_SW, 12 PYG13 HAT_EN,
 * 13 PYG14 PWR_EN -- NEVER drive offset 13 (undocumented power gate). */
#define CZ_GPIO_GROVE_FUN   4
#define CZ_IOE_EXT_USB_FUN  0
#define CZ_IOE_EXT_5V_OUT   12
#define CZ_IOE_GROVE_5V_OUT 3

/* ---- wireless (CM0 wireless variant, same as Pi Zero 2 W) ----------------- */
/* WiFi: CYW43436/43438 on SDIO via the Arasan EMMC controller, GPIO34-39 ALT3.
 * BT:   same chip, HCI H4 on PL011 UART0 via GPIO30-33 ALT3 (CTS/RTS used).
 * Console UART on real HW: mini UART (UART1) GPIO14/15 ALT5.
 * SD card: SDHOST controller on GPIO48-53 ALT0.                              */
#define CZ_GPIO_WL_SDIO_FIRST 34
#define CZ_GPIO_BT_UART_FIRST 30
#define CZ_GPIO_CONSOLE_TX  14
#define CZ_GPIO_CONSOLE_RX  15

/* Which platform are we running on? Filled during early boot. */
typedef enum {
    CZ_PLATFORM_UNKNOWN = 0,
    CZ_PLATFORM_HW      = 1,  /* real Cardputer Zero                       */
    CZ_PLATFORM_EMU     = 2,  /* QEMU raspi3ap + emulator bridge (PV devs)  */
    CZ_PLATFORM_QEMU    = 3,  /* plain QEMU without bridge (headless)       */
} cz_platform_t;

cz_platform_t cz_platform(void);
static inline bool cz_is_emulated(void) { return cz_platform() != CZ_PLATFORM_HW; }
bool cz_pv_present(void);  /* true when the emulator bridge PV window is live */
