# Requests from the UI hardware bring-up review (LCD, keyboard, IO expander)

Scope of the review: drivers/display, drivers/input, drivers/board/m5ioe1.c, checked against
`tools/cache/ref/m5stack-linux-dtoverlays` (v5 overlay, panel-mipi-dbi-m.c + `.bin`, tca8418_keypad_m5stack.c,
m5ioe1.c), the TI TCA8418 datasheet (SCPS215G) and M5Stack's bare-metal splash
(`tools/cache/ref/circle-boot-splash/app/cardputerzero-splash`, which ran on the real board).
Changes made inside the scope are listed in docs/modules/display.md and input.md ("Hardware bring-up checklist").
The items below are outside that scope.

## soc (drivers/soc/spi.c) - medium
* `cz_spi_write_dma(..., done, arg)`: `done()` has no result.  When the soc watchdog aborts a stuck DMA
  (`abort_job(-CZ_ETIMEDOUT)` in `done_thread`), `s.done` is still set, so the caller's `done()` runs exactly as
  for a successful transfer.  The ST7789 driver now detects this by timing (completion > wire time + 150 ms =
  failed, band resent polled, DMA given up after 2 failures in a row), but an explicit status would be better:
  e.g. `int cz_spi_last_dma_result(void)` or a `done(void *arg, int result)` variant.
* SPI DMA has never run on hardware.  First thing to check on the board: `lcd` after boot must show
  `errors 0` and `dma chunks` > 0; the log line `st7789: SPI DMA ... resending polled` means the DMA path
  (DLEN + TA|DMAEN|ADCS, DREQ 6/7, 32-bit FIFO words, GPIO-held CE0) does not complete.

## board.h (owner: kernel / drivers/board) - low, naming only
* `include/cz/board.h`: `CZ_IOE_KBD_RESET 2 /* m5ioe1 IO2 = TCA8418 reset */` - the value (DT offset 2) is
  right, but the vendor pinctrl name of offset 2 is "IO3" (names are offset+1; e.g. `grove_5v_out_pin: IO4`
  is `<&m5ioe1 3 0>`).  Same for `CZ_IOE_POWER_DIS 11 /* m5ioe1 IO11 */` (= "IO12").  Suggest
  "m5ioe1 offset 2 (pinctrl IO3)" to avoid wiring confusion during bring-up.

## config (config/config.txt) - optional
* The TCA8418 INT (GPIO27) is open drain and the v5 overlay relies on the SoC pull-up (`brcm,pull = <2>`);
  GPIO27's reset default is pull-DOWN.  drivers/input sets the pull-up itself before talking to the chip, so
  nothing is required; `gpio=27=ip,pu` would only make the line idle high from firmware time on.

## power (services/power) - FYI
* m5ioe1 register writes are now paced (>= 1 ms before the next transfer, as M5Stack's bare-metal splash does:
  "py32io16 needs processing time").  `board_off()` in shutdown.c does ~8 writes = ~8-10 ms more.
* Linux' m5ioe1 `shutdown()` disables all four PWM channels and turns the ext-5V pin (offset 12) into an
  input; `board_off()` turns the backlight PWM off and drives Grove/ext 5V low, which is equivalent.
* Keyboard LED modes (0xBD-0xBF) exist from the v5 overlay on.  On boards with older expander firmware (v3
  overlay: LEDs only as GPIOs, offsets 8 = Sym, 7 = Caps, active low) the LEDs would stay dark; `power ioe`
  shows `fw` / `hw` versions to tell.
