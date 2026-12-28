# Cardputer Zero hardware (as used by CardputerOS)

Source of truth: `tools/cache/ref/m5stack-linux-dtoverlays/modules/CardputerZero/cardputerzero-v5-overlay.dts`
(M5Stack's Linux overlay, clone of github.com/m5stack/m5stack-linux-dtoverlays). Vendor Linux drivers for every
part are in `tools/cache/ref/m5stack-linux-dtoverlays/modules/<part>/` — read them for register sequences.
A bare-metal (Circle based) boot splash that drives the LCD is in `tools/cache/ref/circle-boot-splash/`.

| Block | Part | Bus / pins | Notes |
|---|---|---|---|
| SoC | Raspberry Pi CM0 (RP3A0 = BCM2710A1, 4x Cortex-A53 @1 GHz, 512 MiB) | | Peripherals at 0x3F000000, local at 0x40000000. Firmware (bootcode.bin/start.elf) boots `kernel8.img` at 0x80000 in AArch64 |
| LCD | ST7789V, 320x170 RGB565 (landscape), 1.9" | SPI0 CE0 (GPIO8), MOSI GPIO10, SCLK GPIO11, DC GPIO25, up to 60 MHz | panel RAM offset: 35 rows (`vback-porch = 35`) in the 240x320 controller; vendor driver `modules/st7789v-1.0/` |
| Backlight | PWM from M5 IO expander | m5ioe1 PWM ch 3, 50 µs period | brightness table 0..50000 ns |
| Keyboard | TCA8418 5x10 matrix | I2C1 @0x34, INT GPIO27 (active low, pull-up), reset m5ioe1 IO2 | keymaps (3 layers) in the overlay; vendor driver `modules/tca8418-1.0/` |
| IO expander | M5Stack "m5ioe1" | I2C1 @0x4F | 16 GPIO + PWM; LEDs Sym=IO10, Caps=IO7, Fn=IO8 (active low); IO11 power disable; driver `modules/m5ioe1-1.0/m5ioe1.c` |
| Audio codec | Everest ES8389 ("es8390" compatible) | I2C1 @0x10; I2S = PCM block GPIO18 BCLK, 19 LRCLK, 20 DIN, 21 DOUT (ALT0); SoC is bit/frame clock master | MCLK 12.288 MHz (fixed-clock in DT); driver `modules/es8389-1.0/`, machine driver `modules/CardputerZero/cardputerzero-audio.c` |
| Speaker amp | simple amplifier | enable GPIO24 (active high) | mute when headphones present |
| Headphone detect | | GPIO17 (pull-up) | |
| RTC | Epson RX8130 | I2C1 @0x32 | |
| Fuel gauge | TI BQ27220 | I2C1 @0x55 | 1750 mAh design capacity, 10 mΩ sense; `modules/bq27220-1.0/` |
| Power fail | | GPIO6 falling edge | debounce 500 ms; m5ioe1 IO11 |
| Infrared LED | MHS153IRCT behind an N-MOSFET | GPIO12 (high = on; PWM0 channel 1 = ALT0), 100 kΩ pull-down | schematic V0.6.1 page 7; vendor config `gpio-ir-tx,gpio_pin=12`. [modules/ir.md](modules/ir.md) |
| Infrared receiver | XL-IRM-V838M3, 38 kHz | GPIO13 (low = carrier seen); the external pull-up R99 is not fitted: internal pull-up | always powered (`IR_3V3`); vendor config `gpio-ir,gpio_pin=13,gpio_pull=up` |
| Grove | | GPIO4 (fun), 5V out via m5ioe1 IO3 | |
| WiFi | CYW43436 (CM0 wireless) | SDIO on Arasan EMMC controller, GPIO34-39 ALT3 | firmware `brcmfmac43436-sdio.bin` + `.txt` + `.clm_blob` (from RPi-Distro/firmware-nonfree) |
| Bluetooth | same chip | PL011 UART0 on GPIO30-33 ALT3 (CTS/RTS) | patch `BCM43430B0.hcd`/`BCM4343A2.hcd` (bluez-firmware), reset via firmware expander GPIO |
| SD card | | SDHOST on GPIO48-53 ALT0 | FAT32 boot partition. The socket's detect switch is not connected (schematic V0.6.1, page 6, U17 pin 9) and its 3.3 V is always on, so a pulled card shows only when a command gets no answer |
| Debug UART | mini UART | GPIO14 TX / GPIO15 RX, 115200 | `enable_uart=1` |
| USB switch | SW2 `USB_SW` + FSW7227 mux | CM0 USB (DWC_otg, IRQ 9) | **Slave**: right USB-C (device mode). **Host** (green LED on): the hub, and Q4 grounds the CM0's ID pin (`USB_OTG`). No GPIO reads the switch, and `GOTGCTL.ConIDSts` does not follow it on the device; the OS looks for the hub instead. See [modules/usb-host.md](modules/usb-host.md) |
| USB hub | Genesys GL852G, 4 ports | upstream = CM0 USB on Host; `RST#` = `PYG3_KB&HUB_RST` (m5ioe1, shared with the keyboard reset) | self-powered (VSYS_3V3). Port 1 = SR9900A, 2 = USB-A, 3 = left USB-C, 4 = HAT P0/P1 |
| Wired LAN | CoreChips SR9900A (0fe6:9900), 100BASE-TX, RJ45 | hub port 1 | configuration 2 = CDC ECM (configuration 1 = vendor RTL8152-style protocol); always powered |
| IMU | Bosch BMI270 (accel + gyro), on V0.5+ boards with a Bosch BMM150 magnetometer behind the BMI270's aux I2C | I2C1 @0x68 (BMM150 @0x10 on the aux bus); INT1/INT2 not wired | `IMU_3V3` via a ferrite from 3V3; vendor overlays `modules/imu-1.0/bmi270*_overlay.dts` (V0.3: BMI270 only). Needs the 8 KiB Bosch configuration image (`/sd/firmware/bosch/bmi270-config.bin`). Not on the Lite. [modules/imu.md](modules/imu.md) |
| Camera | Sony IMX219 (8 MP) on the 22-pin FPC (JP5) | CSI-2 on CSI1 (Unicam, 2 lanes, IRQ 39, power domain 14, `CM_CAM1` clock); control on I2C0 = BSC0, GPIO44 SDA / GPIO45 SCL (ALT1) @0x10; `CAM_GPIO` = GPIO40 (enable, active high) | `CAM_3V3` from an always-on LDO (U36, VSYS_5V); vendor config `dtoverlay=imx219`. V0.3 boards powered it from GPIO16 (`camera-gpio16-high`); on V0.6.1 GPIO16 is the IO expander reset (`G16_PY32_RST`). Not on the Lite. [modules/camera.md](modules/camera.md) |

I2C1 = BSC1 controller on GPIO2 (SDA) / GPIO3 (SCL), 100 kHz. I2C0 = BSC0 on GPIO44/45 (camera only, pins
released while the camera is off).

**Cardputer Zero Lite**: the same board without the camera and the IMU. CardputerOS probes both at boot and
hides the Camera and Level apps when they do not answer; nothing needs configuring.

## Keyboard matrix (TCA8418 row,col -> key), base layer

```
visual row 0:  1(4,4) 2(0,0) 3(0,1) 4(0,2) 5(0,3) 6(0,4) 7(0,5) 8(0,6) 9(0,7) 0(0,8) BS(0,9)
visual row 1:  Sym(4,3) Q(1,0) W(1,1) E(1,2) R(1,3) T(1,4) Y(1,5) U(1,6) I(1,7) O(1,8) P(1,9)
visual row 2:  Aa/Shift(4,1) A(2,0) S(2,1) D(2,2) F(2,3) G(2,4) H(2,5) J(2,6) K(2,7) L(2,8) Enter(2,9)
visual row 3:  Fn(4,2) Ctrl(3,0) Alt(3,1) Z(3,2) X(3,3) C(3,4) V(3,5) B(3,6) N(3,7) M(3,8) Space(3,9)
side buttons:  Esc(4,0)  Tab(4,9)
```
Sym layer (`linux,keymap1`) gives punctuation/keypad, Fn layer (`linux,keymap2`) gives F-keys, arrows
(Fn+; . , / style positions: Up=(2,3) Left=(3,2) Down=(3,3) Right=(3,4)), media keys, brightness/volume.
See the overlay for the complete tables (they use Linux key codes = `CZ_KEY_*` in `include/cz/keys.h`).

## Emulator mapping
QEMU `raspi3ap` (512 MiB, Pi 3A+) is used as the CPU/SoC model: UARTs, timers, IRQ controllers, mailbox,
GPIO, DMA, SDHCI/SDHOST (SD card image), RNG are emulated by QEMU. Board devices QEMU lacks (ST7789, TCA8418,
ES8389, CYW43, BQ27220, RX8130) are replaced by paravirtual devices in shared memory (`include/cz/pv.h`)
served by the emulator bridge (`emu/`), which renders into the CardputerZero emulator skin.
