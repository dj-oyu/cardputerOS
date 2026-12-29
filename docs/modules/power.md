# power: board drivers, power manager, CPU governor, shutdown

Owner: power agent. Code: `drivers/board/` (CZ_INIT_BOARD) and `services/power/` (CZ_INIT_SERVICE).
Headers: `include/cz/board_ioe.h`, `include/cz/board_power.h`, `include/cz/power_pm.h`, and the core
`cz_pm_*` / `cz_ioe_*` / `cz_battery_*` / `cz_rtc_*` / `cz_reboot` / `cz_poweroff` declarations in `cz/services.h`.

## Files

| File | What |
|---|---|
| `drivers/board/m5ioe1.c` | M5 IO expander (I2C 0x4F): GPIO dir/write/read/pull/open-drain, 4x PWM (12 bit, global freq), keyboard LED modes. Boot: keyboard reset released, LEDs off, Grove/ext 5 V off, PWM 20 kHz. Without hardware it runs a register shadow model (the `power ioe` dump still works) |
| `drivers/board/rx8130.c`, `rtc_util.[ch]` | RX8130CE RTC (0x32) → `cz_rtc_get/set`: BCD, VLF (time lost) → `-CZ_EINVAL`, STOP-protected writes, 2000–2099. Boot: control1 = INIEN (backup switchover on, as Linux rtc-ds1307), VLF → register init per the manual |
| `drivers/board/bq27220.c` | BQ27220 gauge (0x55) → `cz_battery_get` + `cz_battery_info`: SoC, mV, mA, avg mA, time to empty/full, temperature, mAh, cycles, health, flags; cached 2 s |
| `drivers/board/bq27220_cfg.[ch]` | Portable port of M5Stack's BQ27220 data-memory programming (1750 mAh CEDV profile): unseal, CONFIG UPDATE, block writes with checksum, seal. Host tested against a simulated gauge |
| `drivers/board/pv_board.c` | Emulator backends (CZ_PLATFORM_EMU): battery from `czpv_power`, RTC from `czpv_header.host_unix_time` |
| `drivers/board/board_power.c` | `cz_battery_info()` (falls back to the HAL), `cz_rtc_info()`, `cz_rtc_sync_from_wallclock()` |
| `services/power/pm_core.[ch]` | Portable state machine + governor (no kernel deps; unit tested on the host) |
| `services/power/pm.c` | Glue: timers, `pm` thread, input hook, PV poller, battery warnings, all `cz_pm_*` APIs |
| `services/power/shutdown.c` | `cz_poweroff`/`cz_reboot` (strong), `cz_pm_shutdown`, shutdown hooks, boot power trimming |
| `services/power/powerfail.c` | GPIO6 power-fail (HW): falling edge → 500 ms debounce → emergency shutdown |
| `services/power/cmd_power.c` | Shell: `power`, `battery` |
| `services/power/pm_selftest.c` | QEMU self test (`-D CZ_SELFTEST_POWER`) |

## Power manager

States: **ACTIVE** → (after `power.dim_s`, default 20 s) **DIM** (backlight min(20 %, user/2)) → (after
`power.sleep_s`, default 60 s) **SLEEP** (backlight 0 + `cz_display_set_power(false)`, PV guest state SLEEP).
While charging or on external power, a finite sleep timeout is at least
`power.external_sleep_s` (default 10800 s, 0 disables the extension). The
battery monitor updates this at boot and every 60 s without resetting idle
time or waking a sleeping display. The `power` command reports the effective
timeout. The saved battery timeout and dim delay stay unchanged.
0 = never. Timeouts count from the last key push (`cz_input_last_activity_ms`) or `cz_pm_activity()`.
Everything is timer driven (one-shot `cz_timer` re-armed to the next deadline); no polling on hardware.

* Any key wakes. In SLEEP the waking press and its release/repeats are **consumed** (input hook), and so are the
  presses of the next 400 ms, before the picture is up. In DIM the key is delivered normally, except while someone holds
  `cz_pm_hold(CZ_PM_HOLD_WAIT)`: the user waits for something (a request to ZClaw) and the key only lights the display. Wake from SLEEP also boosts the CPU for 300 ms.
* Power button (PV `power_btn_count` or `CZ_KEY_POWER`, deduplicated within 300 ms): short press toggles
  SLEEP. Holding `CZ_KEY_POWER` for 1.5 s, `cz_pm_request_poweroff()` or `power off` shows "power off?"
  (notify/toast). The next key decides: Enter or y powers off; any other key or an 8 s timeout cancels.
