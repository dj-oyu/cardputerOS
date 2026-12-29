# display — ST7789V LCD, backlight, panel power, PV display, boot splash

Owner paths: `drivers/display/**`, `tests/host/display/**`, `include/cz/display_lcd.h`.

## Files
| File | What |
|---|---|
| `drivers/display/st7789.c` | Real LCD backend (only when `cz_platform() == CZ_PLATFORM_HW`) |
| `drivers/display/pv_display.c` | Emulator backend (PV frame buffer at `CZPV_OFF_FB`) |
| `drivers/display/splash.c`, `splash_font.h` | Boot splash renderer (own 5x8 font), backlight curve, stats dispatcher |
| `drivers/display/lcd_cmd.c` | `lcd` shell command |
| `drivers/display/selftest.c` | Emulator self test, only with `-D CZ_SELFTEST_DISPLAY` |
| `include/cz/display_lcd.h` | `cz_display_splash_render()`, `cz_display_bl_permille()`, `cz_display_get_stats()` |

Users go through the display HAL in `include/cz/hal.h` (`cz_display_flush/wait_idle/set_backlight/set_power`).

## ST7789V backend
* Panel: SPI0 CE0 (GPIO8), mode 0, DC = GPIO25, no reset GPIO (the overlay's `reset-gpios` is commented out;
  GPIO27 named there is the keyboard INT), no TE. Pixel data: 62.5 MHz requested (`CZ_LCD_SPI_HZ`; the soc picks
  core clock / even divider, i.e. /4 at core_freq 250 MHz; 60 MHz and 41.7 MHz before run 59).
  Commands and parameters: <= 10 MHz (`ST7789_CMD_HZ`, 9.6 MHz at 250 MHz), as Linux' mipi_dbi does
  (`mipi_dbi_spi_cmd_max_speed()`: transfers <= 64 bytes at min(10 MHz, max)).
* Init sequence from the vendor panel-mipi-dbi blob `cardputerzero,st7789v_lcd.bin` (format: `"MIPI DBI"` +
  7 zeros + version 1, then `cmd, n, params...`; `cmd 0, n 1` = delay ms), decoded in the file header.
  Orientation MADCTL `0xA0` (MY|MV) = landscape 320x170; RAM rows 35..204 (`vback-porch = 35`), columns 0..319.
* Boot (worker thread "lcd", the init call itself only renders and queues the splash):
  SWRESET → 5 ms → SLPOUT → 5 ms → config → splash (one DMA) → DISPON → backlight. ~35 ms at 60 MHz
  (measured ≈45 ms at 41.7 MHz) after `CZ_INIT_DRIVER`. A settle pass at SWRESET+125 ms repeats SLPOUT + config
  (no-op normally; covers a warm reboot where the panel was awake and ignores SLPOUT for 120 ms).
* Pixels: RGB565, sent as they lie in memory (little-endian). The panel swaps the bytes (RAMCTRL `B0 00 F8`, ENDIAN): the datasheet names this for the parallel
  bus only, on this panel it works over SPI (looked at, runs 72 and 88). DMA chains send big-endian pixels, so `cz_st7789_raw_begin()` switches it off.
* Flush: a cacheable *shadow* mirrors the panel RAM. `flush()` diffs the rectangle against it and sends only
  changed rows/columns (up to 8 row bands, split when the unchanged rows in between cost > 384 bytes);
  unchanged flushes send nothing. The worker cleans the cache, sends CASET/RASET/RAMWR (polled) and lets 2D DMA read the
  rectangle out of the shadow (`cz_spi_write_dma_parts`); it sleeps on a semaphore meanwhile (CPU in WFI). DMA moves 4 bytes at a time, so
  windows start and end on even columns. `flush()` returns after 1.3 ms for a full picture (2.35 ms when the pixels were packed into a buffer first,
  run 88) and yields so the high-priority worker starts the DMA at once; the next flush waits for the end of the transfer before it writes the shadow;
  `wait_idle()` waits for completion.
* Strips: a change at least 48 rows high goes out in upright strips of 16 px, from the right edge to the left. The panel refreshes column by column (its 320 gate
  lines are our columns), so a new picture sent row by row met the refresh in a slanted line from the lower left to the upper right (seen by eye, run 86). A full
  picture takes 14.2 ms in strips (13.9 without), less than a refresh (16.7 ms at the 60 Hz the chip starts with; not measured). So strips started behind the
  refresh stay behind it, and only a start shortly before it shows an upright edge once: about 1 picture in 6 by calculation. There is no TE signal to wait for.
  `lcd strips [N|-N|0]` sets the width until the next boot (`-N` from the left, `0` row by row). DMA chains, the panic screen and the writes before the panel
  is lit are not cut. The next window of a strip is sent from the IRQ that ends the one before (`cz_spi_write_dma_parts`), so a thread
  that computes without yielding does not hold the picture up.
