# soc: BCM2837 SoC drivers (mailbox, clocks, GPIO, I2C, SPI, DMA, UART0, RNG, watchdog)

Owner paths: `drivers/soc/**`, `include/cz/soc.h`, `tests/host/soc/**`.

## Files
| File | What |
|---|---|
| `drivers/soc/mbox.c` | Mailbox property interface: 1 KiB buffer in the DMA pool, mutex, `cz_mbox_*` helpers, cached `cz_soc_core_clock()` |
| `drivers/soc/clock.c` | General-purpose clock manager: GP0/1/2, PCM, PWM, CAM1 (`cz_clk_set/stop/get`) |
| `drivers/soc/gpio.c` | FSEL, pulls (GPPUD sequence), read/write, edge and level IRQs on banks 49/50 with per-pin callbacks |
| `drivers/soc/i2c.c` | BSC1 (GPIO2/3) at 100 kHz, and BSC0 (GPIO44/45, camera) on demand. Linux-style IRQ state machine with a polled fallback |
| `drivers/soc/spi.c` | SPI0 (GPIO7-11 ALT0). Polled transfers and DMA TX for LCD frames |
| `drivers/soc/dma.c` | DMA channel allocator (firmware mask), per-channel completion IRQ and callbacks, `cz_dma_memcpy` |
| `drivers/soc/uart0.c` | PL011 for BT: GPIO30-33 ALT3, RTS/CTS, IRQ-driven 4 KiB RX ring, IRQ TX. **Hardware only** |
| `drivers/soc/misc.c` | HW RNG; PM watchdog: reboot, power off (RSTS partition 63), timer start/kick/stop |
| `drivers/soc/hwinfo.c` | `hwinfo` shell command |
| `drivers/soc/soc_calc.c` | Portable math, unit tested on the host: CM dividers, SPI CDIV, I2C timing, UART divisors, revision decoding |
| `drivers/soc/soc_priv.h` | `soc_rd/soc_wr` (a register model under `-DCZ_SOC_HOST_TEST`), pins, helpers |
| `drivers/soc/selftest.c` | QEMU self test, built only with `-D CZ_SELFTEST_SOC` |
| `tests/host/soc/run.sh` | Host unit tests: drivers compiled against register models, with ASan and UBSan |
| `tests/host/soc/qemu_test.sh` | Builds and runs the QEMU self test (reboot + power off included) |

## API notes (the full list is in `include/cz/soc.h`; the original contract is unchanged and the additions are appended)
* **Mailbox**:
  * `cz_mbox_property(buf, size)` runs in thread context only, any number of tags.
  * `cz_mbox_call_tag(tag, buf, req_len, buf_len)` runs a single tag. It returns the response length, or -ENOSYS when the firmware does not know the tag.
  * The helpers include revision, serial, MAC, memory, clocks (current, measured, min, max, set), power/domain state, temperature, throttled, the expander GPIO and `cz_mbox_get_dma_channels`.
  * `cz_soc_core_clock()` caches the core clock and drops the cache on `set_clock_rate(CORE)`.
  * The early polled mailbox in `kernel/core/platform.c` is unchanged.
* **Clocks**: `cz_clk_set(CZ_CM_PCM, 64*48000, &hz)` picks between PLLD (500 MHz) and the oscillator (19.2 MHz).
  * It uses integer dividers when they are exact, otherwise MASH-1 (DIVI ≥ 2). The error limit is 10 ppm, and anything over 1% is refused.
  * 3.072 MHz gives PLLD 162+3115/4096 = 3 071 998 Hz (-0.6 ppm). 2.8224 MHz gives PLLD 177.x, within 1 ppm.
  * `cz_clk_get` returns 0 while the clock is stopped. The sequence is stop, wait for !BUSY (KILL as the fallback), DIV, CTL(SRC|MASH), ENAB.