* `cz_pm_hold(CZ_PM_HOLD_DISPLAY)`: no dim/sleep while held (video, terminal follow mode). On release the
  timeouts restart from that moment.
* `cz_pm_hold(CZ_PM_HOLD_CPU)`: the CPU never idles anyway (WFI is always used). This hold keeps the governor
  sampling at 250 ms–1 s while the display sleeps, so audio decoding still gets the max clock. Without it,
  sampling relaxes to 4 s in SLEEP. The audio driver and player already use it.
* `cz_pm_add_listener(cb)`: called from the `pm` thread after each display state change (WiFi PS etc.).
* HDMI: the UI's PM listener blanks the HDMI desktop together with the LCD (SLEEP → `wm_power(false)` →
  the HDMI output is powered down with `SET_DISPLAY_POWER`; wake → on). Without a monitor, or when nothing
  is shown on it for 5 s after boot, the HDMI output is off. See [hdmi.md](hdmi.md).
* `cz_pm_set_timeouts()` is not persisted. `power timeouts D S` and the Settings app persist.
* Battery: logs every % change. Warns once at 15/10/5 % with `cz_ui_notify` ("Battery low: N%"); the warnings
  re-arm above 20 % or while charging. At ≤ `power.critical_pct` (default 2, 0 = off), or when the gauge sets
  SYSDWN, two readings 10 s apart trigger a notification and a clean power off.

## CPU governor (`cz_mbox_set_clock_rate(CZ_CLK_ARM)`, turbo handling on, like Linux)

| policy | behaviour |
|---|---|
| `powersave` (0) | min clock (`arm_freq_min`, 600 MHz); boosts ignored |
| `ondemand` (1, default) | 250 ms samples of `cz_idle_time_us`: load >70 % → max, <30 % → min. After 8 quiet samples at min it samples every 1 s (4 s in SLEEP). Any activity, boost or wake goes back to 250 ms |
| `performance` (2) | max clock (`arm_freq`, 1000 MHz) |

**Time the V3D works is load** (`cz_v3d_busy_us()`, `pmc_gov_idle()`): the CPU sleeps while it waits for a frame, and the
firmware's turbo raises the V3D from 250 to 300 MHz together with the CPU, so a program that only kept the V3D busy used to stay
at the low clocks of both. `cz_pm_work_starts()` (the driver calls it for the first frame after 1 s without one, the Web app for scripts that have run for 5 ms) makes the governor
count from there and look after 50 ms, instead of up to 4 s later. A light picture (under 30 % in all) still runs at 600/250 MHz.
Passes of a DMA chain (`cz_v3d_lend`) are not counted. The same holds for the time that worker cores spend in residents
(`cz_res_busy_us()`, cz/resident.h): a script on core 1 raises the clock although core 0 sleeps.

`cz_pm_request_boost(ms)` gives max clock for `ms`. The min/max come from the firmware on hardware. In QEMU the
firmware model reports 700 MHz and ignores SET_CLOCK_RATE, so the clock is simulated (600–1000 MHz) and
reported through `czpv_power.cpu_mhz`. The emulator also gets `czpv_power.idle_permille` (idle ratio over ≥1 s).

Clock changes are sent with `skip_turbo = false`, as Linux' clk-raspberrypi.c does: above `arm_freq_min` the
firmware switches to its turbo operating point (core voltage up to `over_voltage`, SDRAM 450 MHz), at the minimum
it drops back (`over_voltage_min`). With `skip_turbo = true` the ARM would run at 1 GHz on the idle voltage.
Turbo would also move the VPU core clock if `core_freq_min` != `core_freq`; config.txt pins both to 250 MHz
(SPI/I2C dividers depend on it). Guard: on hardware the core clock is re-read after each change; if it moved,
the CPU is pinned to the minimum for the session and an error is logged.

## Worker cores

Computations may share cores 1-3 (`cz_parallel_for()`, [kernel.md](kernel.md)). `cores_update()` in `pm.c` limits how many:
`power.cores` (default 4), one with the `powersave` policy or on battery at 10 % and below, two from 75 °C (the firmware
throttles at 80-85 °C). It runs with the battery check, once a minute, and when the policy changes. On the device,
four busy cores at 1 GHz went from 45 to 59 °C in 55 s, without throttling (run 47). On battery,
one busy core draws 111 mA more than the idle system and four draw 398 mA more, for 3.9 times the work: the same work costs about
9 % less. Sleeping workers draw nothing measurable. The voltage fell by about 45 mV at 95 % charge; it was not measured at a low one,
so the 10 % limit is an estimate. One exception: a TypeScript compile that has waited 200 ms gets a core also when the limit allows none ([kernel.md](kernel.md), "Lending a core"). The governor sees core 0 only, which always takes part in a computation.