* Backlight: `cz_ioe_pwm_set(CZ_LCD_BL_IOE_PWM, permille)` with a CIE 1931 lightness curve
  (1%→4‰, 25%→44‰, 50%→184‰, 60%→281‰, 100%→1000‰; 0% = off). Kept off until DISPON and while asleep.
* `cz_display_show(px)` sends a whole picture from the caller's memory in the same way: no comparison, no copy. The next flush sends its whole picture.
  Applications use `cz_gfx_direct()`. `lcd test show` sends the test picture this way and must look like `lcd test`; `lcd` counts the pictures.
* Power: `set_power(false)` = backlight off → finish transfer → DISPOFF → SLPIN. While off, flushes only update
  the shadow and record dirty rects (no SPI traffic). `set_power(true)` = SLPOUT → write pending rects →
  wait until SLPOUT+120 ms (rects that arrive meanwhile are written too) → DISPON → backlight. The 120 ms
  SLPIN↔SLPOUT distances are enforced. The panel never shows stale content on wake.
* Panic path: with IRQs masked (or in IRQ context) `flush()` is fully polled and synchronous.
* No SPI DMA available (`-CZ_ENOSYS`): falls back to polled transfers.
* SPI DMA failing on the board: a transfer without completion within 600 ms + wire time
  (then `cz_spi_abort()`), one that the soc watchdog aborted (`cz_spi_last_dma_result()`; that its end is told late
  says nothing, a TLS handshake may have kept the CPU) or one that cannot be started counts as failed: the band is sent again polled (window + data),
  so the panel content stays right; after 2 failures in a row DMA is given up for good (`lcd`: errors > 0).

## PV backend
Compares against the PV frame buffer and copies only changed spans; `dirty_*` = bounding box of what changed,
`frame_seq` is bumped only when something changed. `backlight` (0..100) and `power` fields are set by
`set_backlight`/`set_power`; frames keep updating while off (the bridge shows black). Splash at `CZ_INIT_DRIVER`.

## `lcd` shell command
`lcd` (status + stats), `lcd on|off`, `lcd bl <0-100>`, `lcd splash [text]`, `lcd test` (colour bars, grey ramp,
1-px checker, red border: checks offsets/orientation/byte order on hardware).

On hardware, `lcd recover` sleeps and software-resets the panel, replays the
panel configuration including inversion and RAMCTRL, then transfers the whole
shadow before DISPON. An active raw DMA owner or startup makes the command
unavailable. Direct show buffers are caller-owned and cannot be replayed.
The board driver requests the same recovery after a successful EXT 5V rising
edge, outside the IO expander lock. A sleeping display stays asleep until wake.

## Tests
* `tests/host/display/run.sh` — both suites; `--host-only` for the first.
  1. Host unit test: real `st7789.c` + `splash.c` + `kernel/hal/hal.c` against a cooperative mock
     kernel (pthreads + global lock: threads switch only at blocking calls) and mock SPI/GPIO/DMA/PWM that record
     the wire stream; DMA completes asynchronously at 60 MHz wire speed and fails the test if the source buffer
     changes mid-transfer. The stream is replayed into an ST7789 RAM model. Checks: command sequence = vendor
     blob (parsed from `tools/cache/ref/...bin`), delays, window/offset commands for many rects incl. clipping
     and corners, byte order, diff/skip/bands, async behaviour, backlight curve/ordering, sleep/wake sequences
     and 120 ms rules, RAM content at DISPON after wake (incl. a flush during the settle time), panic path,
     SPI rates (commands <= 10 MHz, pixels at full speed), DMA hang / late-abort fallback, no-DMA fallback.
     Mutation-checked (wrong offset/byte order/missing waits/command rate are caught).
  2. Emulator test: builds `build/display/selftest` with `-D CZ_SELFTEST_DISPLAY` (UI modules skipped) and runs
     `tests/host/display/pv_test.py`, which checks PV fields and frame buffer from the host after each guest step
     (minimal dirty rects, no seq bump when unchanged, clipping, backlight/power fields) and saves
     `build/display/pv_splash.png`, `pv_selftest_done.png`.
* Manual: `python3 tools/emu/czrun.py -k build/display/kernel8.img --run 'wait boot complete; shot build/display/a.png; serial lcd test\n; sleep 1; shot build/display/b.png'`.

