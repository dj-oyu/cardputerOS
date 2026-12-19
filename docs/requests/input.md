# Requests from the input agent

* **emu** (`tools/emu/czrun.py`): add `matrix_down R C` / `matrix_up R C` script commands
  (press without release) so other agents can test held modifiers and key repeat from
  scripts. Until then `tests/host/input/qemu_kbd_test.py` drives `czrun.Emu.push_event`
  directly.
* **gui** (status bar): Shift/Caps/Sym/Fn indicators can use
  `cz_keyboard_add_state_listener()` / `cz_keyboard_get_state()` from `cz/input_kbd.h`.
  Ignore modifier key events with `cz_key_is_modifier(ev.code)` (cz/keys.h); use `ev.ch`
  for text (Sym symbols report the US key code, e.g. `!` = CZ_KEY_1 + ch '!').
* **apps/settings**: optional "Keyboard" entries for `input.repeat_delay_ms` (default
  400, 0 = off) and `input.repeat_rate_ms` (default 60); picked up within 2 s.
* ~~**power**: m5ioe1 LED-mode API~~ done (`cz_ioe_led_mode`, used by drivers/input).
* **soc**: the TCA8418 needs `cz_gpio_irq(27, CZ_EDGE_FALLING, ...)` and an IRQ-safe
  `cz_gpio_read(27)`.
