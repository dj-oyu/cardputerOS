# Requests from the power / RTC / gauge / SD hardware bring-up review

Scope of the review: drivers/board (except m5ioe1.c), services/power, drivers/storage, checked against
`tools/cache/ref/m5stack-linux-dtoverlays` (v5 overlay, powerfail_suo.c, bq27220-1.0, m5ioe1.c), M5Stack's
CardputerZero pin table (docs.m5stack.com/en/CardputerZero), the Epson RX8130CE application manual, TI's BQ27220
TRM (SLUUBD4A), and the Raspberry Pi Linux tree (bcm2710-rpi-cm0.dts, bcm2835-sdhost.c, bcm2835-dma.c,
clk-raspberrypi.c, raspberrypi-power.c, rtc-ds1307.c). Changes inside the scope are listed in
docs/modules/power.md and storage.md ("Hardware bring-up checklist"). The items below are outside that scope.

## board.h (owner: kernel / shared) - medium, naming that already caused a wrong assumption
* `CZ_IOE_POWER_DIS 11`: offset 11 = pin PYG12, which M5Stack's pin table calls **LCD_RST**. It is the vendor
  powerfail driver's `disabled-gpios` (it holds the panel in reset while power collapses). It does not disable
  power; there is no software power latch on the board. Suggest `CZ_IOE_LCD_RST 11 /* PYG12, active low */`
  (services/power/shutdown.c uses a local alias `IOE_LCD_RESET`, so only the define needs renaming).
* Suggest documenting the other expander pins from the same table so nobody drives them by mistake:
  offset 1 PYG2 HW_DET, offset 4 PYG5 PWR_DET, offset 5 PYG6 MIC_SW, offset 12 PYG13 HAT_EN,
  **offset 13 PYG14 PWR_EN (never touch: undocumented power gate)**.
* `CZ_GPIO_POWERFAIL 6`: M5Stack's name for CM0 GPIO6 is `SW_DET` (power switch position, high = ON).

## m5ioe1.c (owner: UI review) - FYI
* Nothing required. The config read-back guard (`cfg_ok`) already prevents rewriting pins we do not own.
  Please keep offset 13 (PWR_EN) out of any boot-time writes and keep LCD_RST (offset 11) released at
  boot: shutdown.c drives it low on power fail, and m5ioe1.c's boot sequence is what releases it.

## soc (drivers/soc/dma.c) - low
* Linux' SDHOST DMA spec is `dmas = <&dma (13|(1<<29))>` (bcm270x-rpi.dtsi): bit 29 lands in the channel CS as
  `DIS_DEBUG` (disable the debug pause signal). `cz_dma_start()` writes CS = ACTIVE|WAIT_WRITES|PRIORITY(8)|
  PANIC(15) without it. Only matters with a JTAG debugger halting the ARM, but costs nothing: add bit 29 for
  the SDHOST (DREQ 13) channel.

## config (config/config.txt) - must stay as it is
* services/power now changes the ARM clock with turbo handling ON (`skip_turbo = false`, as Linux'
  clk-raspberrypi.c). That is only safe for the SPI/I2C dividers because `core_freq=250` and `core_freq_min=250`
  are both set: please keep them equal. pm.c detects a moving core clock and pins the CPU to its minimum.
* `arm_freq=1000`, `arm_freq_min=600`, `over_voltage` / `over_voltage_min` unset (firmware defaults 1.35 V turbo /
  1.2 V idle) match the Zero 2 W defaults.