* **GPIO**:
  * `cz_gpio_read` is a single GPLEV read, so it is IRQ-safe.
  * `cz_gpio_irq(pin, CZ_EDGE_*|CZ_LEVEL_*, cb, arg)` runs callbacks in IRQ context. Level triggers are one-shot: they are disabled before the callback runs, and `cz_gpio_irq_rearm(pin)` turns them back on.
  * `CZ_EDGE_NONE` removes a callback. The bank IRQ (49/50) is registered lazily.
* **I2C (BSC1)**:
  * `write/read/write_read/reg_*` take an internal mutex and run in thread context.
  * `write_read` uses a repeated START: the read message is started when the write's last byte enters the FIFO.
    The write's last bytes go in at most 8 at a time, so that with the read already queued they can never
    fill the FIFO to the RXR level (12).
  * FIFO refill on TXW, received data taken on RXR (3/4 full while a read is underway) or DONE, done on DONE,
    NACK gives -EIO. More data than asked for ends the transfer with -EIO.
  * **The FIFO is shared by both directions**, and its level flags (TXD, RXD, TXE, RXF) do not say which
    direction the bytes are going. Once the read is queued, the write's unsent bytes still set RXD, so the driver
    never treats RXD alone as received data.
  * **IRQ 53 is shared by the BSC controllers**, so the handler also runs for a controller that did not ask. It acts
    on each controller's status alone. Before December 2026 it took data on RXD. With the camera bus busy, it
    could then take the register address of a board-bus `write_read` out of the FIFO. The controller then read
    on, nobody emptied the FIFO, and RXR interrupts (about 930,000 a second) froze the device. That was the Camera
    app freeze when Tab or G was pressed in a bright scene (see HW_BRINGUP, run 26).
  * Clock stretching longer than 35 ms (CLKT) gives -ETIMEDOUT. A software deadline (9 bit-times per byte ×2 + 100 ms) clears the controller and, on hardware, recovers SDA with 9 clocks plus a STOP.
  * `cz_i2c_write(addr, NULL, 0)` and `cz_i2c_probe` do a quick write. `cz_i2c_set_speed(0)` sets 100 kHz.
* **Other I2C buses**: `cz_i2c_bus_write/read/write_read(bus, ...)`, `cz_i2c_bus_stats`,
  `cz_i2c_bus_release`. `CZ_I2C_BUS_BOARD` (1) is BSC1, the bus of the `cz_i2c_*` calls.
  `CZ_I2C_BUS_CAM` (0) is BSC0 on GPIO44 SDA / GPIO45 SCL (ALT1), the camera's control bus.
  * The same state machine serves both controllers, each with its own mutex and statistics.
  * BSC0 is set up on its first transfer: pins to ALT1 with pull-ups, 100 kHz.
  * `cz_i2c_bus_release(CZ_I2C_BUS_CAM)` turns the controller off and the pins back into inputs
    without pulls, so nothing leaks into a powered-down camera.
* **CAM1 clock** (`CZ_CM_CAM1`, CM offset 0x48): the Unicam CSI1 "lp" clock. Its divider has only
  4 integer bits, so `cz_clk_set` refuses fractional dividers, MASH and dividers above 15.
* **SPI0**:
  * CS 0/1 are the native CE0/CE1. CS 2 is GPIO22, driven by software, with the native CS field set to an unused value.
  * CDIV is computed from the live core clock: rounded up and even, so the bus never runs faster than asked.
  * `cz_spi_transfer` is polled. In IRQ context or with IRQs masked it never blocks: it takes the bus only if it is free, otherwise it returns -EBUSY.
  * `cz_spi_abort()` is IRQ-safe. It stops an in-flight DMA, restores CE0/CE1, releases the bus and drops the pending `done` callback. It is meant for the panic screen.
  * `cz_spi_actual_hz`, `cz_spi_wait_idle`.
