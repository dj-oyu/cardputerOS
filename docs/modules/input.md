# Input: built-in keyboard and USB keyboards (drivers/input)

## Key layout (user manual)

The Cardputer Zero keyboard has 4 rows plus two side buttons. Three keys switch
layers: **Aa** (Shift), **Sym** (symbols) and **Fn** (function / navigation).
The Sym, Caps and Fn LEDs show the matching layer: steady while held, blinking
for a one-shot, fast blinking when locked.

### Base layer

```
 1   2   3   4   5   6   7   8   9   0   Backspace
 Sym Q   W   E   R   T   Y   U   I   O   P
 Aa  A   S   D   F   G   H   J   K   L   Enter
 Fn  Ctrl Alt Z  X   C   V   B   N   M   Space
 side buttons: Esc, Tab
```
With **Aa** the letters are upper case and the digits give `! @ # $ % ^ & * ( )`.

### Sym layer (symbols)

| Key | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 0 |
|---|---|---|---|---|---|---|---|---|---|---|
| Sym + | `!` | `@` | `#` | `$` | `%` | `^` | `&` | `*` | `(` | `)` |

| Key | Q | W | E | R | T | Y | U | I | O | P |
|---|---|---|---|---|---|---|---|---|---|---|
| Sym + | `~` | `` ` `` | `_` | `-` | `+` | `=` | `[` | `]` | `{` | `}` |

| Key | A | S | D | F | G | H | J | K | L |
|---|---|---|---|---|---|---|---|---|---|
| Sym + | `;` | `:` | `'` | – | `"` | `<` | `>` | `\` | `\|` |

| Key | Z | X | C | V | B | N | M |
|---|---|---|---|---|---|---|---|
| Sym + | – | – | – | `,` | `.` | `/` | `?` |

Backspace, Enter, Space, Esc, Tab, Ctrl and Alt work as usual in the Sym layer.
Every ASCII symbol is reachable.

### Fn layer (function keys, navigation, media)

| Fn + | gives | Fn + | gives |
|---|---|---|---|
| 1 … 0 | F1 … F10 | O / P | F11 / F12 |
| Backspace | Delete | | |
| **F** | **Up** | **Z / X / C** | **Left / Down / Right** |
| K / L | Home / Page Up | N / M | End / Page Down |
| B | Insert | H / J | Help / SysRq |
| Q / W / E | Play-Pause / Previous / Next track | A / S / D | Mute / Volume − / Volume + |
| U / I | Brightness − / + | R T Y G V | the plain letters |

The arrows form an inverted T: F above X, with Z and C on either side.
Fn and Aa can be combined (Fn + Aa + arrow = Shift + arrow, e.g. to select text).

**Arrows without Fn.** Where nothing is being typed (launcher, menus, lists, settings,
music, files…) F, Z, X and C are the arrow keys **without Fn**. Aa + F/Z/X/C still gives the
letter (for example to jump to "Files" in the launcher). In text fields, the Terminal, Python
and SSH sessions they are letters as usual and the arrows need Fn. Settings > Keyboard >
*Arrows without Fn* turns this off (setting `input.nav_keys`). The keyboard driver reports the
plain letter keys; the UI (`gui/ui/ui.c`, `cz_ui_set_text_input` in `cz/ui.h`) does the mapping.
What media, volume and brightness keys do is up to the system and the apps.

### How Aa, Sym and Fn behave

| You do | Result | LED |
|---|---|---|
| hold the key and type | layer is on while held | on |
| tap the key, then type | the **next key only** uses the layer (one-shot) | on, then blinks after 0.3 s until used |
| tap the key twice quickly (< 0.3 s) | layer **locked** (Aa: Caps Lock) | fast blink |
| tap it again when locked or one-shot | layer off | off |

* Caps Lock (Aa locked) affects letters only; digits stay digits.
* Sym cannot be combined with Aa or Fn (a tap is ignored while the other is on),
  except that Sym works while Caps Lock is on.