## Hardware-only / untested
Everything in `st7789.c` is untested on a real panel (no SPI device in QEMU): init timing, MADCTL/offset 35,
inversion, real SPI clock and DMA, backlight PWM levels. Use `lcd test` first on hardware. The warm-reboot
settle pass is a datasheet-based precaution.

## Limitations / TODO
* One transfer at a time (the next flush waits). No TE signal: strips make tearing rarer, not impossible.
* Panic flush during a running multi-chunk SPI DMA: the soc continues chunks from its IRQ, so with IRQs masked
  the polled path waits up to 0.5 s for the bus and may then block in `cz_spi_transfer`.
* `lcd splash/test` bypass the GUI's frame buffer; the UI repaints on its next change.

## Hardware bring-up checklist
Review of 2026-12-19 against the vendor stack (v5 overlay `cardputerzero-v5-overlay.dts` fragment@4, the blob
`st7789v-1.0/cardputerzero,st7789v_lcd.bin`, `panel-mipi-dbi-m.c`, mainline `drm_mipi_dbi.c`) and M5Stack's
bare-metal splash (`circle-boot-splash/app/cardputerzero-splash`, run on the real board: same SPI pins, MADCTL
0xA0, row offset 35, 5 ms SWRESET/SLPOUT delays, PWM4 backlight after `GPIO_DRV` = push-pull).

Verified, no change needed:
* Wiring: SPI0 CE0 = GPIO8 (`cs-gpios <&gpio 8 1>`), DC = GPIO25, mode 0 (no `spi-cpol/cpha`), 60 MHz max.
  No LCD reset line (commented out in the overlay; GPIO27 is the TCA8418 INT - never drive it). No TE.
* Init: the decoded blob is byte-identical to `panel_config` (host test parses the `.bin`): 3A 55, 36 A0,
  B2 05 05 00 33 33, B7 75, C2 01 FF, C3 13, C4 20, BB 22, C5 20, D0 A4 A1, E0/E1 (14 bytes each), 21 (INVON),
  then 29.  Delays: blob = SLPOUT + 120 ms; Linux adds SWRESET + 120 ms before it (no reset GPIO).  We use
  5 ms + 5 ms (like the Circle splash) plus a settle pass (SLPOUT + config again at SWRESET + 125 ms).
* Geometry/colour: 320x170, CASET 0..319, RASET 35..204 (`vback-porch = 35` -> mipi_dbi `top_offset`),
  MADCTL 0xA0 (MY|MV, RGB order), COLMOD 0x55, INVON. RGB565 (mipi_dbi swaps
  the bytes because BCM2835 SPI has no 16-bit words; ours lets the panel do it, RAMCTRL).
* Backlight: m5ioe1 PWM channel 3 (= PWM4, registers 0x21/0x22), 20 kHz (`pwms = <&m5ioe1 3 50000 0>`),
  normal polarity, 12-bit duty, enable bit 7. Vendor default level 75 % duty; ours 60 % perceptual = 28 %.
* SPI usage: DC changes only after `cz_spi_transfer()` returned (it waits for CS.DONE) or after the DMA
  completion; CS is released between command and parameters (as in Linux); the cache is cleaned before a transfer,
  `cz_dma_start()` issues a DSB.

Changed in this review:
* Commands/parameters at <= 10 MHz (Linux behaviour), pixels at full speed.
* DMA failure detection + polled resend + permanent polled fallback (see above).

Verify first on the device (in this order):
1. `power ioe`: m5ioe1 answers (`(hardware)`, rev/hw/fw), `od 0000`, `pwm 20000 Hz`, ch3 on after boot.
   Backlight dark? `lcd bl 100` -> ch3 4095; still dark = PWM pin / MOSFET (Circle: needs `GPIO_DRV` = 0).
2. `lcd`: `state on`, `errors 0`, `dma chunks` > 0. Errors -> SPI DMA problem (log says which); the screen
   should still work via the polled fallback.
3. `lcd test`: colour bars white/yellow/cyan/green/magenta/red/blue/black left to right (wrong colours =
   byte order or BGR; all inverted = INVON), red 1-px border fully visible on all four sides (missing/shifted
   rows = row offset 35 wrong; mirrored text = MADCTL), grey ramp smooth, 1-px checker without stripes.
4. Warm reboot (`reboot`) and `lcd off` / `lcd on`: the picture must come back without garbage.
5. Specks, shifted lines or wrong colours: `lcd hz 417` until the next boot (41.7 MHz, 20.9 ms a full frame
   instead of 13.9), `-DST7789_SPI_HZ=60000000` for good. 62.5 MHz is the ST7789V's limit (16 ns a bit). Run 59: colour bars and the DMA-chain cube looked right by eye at this clock on one device (minutes, room temperature).