## Shutdown / reboot

`cz_poweroff()`, `cz_reboot()`, power fail and an empty battery all go through `cz_pm_shutdown(reason)`:
1. Shutdown hooks (`cz_pm_add_shutdown_hook`, max 16, reason `CZ_SHUTDOWN_*`).
2. `cz_settings_save()`.
3. RTC write-back from the wall clock (if SNTP or the user set it).
4. Unmount `/sd` when no file is open, then sync `sd0`.
5. Display off.
6. m5ioe1: backlight PWM 0, LED modes off, Grove/ext 5 V off; on power fail also offset 11 low = PYG12
   **LCD_RST** (the vendor powerfail driver's "disabled-gpios"; it holds the panel in reset, it does not cut power).
7. PV state POWEROFF/REBOOT and "System halted."/"Rebooting." (on hardware also "Slide the power switch to OFF").
8. `cz_watchdog_reboot()` / `cz_watchdog_poweroff()` on hardware; in QEMU, IRQs off + WFI.

Re-entry is guarded. On power fail the backlight goes off and open files are synced before the hooks run
(the board is on hold-up energy).

**What power off means on the Cardputer Zero:** there is no PMIC and no software power latch. The slide switch
cuts the battery and GPIO6 (CM0 "SW_DET") reports its position. Software can only halt the SoC (firmware halt =
watchdog reset into partition 63); M5Stack's docs say the same for Linux ("If you shut down through the command
line ... slide the switch to the left to cut power"). m5ioe1 offset 13 (PYG14 "PWR_EN") is never touched.

**Emulator window closed:** the host writes `czpv_header.host_request = CZPV_REQ_SHUTDOWN`. The 10 ms PV poller
acknowledges it at once by clearing it to 0, and the `pm` thread runs the normal power-off path above (no toast
delay). Measured: ack after 8 ms, `guest_state` POWEROFF after 15 ms, with `/sd` unmounted and settings saved.
This also works while the display sleeps.

## Boot power trimming (`power trim`, setting `power.trim`, default 1)

* USB controller off: `cz_mbox_set_power_state(CZ_PWR_USB = 3 "USB HCD", false)` (no USB stack). Works in QEMU and on hardware.
* Hardware only: firmware power domains with `SET_DOMAIN_STATE`. Domain ids are Linux `RPI_POWER_DOMAIN_*` + 1:
  HDMI 6, VEC 8, JPEG 9, H264 10, V3D 11, ISP 12, UNICAM0/1 13/14, CCP2RX 15, CSI2 16, CPI 17, DSI0/1 18/19,
  TRANSPOSER 20, CCP2TX 21, CDP 22. Not touched: SDCARD, UART, I2C, SPI, USB (done above) and the PLLs.
  Linux never sends "off" for a domain it did not turn on, so a domain is only switched off when
  `GET_DOMAIN_STATE` (0x00030030) reports it on; without that tag nothing is sent. HDMI and VEC stay on even then
  (the firmware's own display output may use them) unless `power.trim=2`. `power trim` shows the counts.
* What is not possible on BCM2837 bare metal:
  * no CPU core power gating (cores 1–3 stay in WFE in the boot stub, and in WFI once they were used);
  * no DVFS below `arm_freq_min` (the firmware owns the voltage);
  * no suspend-to-RAM.

  So the levers are: WFI idle (sched), the lowest clock, display off, the radios' own power-save modes,
  and the firmware `config.txt` (`core_freq=250`, HDMI blanking, no splash).
* Idle wakeups measured in plain QEMU (`power` → `wakeups`): about 1.8 timer IRQs/s with the display on, mostly
  the 1 s governor sample. In SLEEP the governor samples every 4 s. The emulator bridge adds a 10 ms PV poll that
  hardware does not have.

## Board API notes

* m5ioe1 pins are 0-based raw levels (`board_ioe.h`): IO2 keyboard reset (active low, released at boot),
  IO3 Grove 5 V, IO12 ext 5 V, IO0 ext USB, IO11 = PYG12 LCD_RST (named `CZ_IOE_POWER_DIS` in board.h; active low,
  asserted on power fail only, as the vendor does). These are DT offsets; M5Stack's pin table names them PYG(offset+1).
  PWM channel 3 = LCD backlight (`cz_ioe_pwm_set(3, permille)`, 20 kHz).
* **Keyboard LEDs**: `cz_ioe_led_mode(CZ_IOE_KLED_CAPS|FN|SYM, CZ_IOE_LED_OFF|BLINK|FAST|ON)` writes the m5ioe1
  LED-mode registers 0xBD/0xBE/0xBF. The expander blinks the LED by itself, without CPU wakeups: e.g. BLINK
  for one-shot modifiers and FAST for locked ones, as in the vendor driver. `cz_ioe_led_get_mode()` reads the
  mode back. The vendor v5 driver drives the LEDs only through these registers, so the LED pins (IO7/8/10) are no
  longer configured as GPIO outputs at boot. Use the mode API instead of `cz_ioe_gpio_write`.
* `cz_battery_info()` gives the full gauge data. Unknown fields are `CZ_BAT_UNKNOWN`. `external_power` is
  inferred from current > −10 mA. The BQ27220 data memory is RAM: after a gauge reset it runs on ROM defaults
  (3000 mAh). At boot, if `DesignCapacity()` != 1750 or FCC/RC read 0xFFFF, a background thread ("bqcfg") programs
  the vendor profile (bq27220_cfg.c, same values and order as M5Stack's bq27xxx_battery.c; Design Capacity is
  written last so an interrupted run is redone; a lost final BAT_INSERT is re-sent when BATTPRES is clear).
  Readings come from the cache meanwhile. `battery config [force]`
  re-runs it; `battery` shows the result.
* `cz_rtc_sync_from_wallclock()` writes the RTC if the wall clock is ≥ 2024 and differs by > 2 s. It runs at
  shutdown. The emulator RTC accepts only times within ±2 s of the host.

## Shell

`power`: state, timeouts, holds, cpu MHz/range/policy/sampling, load, idle %, wakeups, battery, rtc, SoC temperature.
Subcommands: `sleep`, `wake`, `off [-f]`, `reboot [-f]`, `policy [powersave|ondemand|performance]` (persists),
`timeouts DIM SLEEP` (persists), `boost [ms]`, `button`, `ioe` (expander dump incl. LED modes),
`trim`, `rtc [sync]`. `battery` prints the full gauge information; `battery config [force]` (re)programs the gauge.

## Tests

```sh
tests/host/power/run.sh        # host (ASan/UBSan): state machine + governor with a fake clock, RTC BCD/date: 126 checks;
                               # BQ27220 programming vs a simulated gauge incl. an I2C fault at every step: 48 checks
tests/host/power/qemu_test.sh  # QEMU + emulator bridge, -D CZ_SELFTEST_POWER (build/power-selftest): 70 checks
python3 tests/host/power/qemu_hostoff_test.py                   # emulator close -> clean power off (8 checks)
python3 tests/integration/run_all.py -B build/power -k power   # image agent's suite: idle, dim_sleep, battery
```
The QEMU self test covers:
* dim and sleep with 1 s/2 s timeouts (PV backlight/power fields);
* wake key and the keys right after it consumed; dim key delivered, or consumed while waiting;
* display hold;
* the PV power button, pressed twice by czrun;
* `battery 15` reaching `cz_battery_get` and `cz_battery_info`;
* the governor under a busy thread (600 → 1000 MHz in ~255 ms, back to 600 MHz ~255 ms after it stops; idle
  ratio logged: 99.7 % idle, 49 % while busy);
* policies and boost;
* `CZ_KEY_POWER` short and long press with confirm/cancel;
* m5ioe1/RTC API;
* a confirmed power off with a shutdown hook.

Also checked with czrun: reboot (`power reboot -f`), battery 1 % → automatic power off, and settings persisting to
the SD card with a clean `/sd` unmount. The `power` and `battery` commands also work in plain QEMU (`--no-pv`).

## Measured current

Battery current read from the BQ27220 (`battery`) every 2 s with USB unplugged. Each state was held for
90 s and the last ~74 s averaged; the CPU idled at 600 MHz and the cell was at 4.12–4.15 V. Recorded as
HW_BRINGUP run 22.

| Display | WiFi | Current | Power |
|---|---|---|---|
| off | off | 108 mA | 0.45 W |
| off | connected, power save on | 140 mA | 0.58 W |
| on, backlight 0 | connected | 146 mA | 0.60 W |
| on, 20 % (the DIM level) | connected | 149 mA | 0.62 W |
| on, 60 % (the default, PWM 281/1000) | connected | 161 mA | 0.67 W |
| on, 100 % | connected | 195 mA | 0.80 W |
| on, 60 % | off | 129 mA | 0.53 W |

* **Rest of the board:** about 108 mA.
* **Connected WiFi:** about 32 mA more, whether the display is on or off.
* **Panel:** about 6 mA.
* **Backlight:** up to 48 mA.

The gauge's 1300 mAh at 3.7 V is about 4.8 Wh, which gives:

* display and WiFi off: 10.8 h;
* WiFi connected, display off: 8.3 h;
* WiFi connected, display on at 60 %: 7.2 h;
* WiFi connected, display on at 100 %: 6.0 h.

Traffic adds more; see [wifi.md](wifi.md).

**More states (HW_BRINGUP run 23).** Same method, display off, 4.03–4.16 V:

| State | Current | Power |
|---|---|---|
| WiFi connected, after a fresh boot | 140 mA | 0.58 W |
| The same, after `wifi off` / `wifi on` (run 24, three times) | 140–141 mA | 0.58 W |
| CPU policy `performance` (1 GHz, idle) | 155 mA | 0.64 W |
| Playing MP3 (128 kbit/s), speaker, volume 75 % | 188 mA | 0.78 W |
| Playing WAV (44.1 kHz), speaker, volume 75 % | 190 mA | 0.78 W |
| USB host mode, wired LAN up and idle, WiFi connected | 283 mA | 1.14 W |
| The same, WiFi off | 246 mA | 0.99 W |
| Host mode, wired LAN at 11 MiB/s (either way) | 306–314 mA | 1.25 W |

* **After `wifi on`:** the same 140 mA as after boot, once the join is over. The first 15 s
  (join, DHCP) average about 147 mA.
  * Run 24 turned WiFi off and on three times, with gaps of 0.4 s, 10 s and 40 s. Each time the
    current was back to 140.0–140.9 mA within 15–30 s.
  * Run 23 once saw 145–146 mA that stayed for 5 minutes. The CPU woke as often as after boot, and
    the firmware's power-save variables and beacon count were the same (`wifi iovar`,
    `wifi counters`). It has not happened since, and the cause is not known.
  * That run measured the `performance` row below (155 mA) in that state, so the 9 mA of the
    next point is the difference.
* **The CPU at 1 GHz:** about 9 mA more than the `ondemand` policy at 600 MHz.
* **Music:** about 43 mA over idle, display off, so 6.2 h of playback.
* **USB host mode:** about 137 mA, whether WiFi is on or not. Most of it is the board's USB hub
  (GL852G) and Ethernet chip (SR9900A) with a 100 Mbit/s link; the CPU wakes only about 11 times
  a second (5.3 timer and 5.5 USB interrupts).
  Host mode cuts the battery life to about 4.2 h: leave the switch on Slave when the wired LAN is
  not needed.

**HDMI desktop (HW_BRINGUP run 32).** Same method, but 75 s per state with the last ~55 s averaged,
display on at 60 %, WiFi connected, 4.07–4.09 V, a 1920x1080@60 sink (a USB capture device). The device
was driven over SSH: the open session and the Python logger add about 16 mA to every row (the baseline
is 177 mA here against 161 mA in run 22), so the differences are what count. The two baseline phases at
the start and the end agree within 1.3 mA (720 and 722 mW).

| State | Current | Over no HDMI |
|---|---|---|
| Desktop off (`wm.enable=0`, HDMI powered down), start / end | 176.2 / 177.5 mA | — |
| Desktop at 2x, idle | 186.1 mA | +9.3 mA (+39 mW) |
| Desktop at 1.5x (drawn at 2x, shrunk), idle | 186.8 mA | +9.9 mA (+41 mW) |
| Desktop at 2x, half resolution (960x540 scanned, the HVS doubles it) | 183.1 mA | +6.3 mA (+26 mW) |
| Desktop running, output off (`wm off`, as in display sleep) | 176.5 mA | −0.3 mA |
| 2x, a window moved twice a second | 188.2 mA | +11.4 mA |
| 1.5x, a window moved twice a second | 190.4 mA | +13.6 mA |

* **HDMI output:** about 9–10 mA (40 mW) while the desktop shows and nothing changes, that is 0.3–0.4 h
  of the 7.2 h at 60 % with WiFi. Turning the output off (`wm off`, the display's sleep, "Turn screen
  off") brings the current back to the level without HDMI.
* **Half resolution:** saves about 3 mA of the 9 (a quarter of the scan-out reads).
* **Fractional scale:** no cost while idle (+0.6 mA, inside the gauge's spread); about 2 mA more than
  2x while a window moves twice a second (the shrink of the changed area).

## Hardware only / not verified on hardware

* m5ioe1, RX8130 and BQ27220 I2C (written from the vendor driver and datasheets; not testable in QEMU).
* GPIO6 power-fail; firmware domain and clock calls (QEMU ignores clock changes).
* `cz_watchdog_poweroff`; IO11 (LCD reset) on power fail.

## Limitations / TODO

* BQ27220 programming covers exactly what M5Stack's driver writes; no external NTC (TS pin) support.
* While backed off, ondemand reacts to a load burst within at most 1 s (4 s in SLEEP without `HOLD_CPU`). Key
  presses, `cz_pm_activity` and boosts reset sampling to 250 ms.
* There is no global FS sync API: shutdown unmounts `/sd` (fails with -EBUSY if files are open) and syncs
  `sd0`. Owners of open files should register a shutdown hook.

## Hardware bring-up checklist

Review against the vendor stack (`tools/cache/ref/m5stack-linux-dtoverlays`), M5Stack's CardputerZero pin table,
the RX8130CE manual, TI's BQ27220 TRM (SLUUBD4A) and the Raspberry Pi Linux drivers. Check in this order:

1. **Boot log, I2C devices**: `rx8130`, `bq27220` and `m5ioe1` must answer (`power`, `battery`, `power ioe`).
2. **RTC keeps time** (fixed: control1 INIEN was never set, so the RX8130 never switched to its backup supply and
   lost the time at every power off). Set the time (SNTP or `date`), `power rtc sync`, slide the switch OFF for a
   minute, ON again: the log must not say "lost power (VLF)" and `power rtc` must be right. First boot after a
   new RTC supply prints "control1 00 -> 10" once; later boots print nothing.
3. **Battery gauge**: first boot on a fresh gauge logs "design capacity 3000 mAh ... programming it" then
   "configured for 1750 mAh" within ~10 s; the next boot must not program again. `battery` must show
   "design 1750 mAh" and "gauge cfg ok". If it says FAILED: unseal keys (0x0414/0x3672, then 0x8000/0x8000)
   were rejected: compare with M5Stack's image (`i2cget` on Linux).
4. **Charging indication**: plug USB: `battery` current > 0, charging; unplug: current < 0. Full: FC flag (0x0200).
5. **Power switch**: slide OFF while running: log "POWER FAIL", backlight off, "System halted" before the
   power dies. Log `m5ioe1 OFF_TIME (0xB2) = N` at boot shows the expander's cut-off setting (unknown units).
   Idle for an hour with the switch ON: no spurious "power-fail glitch" lines.
6. **Software power off** (`power off`): panel and backlight off, "Slide the power switch to OFF"; current
   draw in the halted state should be well below the running idle current.
7. **CPU clock / turbo**: `power policy 2` then `power`: 1000 MHz, no "VPU core clock changed" error, and
   `vcgencmd`-equivalent throttled flags stay 0 under load (`power` shows them). `power policy 0`: 600 MHz.
8. **Boot trim**: `power trim`: "state unknown" must be 0 on real firmware; note which domains were on.

## Temporary clock holds in diagnostic builds

CZ_CLOCK_BENCH enables the hardware-only requests in include/cz/pm.h.
cz_pm_bench_clock(seconds) and cz_pm_bench_low(seconds) ask the PM thread
to hold the firmware maximum or minimum ARM rate for 1–600 seconds. Zero
releases the hold. The governor continues tracking demand. The PM thread
retains normal firmware turbo handling and the core-clock safety check.
It saves the V3D rate after the ARM transition. On release or one-shot
expiry it restores that rate and applies the current governor target.
No persistent settings change.

The benchclock command holds for 180 seconds. It tries the high ARM
point first, sets only V3D within firmware limits and reads back the
measured frequencies. If 250 MHz fails at high ARM it retries at the
low ARM point. Check the last successful readback and the per-draw log.
The two operating points can also differ in SDRAM rate and voltage.
See [clock measurements](v3d-profiler.md#clock-controlled-captures).
