# ir: infrared transmitter and receiver

Owner: `drivers/ir`. Header: `include/cz/ir.h`. App: `apps/remote` (Remote). Shell: `ir`.

On the device (run 45 in [HW_BRINGUP.md](../HW_BRINGUP.md)) the transmitter and the receiver work together: the
receiver sees the LED's own signals and decodes every protocol, and read a 40-bit AEHA remote. A light
reacts to codes sent from the Remote app, and learning in the app works (run 51). **Not yet tried there:** the range, and the
air conditioner presets. Under QEMU (`tests/hwmode`), which has no PWM, only the hardware
backend's error path runs.

## Files

| File | What |
|---|---|
| `ir.c` | Core: backend registry, the receiver's edge buffer, sending with repeats, loading and saving files, the `ir` command |
| `ir_codec.c` | Portable (host tested): encoding, decoding, learning from a capture, descriptions |
| `ir_file.c` | Portable (host tested): `.ir` files |
| `ir_ac.c` | Portable (host tested): air conditioner states to signals |
| `ir_plan.c` | Portable (host tested): durations to whole carrier periods, without accumulating the rounding |
| `bcm_ir.c` | Hardware backend: PWM + DMA transmitter, GPIO interrupt receiver |
| `pv_ir.c` | Emulator backend: `struct czpv_ir` (`CZPV_F_IR`), see [emu.md](emu.md#infrared) |

## Hardware

* **Transmitter**: GPIO12 drives the gate of a MOSFET, high = LED on. It is PWM0 channel 1 (ALT0). The PWM runs as a
  serializer with a clock of 32 times the carrier: one 32-bit word of its FIFO is one carrier period, with ones for the
  on-time. DMA, paced by the PWM's DREQ, feeds it with one control block per mark or space (1024 periods at most), which
  reads from a run of equal words. The runs are real memory on purpose: with a control block that read one word again
  and again (no `SRC_INC`), the pin carried garbage, also in the spaces. The timing does not
  depend on the CPU, which sleeps until the DMA's interrupt. A last block of zeros pushes the signal out of the FIFO.
  Afterwards the pin is a low output, the DMA channel is free and the clock is off. If the clock does not start, sending
  fails with `-CZ_EIO` and the PWM is not touched.
* **Receiver**: GPIO13, low while the module sees a carrier near 38 kHz, with the internal pull-up. Both edges interrupt,
  and the handler stores the time since the last one (`cz_time_us()`). The interrupt is on only between `cz_ir_rx_open()`
  and `cz_ir_rx_close()`, because lamps and sunlight cause edges too. The module itself is always powered.
* There is nothing to probe: on hardware `cz_ir_present()` is always true, also on the Lite.

## Receiving and learning

`cz_ir_rx_read()` sleeps until the first mark, then until the signal can be over: 120 ms of silence (the repeat
frames of NEC are 96 ms apart), after 1 s of a held key the next gap of 15 ms, and 2 s at the latest. At most 1024
durations are kept.

`cz_ir_learn()` splits the capture at spaces over 5.5 ms. If the full frames decode to one code of a known
protocol, that is the result; a first frame that was cut, single flashes and NEC's repeat frames do not matter. Otherwise it
is raw: a repeated frame is kept as often as it came, three times at most, and different frames (air conditioners)
stay together with their gaps. Known protocols are sent with their nominal timing, not with that of the capture.

| Protocol | Carrier | Address / command | Repeat while held |
|---|---|---|---|
| NEC, NECext | 38 kHz | 8 / 8 bit with inverses; 16 / 16 bit | short frame every 108 ms |
| Samsung32 | 38 kHz | 8 / 8 | the frame every 108 ms |
| Kaseikyo (AEHA, 48 bit) | 37 kHz | id, vendor, genres / 10 bit | the frame every 130 ms |
| SIRC, SIRC15, SIRC20 | 40 kHz | 5, 8 or 13 / 7 | every 45 ms, at least 3 frames |
| RC5, RC5X, RC6 (mode 0) | 36 kHz | 5 / 6; 8 / 8 | every 114 / 107 ms; the toggle bit changes with each press |
| raw | as in the file, 38 kHz when learned | — | after 0.4 s, only signals up to 150 ms |

AEHA codes of other lengths or with other check bits are learned as raw signals and described as "AEHA  N bits". A remote
with a toggle bit in an unknown protocol works once per learned button on some devices, which take the same bit
again for a held key.

`cz_ir_send(signal, held, arg)` blocks for the frames of one key press. Between frames it calls `held(arg, ms)`,
which waits up to `ms` and returns false as soon as the key is up.

## Air conditioners

An air conditioner's remote sends its whole state with every key, so a preset is a state, `cz_ir_ac_t`, and
`cz_ir_ac_encode()` makes a raw signal of it. One common code per maker:

| Id | Code | Bytes | °C | Without |
|---|---|---|---|---|
| `daikin` | ARC433 / ARC466A family | 8 + 8 + 19 | 10-32 | |
| `mitsubishi` | 144 bit, sent twice | 18 | 16-31 | |
| `panasonic` | 216 bit | 8 + 19 | 16-30 | |
| `hitachi` | 424 bit, with a leader | 53 | 16-32 | auto; a fan speed in dry mode other than low |
| `fujitsu` | AR-RAH2E family | 16, off: 7 | 16-30 | |
| `toshiba` | 72 bit, sent twice, MSB first | 9 | 17-30 | |
| `sharp` | A907 | 13 | 15-30 | fan only; a temperature in auto and dry |
| `mhi` | Mitsubishi Heavy, 152 bit | 19 | 17-31 | |

The layouts are our own code from published facts about the remotes (the reference was the documentation and the captures in
IRremoteESP8266, LGPL: nothing of its code is here). The host test compares with captured codes. **No air conditioner
has been tried yet.** Vanes are on automatic, clock and timers are not set. Hitachi has the key in its code: we always send
"power / mode". Sharp and Fujitsu tell "turn on" from "is on", hence `was_on`.

In the app a change is sent 350 ms after the last key, so that several steps are one signal, and saved in the file. The state is
the comment `# ac: daikin on cool 26 auto` before the first button (`cz_ir_remote_t.ac`). A remote with it opens as the
air conditioner's screen.

## Files

One remote per file, `/sd/remotes/NAME.ir`, in the text format of the Flipper Zero (`Filetype: IR signals file`; `IR
library file` is read as well). A protocol we cannot send is kept as `CZ_IR_UNSUPPORTED` with its name, address and
command, so saving loses no button. Comments are not kept, but for ours: `# key: P` before a `name:` is the
key that sends the button in the Remote app (`cz_ir_button_t.key`; `cz_ir_keys_assign()` gives the others a free one). Other programs
skip it. A broken entry, more than 200 buttons or more than 1024
durations make `cz_ir_load()` fail instead of dropping something. `cz_ir_save()` writes `NAME.ir.new` and renames it.

## Tests

* `tests/host/ir/run.sh`: every protocol with stretched marks and jitter, known frames bit by bit, files with keys, learning (cut
  frames, noise, repeats, two-part messages, random input), files, the carrier plan.
* `run_all.py -k ir`: the command and the app (`ir.remote_ac`: the presets) against the simulated remote control.
* `tests/hwmode/run.py ... "ir send NEC 4 8" "ir recv 1" "ir test"`: fails cleanly without the PWM.
* On the device, `ir test` checks the LED and the receiver together.

ELF apps cannot use infrared yet: there is no system call for it.