* **Ctrl** and **Alt** are held like on a PC (Ctrl + C, Alt + X…). They do
  not use up a pending one-shot.
* Holding any other key repeats it after 0.4 s, every 60 ms (settings
  `input.repeat_delay_ms`, `input.repeat_rate_ms`; delay 0 = no repeat).
* When the screen goes to sleep all layers and locks are reset (LEDs off).

## For developers

### What was built
| File | Role |
|---|---|
| `drivers/input/kbd_core.c/.h` | portable: the three overlay keymaps (verbatim), Sym-layer symbol table (vendor `.map`), Unicode/US-layout translation, Sym/Shift/Fn state machine (vendor `tca8418_fsm.c` behaviour, reimplemented), Ctrl/Alt, key repeat, LED modes + state change reporting |
| `drivers/input/keyboard.c` | "kbd" thread owning the core; queue fed by `cz_keyboard_matrix_event()` (any context), cz_timer expiries and the TCA8418 IRQ; LEDs via `cz_ioe_led_mode()` (cz/board_ioe.h); `cz_keyboard_set_leds()`; settings; PM sleep hook; shell command `kbd` |
| `drivers/input/tca8418.c` | TCA8418 driver (CZ_PLATFORM_HW only): reset pulse via m5ioe1 offset 2 (pinctrl "IO3", active low) with fallbacks for other wirings, keypad 5x10 setup, debounce, FIFO + interrupt, GPIO27 pull-up + falling-edge IRQ, FIFO drain, overflow recovery |
| `drivers/input/hidkbd.c/.h` | portable: external (USB HID) keyboards. HID usage → key code table (keyboard and consumer pages), US and Japanese (JIS) characters, shared Shift/Ctrl/Alt/Windows state, Caps/Num/Scroll Lock, keypad, key repeat. See "External keyboards" below |
| `drivers/input/pv_input.c` | PV keyboard: `CZPV_EV_MATRIX` → `cz_keyboard_matrix_event` (same path as HW), `CZPV_EV_KEY` passed through, `CZPV_EV_BUTTON` Esc/Tab → matrix (4,0)/(4,9), other buttons (POWER…) passed through |
| `include/cz/input_kbd.h` | layer state + LED modes (`cz_keyboard_get_state`), state listeners (status bar, the USB HID driver's lock LEDs), `cz_keyboard_reset`, stats; `cz_keyboard_hid_usage` / `cz_keyboard_hid_attach` for keyboard drivers |
| `include/cz/keys.h` | (additive) notes on what the keyboard reports + `cz_key_is_modifier()`; the full-size keyboard codes (right Ctrl/Alt, Meta, keypad Enter, Yen, ...); `cz_key_event_t.src` (`CZ_KEY_SRC_EXT` for USB keyboards) |

### Event conventions (cz_key_event_t)
* Letters/digits: US codes, `ch` after Shift/Caps. `mods`: CZ_MOD_SHIFT (Aa held/one-shot),
  CZ_MOD_CAPS (Caps Lock), CZ_MOD_SYM, CZ_MOD_FN, CZ_MOD_CTRL, CZ_MOD_ALT, as at press time.
* Sym symbols: `code` = US key that types the symbol (`!`→CZ_KEY_1, `_`→CZ_KEY_MINUS),
  `ch` = symbol, mods has CZ_MOD_SYM. The raw overlay codes (KEY_KP7…) are never reported.
* Enter/Tab/Backspace/Esc: ch = `\r`, `\t`, `\b`, 0x1b. Other non-printing keys: ch = 0.
* Ctrl+letter: ch = letter. Release events: ch = 0, same code/mods as the press.
* Modifier keys (LEFTSHIFT, CZ_KEY_SYM, CZ_KEY_FN, LEFTCTRL, LEFTALT) produce
  press/release events with ch = 0 (mods = state after the change).
* CZ_KEY_REPEAT events repeat the press event (same code/ch/mods).

### External keyboards (USB)
A keyboard driver (`drivers/usb/usbh/usbh_hid.c`, [usb-host.md](usb-host.md)) reports key transitions
as HID usages (`page << 16 | id`; keyboard page 0x07 with the modifiers 0xE0–0xE7, consumer page 0x0C)
through `cz_keyboard_hid_usage()`, and keyboards coming and going through `cz_keyboard_hid_attach(on,
country)`. Both are IRQ-safe and only queue: the "kbd" thread runs `hidkbd.c`, so all keyboard state
stays in one thread.

| Topic | Behaviour |
|---|---|
| Events | `cz_key_event_t` like the built-in keyboard's, with `src = CZ_KEY_SRC_EXT`. `code` is the key pressed (Linux numbering), `ch` the layout's character after Shift and Caps Lock (letters only); Ctrl+letter: `ch` = the letter. Modifier and lock keys send press/release with `ch` 0 and the new mods; a release repeats the press's code and mods with `ch` 0 |
| Modifiers | Shift, Ctrl, Alt (left or right; AltGr is Alt). The Windows / Command keys (`CZ_KEY_LEFTMETA` / `RIGHTMETA`) are Fn (`CZ_MOD_FN`), and while one is held keys type nothing (`ch` 0): Windows + Esc is Fn+Esc. The UI takes one pressed and released with nothing in between as HOME (below) |
| Locks | Caps Lock (`CZ_MOD_CAPS`), Num Lock (on at start), Scroll Lock: one state for all external keyboards, kept over unplugging and sleep. `cz_kbd_state_t.ext_leds`; the state listeners hear a change and `usbh_hid.c` sends the LEDs |
| Keypad | Reported as the main keys: with Num Lock digits and `.` (`CZ_KEY_1`… with `ch`), without it End/Down/Page Down/Left/Right/Home/Up/Page Up/Insert/Delete; `/ * - + =` and Enter always (`CZ_KEY_ENTER`, `\r`). Shift does not change them |
| Media | Consumer page: Play/Pause (also Play, Pause), next/previous track, stop, mute, volume ±, brightness ±; keyboard page mute/volume too |
| Layout | `input.ext_layout`: 0 auto, 1 US, 2 Japanese (JIS: `" & ' ( )` on Shift+2/6/7/8/9, `^ ~`, `@ \``, `[ {`, `] }`, `; +`, `: *`, `¥` and `ろ` give `\`, 半角/全角 is `CZ_KEY_ZENKAKUHANKAKU` without `ch`). Auto picks JIS when an attached keyboard's HID descriptor has country code 15 or once a JIS-only key (Ro, Yen, Henkan, Muhenkan, Katakana/Hiragana) is pressed, until the last keyboard goes. Read with the repeat settings (every 2 s at most, and when a keyboard comes) |
| Repeat | The same settings as the built-in keyboard. The last key pressed repeats (modifiers and locks do not); it stops when that key is released |
| Several keyboards | A key held on two keyboards is one press and one release; up to 16 keys at once (more are ignored) |
| Reset | `cz_keyboard_reset()` (display sleep) and the last keyboard going release every held key and modifier |

What the UI does with `CZ_KEY_SRC_EXT` (`gui/ui/ui.c`, `gui/ui/wm.c`): F/Z/X/C are never turned into
arrows (the keyboard has arrow keys; a letter jumps in lists and the launcher), `CZ_KEY_HOME`
goes to the foreground app instead of HOME (Home = line start in the Terminal), and a Windows key
pressed and released with no other key or Shift/Ctrl/Alt in between is HOME. The UI's input thread
decides that after the power manager's input hook, which swallows the key that wakes the screen:
a tap that only wakes it does nothing more.

`kbd` prints a line for the external keyboards (count, layout, events, mods, locks). `kbd log on`
logs every key event as the UI takes it from the input queue (`kbd: key code=.. action=.. mods=..
ch=.. src=..`), for tests and for checking a keyboard on the device.

### LEDs
Driven through the m5ioe1 LED-mode registers (`cz_ioe_led_mode(CZ_IOE_KLED_SYM/CAPS/FN, mode)`,
0xBD Caps, 0xBE Fn, 0xBF Sym), exactly like the vendor v5 driver; the LED pins (DT offsets 10 Sym, 7 Caps,
8 Fn, active low) are not used as GPIOs.
Mode per layer key, from the state machine: ON while held / inside the 300 ms tap window /
held > 300 ms, BLINK for a one-shot, FAST while locked, OFF otherwise. The expander's MCU
blinks by itself: no CPU wake-ups. `cz_keyboard_set_leds(sym, caps, fn)` (hal.h) sets ON/OFF;
`kbd leds S C F` takes modes 0-3. In the emulator the power driver's shadow model records the
modes (`power ioe`). The call is a weak reference: without drivers/board the LEDs stay dark.

### Power
No polling: the kbd thread sleeps on a semaphore; the TCA8418 scans by itself and
raises INT only on key changes; timers run only during the 300 ms tap window and
while a key is held (repeat). The 20 ms INT re-check exists only while INT stays
low after draining, backs off to 500 ms and stops after 40 tries.

### Tests
```sh
tests/host/input/run.sh          # host: test_kbd (325 checks), test_tca8418 (73 checks, fake chip),
                                 # test_hidkbd (138 checks: usage table, US / JIS characters, Shift,
                                 # Ctrl, Caps / Num / Scroll Lock, keypad, Windows = Fn, repeat,
                                 # two keyboards, too many keys, reset)
python3 tests/integration/run_all.py -B build/<task> -k ui.keyboard   # QEMU usb-kbd end to end
touch drivers/input/*.c && python3 tools/build.py -B build/input -j4 -D CZ_SELFTEST_INPUT
python3 tests/host/input/qemu_kbd_test.py    # QEMU: 26 checks with real timers (hold, one-shot
                                             # after 300 ms, caps, sym, fn, ctrl/alt, repeat, side buttons,
                                             # LED modes incl. the m5ioe1 register via `power ioe`)
python3 tools/emu/czrun.py -k build/input/kernel8.img --run 'wait boot complete; matrix 4 1; matrix 2 0; matrix 4 3; matrix 1 2'
```
`-D CZ_SELFTEST_INPUT` (or `CZ_SELFTEST`) logs `kbd: ev …`, `kbd: leds …`, `kbd: state …`.
Note: build.py does not rebuild on `-D` changes, touch the sources.

### Hardware-only / untested
* `tca8418.c` on real hardware (I2C timing, reset pulse length 2 ms + 5 ms, INT
  edge behaviour with CFG.INT_CFG=1) – tested only against a fake chip model
  (which also covers the reset-wiring fallbacks and events queued without K_INT).
* LED modes on the real m5ioe1 (verified only against the power driver's shadow model).

### Known limitations / TODO
* Shell command `kbd` (`kbd`, `kbd matrix R C [down|up]`, `kbd reset`, `kbd leds S C F`) needs
  the shell module.
* PV `CZPV_EV_KEY` events (host keyboard) bypass layers and repeat by design.
* External keyboards: no Japanese input method (変換 / 無変換 / 半角/全角 are reported, nothing
  types); no layouts other than US and JIS; F13–F24, the Power / Sleep keys and the system-control
  collection are not reported. On the device one keyboard was tried, with the US layout (HW run 41).

## Hardware bring-up checklist
Review of 2026-12-19 against `cardputerzero-v5-overlay.dts` (fragment@1/2), `tca8418_keypad_m5stack.c`,
`m5ioe1.c` and the TI TCA8418 datasheet (SCPS215G, rev. G).

Verified, no change needed:
* TCA8418 on I2C1 @0x34, 100 kHz. INT = GPIO27, open drain, active low; Linux: level-low IRQ with the SoC
  pull-up (`brcm,pull = <2>`), we: pull-up + falling edge with CFG.INT_CFG=1 (50 us re-pulse while events
  are pending, datasheet 8.3.5.1) + a level check after every service.
* Matrix 5 rows x 10 columns: KP_GPIO1/2/3 = 0x1F/0xFF/0x03 (ROW0-4, COL0-9), as the vendor computes.
* Event decoding: key number K = row*10 + col + 1 (datasheet Table 1); the vendor's decode
  (`row = K/10, col = K%10, col 0 -> previous row col 9`) gives the same (row, col), which index the overlay's
  `MATRIX_KEY(row, col, code)` entries.  All 3 x 46 keymap entries of the overlay were compared with
  kbd_core.c programmatically: identical.  Sym/Fn/Shift scan codes 0x43/0x42/0x41 = (4,3)/(4,2)/(4,1).
* CFG: vendor 0x19 (INT_CFG | OVR_FLOW_IEN | KE_IEN); ours 0x39 adds OVR_FLOW_M, which the datasheet's
  Overflow Errata requires for the overflow interrupt to work at all.  No AI (single-byte accesses, like the
  vendor).  INT_STAT is cleared with 0x1F after draining (also clears the CAD_INT of the CAD errata).
* DEBOUNCE_DIS: ours 0 (row debounce on = power-on default); the vendor writes the keypad mask (= row
  debounce off).  Column debounce is the fixed 25 ms scan either way.
* Reset: `rest-gpios = <&m5ioe1 2 GPIO_ACTIVE_LOW>` (sic) - offset 2 = pinctrl "IO3".  The vendor driver
  never reads it; TCA8418 RESET is active low (tW >= 120 us, tREC 120 us; we use 2 ms + 5 ms).
* LEDs: vendor uses only the MCU LED-mode registers (Sym 0xBF, Caps 0xBD, Fn 0xBE; 0 off, 1 blink, 2 fast,
  3 on), never the LED GPIOs.
* m5ioe1 (I2C1 @0x4F): every register used matches m5ioe1.c (GPIO_M/O/I/PU/PD/DRV, PWM1-4 L/H with EN bit 7 /
  POL bit 6 / 12-bit duty, PWM_FREQ in Hz, REV 0x5A -> READY 0xB0 = 1, HW_VERSION 0xB8, VERSION 0xBA).
  Pins: keyboard reset 2, LEDs 10/7/8, power-disable 11 (active low, driven high = inactive like the
  powerfail driver), Grove 5V 3, ext 5V 12, ext-USB function 0 (gpio-leds, off = low), backlight = PWM ch 3.
  No power-hold pin in the overlay.

Changed in this review:
* tca8418.c: GPIO27 pull-up set before talking to the chip (reset default is pull-down); if the chip does
  not answer after the reset pulse, retry with the reset line released (Linux state) and then driven low
  (inverted wiring) and log which worked; drain the FIFO on every serviced interrupt, not only with K_INT.
* m5ioe1.c: >= 1 ms between a register write and the next transfer (M5Stack's bare-metal splash, run on the
  board, waits 1 ms after every write: "py32io16 needs processing time"); pull-up/down cleared on pins 0/3/12
  (overlay `bias-disable`); configuration read retried, and if it still fails the pin banks are left alone
  instead of being overwritten from unknown shadows.

Verify first on the device (in this order):
1. Boot log: `ioe: m5ioe1 rev .. hw .. fw ..` (not "not responding"), then `tca8418: 5x10 keypad, INT on
   GPIO27` with no "found only with the reset line ..." warning (if there is one, the overlay's reset
   polarity is wrong - report it).
2. `kbd`: press one key -> `irqs` and `hw` events grow by 2 (press + release), `i2c errors 0`,
   `overflows 0`. `irqs` growing without key presses = INT stuck low / missing pull-up.
3. Type every key once in the shell and compare with the base layer table above (a wrong row or column
   shows up as a consistent shift); then Aa, Sym and Fn layers.
4. LEDs: tap Aa -> Caps LED on, then blinking; double tap -> fast blink.  `kbd leds 3 3 3` lights all three.
   Dark LEDs with working keys -> check `power ioe` fw version (LED-mode registers need the v5 firmware).
5. Hold a key: repeats after 0.4 s; release stops it (a stuck repeat = missed release event).

