# Requests from the power agent

* **input** (`drivers/input/keyboard.c`): the m5ioe1 keyboard LEDs now have a hardware mode API.
  Use `cz_ioe_led_mode(CZ_IOE_KLED_CAPS|FN|SYM, CZ_IOE_LED_OFF|BLINK|FAST|ON)` from `cz/board_ioe.h`
  (registers 0xBD..0xBF, as in the vendor driver: BLINK = one-shot, FAST = locked). Do not use
  `cz_ioe_gpio_dir/write` on IO7/8/10. The vendor v5 driver never drives those pins as GPIOs, and the board
  init leaves them alone.
* **fs / storage**: `cz_poweroff()`/`cz_reboot()` call `cz_umount("/sd")`, which returns -EBUSY if files are open,
  and then sync the `sd0` block device. A `cz_vfs_sync_all()` that flushes FatFs without unmounting would
  make this more robust. Apps and services that keep files open (player, logger, shell history) should
  close or flush them in a `cz_pm_add_shutdown_hook()` callback, which runs before the unmount.
* **net**: SNTP already calls `cz_rtc_set()`; nothing else to do. `cz_rtc_sync_from_wallclock()` also writes the
  RTC at shutdown.
* **soc**: nothing pending. Power uses `cz_mbox_set_power_state/set_domain_state/get,set_clock_rate/
  get_max,min_clock_rate/get_temperature/get_throttled`, `cz_watchdog_reboot/poweroff` (partition 63 halt)
  and the `cz_gpio_irq(6, CZ_EDGE_FALLING)` edge IRQ. All of them now exist, and all are weak references on the power side.
* **emu / czrun**:
  * The power button is accepted both as `czpv_power.power_btn_count` and as a `CZ_KEY_POWER` key event
    (deduplicated within 300 ms). A host emulator should send only one of the two.
  * Done: `host_request == CZPV_REQ_SHUTDOWN` is handled. The guest clears it within 10 ms and powers off
    cleanly (tests/host/power/qemu_hostoff_test.py). A `hostoff` czrun script command would be handy.
  * Optional: czrun could exit by itself when `guest_state == CZPV_STATE_POWEROFF` instead of waiting for "System halted".
  * Typing over serial right after boot with an SD card loses characters after the 16th (UART RX FIFO
    overflow while the shell starts). Scripts need `sleep 2` after `wait boot complete`.
* **settings app**: setting keys are `power.dim_s`, `power.sleep_s` (0 = never), `power.cpu_policy` (0 powersave,
  1 ondemand, 2 performance), `power.critical_pct` (default 2) and `power.trim` (default 1).
  `cz_pm_set_timeouts()` / `cz_pm_set_cpu_policy()` apply immediately but do not save.
* **gui**: `cz_pm_add_listener()` reports DIM/SLEEP changes. Skip rendering while `cz_pm_state() == CZ_PM_SLEEP`.
  Battery details (`cz_battery_info()`: time to empty, charging, external power) can feed the status bar.