* **SPI DMA method** (`cz_spi_write_dma`, documented at the top of `spi.c`):
  * Two channels are used: TX (DREQ 6, memory → FIFO) and RX (DREQ 7, FIFO → a dummy word, INTEN). RX DMA is required because the SPI stalls when its RX FIFO is full, and RX completion means the last bit is on the wire.
  * The CPU writes DLEN and `CS=TA|DMAEN|ADCS`, then starts RX and then TX.
  * Frames are split into 65532-byte chunks, each chained from the RX completion IRQ.
  * CS is held low across all chunks: the chosen CE pin is switched to a GPIO output for the transfer, so the panel sees one burst.
  * The `len % 4` tail is sent polled from the IRQ. With a `done` callback the call returns immediately, and `done` runs in the `spi` thread. Without one, the call blocks.
  * Buffers outside the DMA pool are cleaned from the cache first (any address: on hardware the heap's second pool above the DMA pool is cacheable).
  * `cz_spi_write_dma_parts`: one job of several DMA parts under one chip select. A part is a piece of memory or a rectangle of a larger picture (2D DMA, on a full channel). At the end of a part the IRQ asks `next()` for the following one; `next()` may send a few bytes
    first with `cz_spi_part_cmd()` (the LCD: the window of the next strip, 6 bytes at 10 MHz).
  * `cz_spi_last_dma_result()`: inside `done()` the result of that transfer (0, -EIO on a DMA error, -ETIMEDOUT when the `spi` thread's watchdog aborted it; `done()` is still called), elsewhere the result of the last finished DMA transfer.
* **DMA**:
  * The allocator honours the firmware channel mask (mailbox; fallback 0x7F35 on hardware).
  * `cz_dma_set_callback(ch, fn, arg)` sets an IRQ-context callback. IRQ 16+ch serves channels 0-10; channels 11-14 share IRQ 27.
  * `cz_dma_wait(ch, ms)`, `cz_dma_error`, `cz_dma_is_lite`, `cz_dma_max_len`, the inline `cz_dma_cb_setup`, and the `CZ_DMA_TI_*`/`CZ_DREQ_*` macros.
  * `cz_dma_memcpy(dst, src, len)` handles cacheable buffers: the CPU copies partial cache lines and the DMA engine copies the rest.
* **UART0 (BT)**: baud from `CZ_CLK_UART`, raised to 48 MHz if needed. `cz_uart0_read(buf, n, timeout)` returns 0 on timeout. All functions return -ENODEV unless `cz_platform()==CZ_PLATFORM_HW`, because QEMU uses the PL011 as the console.
* **RNG**:
  * `cz_hwrng_read` never sleeps and is IRQ-safe. It returns whatever the FIFO holds right now (a short read; 0 during warm-up). This matches the crypto agent's request.
  * `cz_hwrng_read_full(buf, len, timeout_ms)` sleeps until `len` bytes are ready. The generator is started at `CZ_INIT_BUS`.
* **Watchdog**:
  * `cz_watchdog_reboot()` sets partition 0. `cz_watchdog_poweroff()` sets partition 63 (RSTS 0x555), which halts in firmware; QEMU exits.
  * `cz_watchdog_start(ms ≤ 15999)` / `kick` / `stop`.
* **Shell**: `hwinfo` prints the board (decoded revision), serial, MAC, firmware, memory split, clocks, temperature and limit, throttling, DMA mask/usage, i2c/spi/uart statistics, and the active CM clocks.

## Tests
* `tests/host/soc/run.sh`: **PASSED, 182 checks**. It covers:
  * CM dividers (PCM 48k/44.1k, integer/oscillator choice, range), SPI CDIV, I2C timing, UART divisors, RSTS partition, revision decoding, throttled string.
  * GPIO FSEL/SET/CLR/pull sequence and ISR dispatch (edge, one-shot level, bank 1, removal).
  * I2C against a BSC model with hardware semantics (one 16-byte FIFO whose RXD/TXD flags ignore the direction,
    repeated START on ST while TA, NACK, CLKT, stuck bus), in IRQ and polled modes. The model also runs with
    the shared IRQ line held by another controller, so the handler runs with nothing to do and right after each
    real interrupt. The old driver fails that pass. The model counts any read queued with 12 or more bytes in the
    FIFO.
  * SPI polled transfers with every CS, the DMA path with a mock engine (CB fields, DLEN, 65532-byte chunks, CS continuous across chunks, tail bytes), async/abort/IRQ-masked use, and the timeout.
* `tests/host/soc/qemu_test.sh`, run with `-device ds1338,bus=i2c-bus.1,address=0x68 -device w25q32,bus=spi`: **SOC SELFTEST PASSED (191 checks)**, then the watchdog reboot, then "SOC SELFTEST REBOOT OK", then the watchdog power off (QEMU exits by itself).
  * It covers the mailbox, GPIO, RNG, CM registers, DMA (64 KiB mem→mem plus IRQ, chained CBs, allocate all, `cz_dma_memcpy` with unaligned cacheable buffers), and I2C empty-bus NACKs plus ds1338 write/read-back (repeated START) in both modes.
  * It also covers SPI JEDEC id `ef 40 16`, mode 3, CS2, and the DMA write path: chunking, IRQ chaining, CS handling, and blocking/async/back-to-back calls. QEMU's DMA runs without DREQ and its SPI ignores DMAEN, so the bytes on the wire are not checked in QEMU; the host tests check them.
  * Without the extra devices it still passes (170 checks).
* Boot: `czrun --expect "boot complete"` passes. `hwinfo` output was checked in the emulator.

## QEMU 11.1.3 vs hardware (what is *not* verified in emulation)
* **Hardware only, untested**:
  * UART0/BT.
  * GPIO edge/level IRQs and pulls (QEMU has no EDS/REN/FEN/PUD; covered by host tests only).
  * The SPI DMA data path (QEMU SPI ignores DMAEN; covered by host tests).
  * The real I2C repeated-START timing (QEMU ends every message with STOP). On the device, `stallcheck i2c S`
    (a `-D CZ_STALLCHECK` build, Camera app open) loads both buses at once and checks every answer.
  * CM clock output (QEMU has no BUSY). The BUSY warnings are silenced off hardware.
  * The watchdog countdown (QEMU 11.1.3 resets as soon as RSTC is written, so the start/kick/stop test runs only on hardware).
  * SDA bus recovery.
* QEMU DMA quirks handled: the DEBUG register is not W1C, so it is written on hardware only and errors come from CS.ERROR. Chained CBs can produce a single IRQ.
* Assumptions:
  * PLLD runs at 500 MHz.
  * The core clock is fixed while I2C/SPI run (the dividers are recomputed per transfer for SPI and at init/set_speed for I2C).
  * The BCM2835 I2C clock-stretch erratum is not worked around. Devices that stretch on non-final bits can misbehave, as on Linux.

## Requests
See `docs/requests/soc.md`.

## Hardware bring-up checklist (review 2026-12-19)
References: BCM2835 ARM Peripherals + errata (eLinux), bcm2837.dtsi / bcm283x.dtsi / bcm2835-rpi.dtsi,
Linux i2c-bcm2835.c, spi-bcm2835.c, bcm2835-dma.c, bcm2835_wdt.c, bcm2835-mailbox.c,
raspberrypi/documentation (revision codes, legacy config: `init_uart_clock`, `disable_l2cache`).

**Fixed in this review**
* `soc_is_cacheable()` (soc_priv.h) returned false for every address >= 0x1A000000, so SPI DMA
  sources and `cz_dma_memcpy` buffers in heap pool 2 (cacheable, 0x1B000000-0x1C000000 on
  hardware, where TLSF puts large blocks first) got no cache clean/invalidate. Now: cacheable =
  not in the DMA pool.
* Revision decoding knows type 0x1b = CM0 (and 0x19 = 500/500+).
* `cz_spi_last_dma_result()` added (display reviewer request): async `done()` callers can tell a
  watchdog abort from success.

**Verified against the references, no change needed**
* Bus addresses: RAM via the 0xC0000000 L2-uncached alias everywhere (mailbox, DMA CBs and
  NEXTCONBK, SPI/SD/PCM buffers); FIFOs via 0x7E...; the ARM does not use the VC L2 on BCM2837.
* Mailbox: channel 8, write to MAIL1 (0x20) after MAIL1_STA (0x38) not full, read MAIL0 (0x00) after
  MAIL0_STA (0x18) not empty; 16-byte aligned buffer in the non-cacheable DMA pool + DSB before the
  write.
* GPIO: GPPUD/GPPUDCLK sequence (BCM2837 has no GPIO_PUP_PDN registers); banks IRQ 49 (0-27),
  50 (28-45), 51 (46-53); EDS acked after level detect is disabled.
* I2C1: BSC1 0x3F804000, GPIO2/3 ALT0, CDIV = ceil(core/hz) rounded even (2500 = 100 kHz at
  250 MHz), FEDL = CDIV/16, REDL = CDIV/4, CLKT = 35 ms worth of SCL - all as Linux. Repeated START
  as Linux (next message started while TA with the last byte in the FIFO). Clock-stretch erratum not
  worked around: m5ioe1 is an MCU slave and may stretch; 100 kHz (vendor DT value) is the mitigation.
* SPI0: CDIV even (errata: not power of two), CS active low, DMA = DLEN register + TA|DMAEN|ADCS,
  TX DREQ 6, RX DREQ 7, 32-bit FIFO words, chunks <= 65532 (fits lite channels).
* DMA: firmware mask (fallback 0x7f35 = bcm2835-rpi.dtsi), channel 15 excluded, IRQ 16+n for 0-10,
  27 shared by 11-14, lite detection via DEBUG.LITE, ACTIVE needs a non-zero CONBLK_AD to start.
* Clocks: CM password 0x5A, PLLD_PER 500 MHz on BCM2835-2837, MASH-1 needs DIVI >= 2; PL011
  UARTCLK 48 MHz (`init_uart_clock` default), BT pins GPIO30-33 ALT3 with CTS/RXD pull-ups.
* Watchdog: RSTS partition bits as Linux `PM_RSTS_PARTITION` (63 -> 0x555 = halt), WDOG 10 ticks,
  RSTC WRCFG full reset. RNG: warm-up 0x40000 then RBGEN.

**Check first on the real board**
1. `hwinfo`: `Pi CM0 (type 0x1b)`, `core 250.0 MHz`, `uart 48.0 MHz`, `dma firmware mask` (expect
   0x7f35 or similar; note which channels SPI/SD/PCM got in `dmesg`).
2. I2C: `dmesg` must show es8389 (0x10), rx8130 (0x32), tca8418 (0x34) and m5ioe1 (0x4f) found;
   `hwinfo` line `i2c1 100000 Hz, N transfers, 0 nack, 0 timeout`. All NACK = pins/pull-ups;
   timeouts = SCL held low (bus recovery runs, logged).
3. LCD: `lcd` must show `errors 0` and `dma chunks` > 0. `SPI DMA ... resending polled` in `dmesg`
   means the DMA path does not complete (DREQ/DLEN/DMAEN); `cz_spi_last_dma_result()` tells -EIO
   (DMA error, see CS.ERROR/DEBUG) from -ETIMEDOUT (no RX DREQ).
4. Keyboard IRQ (GPIO27 level low) and power-fail (GPIO6 falling): `kbd` sees key events and
   `power` shows the IRQ total growing per key press only (a stuck level IRQ shows as low idle).
5. BT UART0 at 115200 then 3 Mbaud with RTS/CTS (`bt` reset/version).
6. `reboot` (partition 0) and `poweroff` (partition 63 halt) via the PM watchdog.

