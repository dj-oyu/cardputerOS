# emu: running CardputerOS in the CardputerZero emulator

The real CardputerOS kernel runs in `qemu-system-aarch64 -M raspi3ap` (512 MiB). Its RAM is a
shared file, and the board devices are paravirtual (PV) devices in a 16 MiB window of that RAM at
0x1B000000 (`include/cz/pv.h`). The host side of the bridge lives in `emu/`:

| Part | Path | What it does |
|---|---|---|
| core library | `emu/core`, `emu/include/czemu.h` | creates the sparse shared RAM file, writes the PV header, launches/supervises QEMU (reboot → relaunch, poweroff → stop), host time, input ring, frame buffer, audio PCM ring, libslirp NAT, WiFi simulator, Bluetooth (bt agent's simulator in `emu/sim/bt`), battery/power button, PV console, USB device port (rings; the PC is `tools/emu/usbhost.py`), simulated IMU and camera (`core/sensors.c`, left out for the Lite) and infrared (`core/ir.c`), optional boot firmware emulation (A/B slots, tryboot), instance registry |
| plugin | `emu/plugin` → `emu/build/libczbridge.dylib` | app for the [CardputerZero emulator](https://github.com/CardputerZero/emulator): full-screen 320x170 LVGL canvas fed from the PV frame buffer, keyboard + skin → PV input, audio via SDL, all services above |
| headless helper | `emu/helper` → `emu/build/czhelper` | net/WiFi/BT services for `tools/emu/czrun.py --net`, or a standalone headless runner |
| czrun | `tools/emu/czrun.py` | headless test runner (see `-h`), used by every agent |

## Quick start (GUI)

Requirements (Homebrew): `qemu sdl2 (or sdl2-compat) freetype libpng pkg-config cmake libslirp`.

```sh
emu/build.sh                 # clone + build the emulator (pinned commit) and emu/ (plugin, czhelper)
emu/run.sh                   # build kernel + SD image if missing, open the emulator
emu/run.sh -B build/emu      # use build/emu/kernel8.img and build/emu/sd.img
emu/run.sh -k path/kernel8.img --sd none --link-up --hostfwd tcp:8080-:80
emu/run.sh --fw              # boot like the real firmware: kernel chosen by the SD card (A/B updates)
emu/run.sh --lite            # a Cardputer Zero Lite: no camera, no IMU
```

`emu/build.sh` clones `CardputerZero/emulator` into `tools/cache/emulator` (commit `bd7848a`,
= release v1.0.0) and builds it with CMake (`--no-emulator` builds only `emu/`). `emu/run.sh`
options: `-B BUILD` (default `build/default`), `-k KERNEL`, `--sd IMG|none`, `--fresh-sd`
(re-run `tools/mkimage.py --emu`), `--no-build`, `--emulator PATH` (binary or `.app`),
`--hostfwd SPEC`, `--ssh-port N`, `--link-up`, `--battery PCT[c]`, `--fw` (boot firmware
emulation, below), `--fw-no-tryboot`, `--no-usb`, `--lite`. The guest serial console is
logged to `build/emu/run/serial.log` and echoed to the terminal (typing in the terminal goes to
the guest shell).

Manual launch (the emulator needs an absolute plugin path):
```sh
CZ_KERNEL=$PWD/build/default/kernel8.img CZ_SD=$PWD/build/default/sd.img \
  tools/cache/emulator/build/cardputer-emu $PWD/emu/build/libczbridge.dylib
```

**Prebuilt emulator app**: the release builds on GitHub (e.g. `dev-20260604-143818-b3b5b12`,
`M5CardputerZero-Emulator-macOS-arm64.zip`) work too, tested:
`emu/run.sh --emulator "/path/M5CardputerZero Emulator.app"`. v1.0.0 has no binaries. The plugin
links Homebrew's `libslirp` (and glib), so `brew install libslirp` is still needed. If macOS
blocks loading the plugin into the ad-hoc signed app, run `codesign -s - -f emu/build/libczbridge.dylib`.

## Controls

| Host | Guest |
|---|---|
| Mac keyboard | `CZPV_EV_KEY` with `CZ_KEY_*` code, modifiers and the typed Unicode character (from SDL text input; Enter/Tab/Backspace/Esc carry `\r \t \b 0x1b`). Arrows, F1-F12, Home/End/PgUp/PgDn, Delete work directly. The guest does key repeat. |
| clicks on the skin keys | raw TCA8418 matrix events (`CZPV_EV_MATRIX`), so the guest's keymap/layers run exactly as on hardware. `CZ_SKIN_KEYS=key` sends translated key events instead. |
| skin `sym` `Aa` `fn` `ctrl` `alt` | sticky toggles in the skin; the plugin holds the matrix key down while the toggle is on (e.g. `fn` on, click `z` → Left) |
| side buttons ESC / HOME / TALK / NEXT | Esc / Home / F3 / Tab |
| skin POWER (and Cmd+P) | power button (`czpv_power.power_btn_count`, never also `CZ_KEY_POWER`): a press toggles sleep. When the guest is off it boots it again. The emulator's own "Reset the emulator?" dialog then appears: **Yes** hard-resets the guest. |
| Cmd+R | hard reset of the guest (with `--fw` like a power cycle: the tryboot flag is gone, `config.txt` boots) |

Display: frame updates only when the guest's `frame_seq` changes. The guest backlight dims the image,
and display power off shows black. Guest poweroff closes the emulator (`CZ_POWEROFF=stay` keeps it
open and shows "Powered off").
Audio: SDL output at the guest's rate/channels with the guest volume. A2DP audio sent to the
simulated BT headphones plays as well.

## Network, WiFi, Bluetooth (GUI and `czrun --net`)

| Service | Behaviour |
|---|---|
| net (libslirp NAT) | guest 10.0.2.15/24 via DHCP, gateway 10.0.2.2, DNS 10.0.2.3, real internet via the host. MAC `02:43:5a:00:00:01`. Frames pass only while `czpv_net.link_up` = 1, i.e. after the guest joins a WiFi network (or with `--net-link-up` / `CZ_NET_LINK=up`). IPv6: prefix `fd43:5a::/64`, router and host `::2`, DNS `::3`; environment variables for tests are in [net.md](net.md) (IPv6). |
| forwards | `127.0.0.1:2222 → guest:22`, so `ssh -p 2222 user@127.0.0.1` works once sshd runs. If 2222 is busy (another emulator!), a free port is used: czrun prints a WARNING and exports `$SSH_PORT`, the plugin logs `ssh: ssh -p N`. Extra forwards: `--hostfwd tcp:8080-:80`, `udp:127.0.0.1:5353-:53` (QEMU syntax; plugin: `CZ_HOSTFWD="spec,spec"`). |
| WiFi simulator | APs `CardputerNet` (WPA2, password `cardputer`, -48 dBm), `CafeFree` (open, -63 dBm), `Neighbor-5G` (WPA2, `neighbor5g`, -84 dBm). Scan ~0.4 s, connect ~0.6 s (1.2 s weak AP) → CONNECTED + link up. Wrong password → -CZ_EAUTH (-201), unknown SSID → -CZ_ENOENT (-2). Disconnect → link down. `ap_down SSID` / `ap_up SSID` take an AP off the air: an associated guest loses the link (`pv-wifi: link lost`) and reconnects when it is back. |
| Bluetooth | the bt agent's controller simulator (`emu/sim/bt`, rebuilt automatically when it changes), otherwise a stub answering HCI Reset. The controller is reset and stale output dropped when the guest powers BT on. Input is discarded while it is off. |

## Boot firmware emulation (`emu/run.sh --fw`)

QEMU boots one `-kernel` directly, so by default the GUI emulator always runs the kernel given with
`-k` / `CZ_KERNEL`, does not advertise `CZPV_F_FIRMWARE`, and `update apply` refuses ("tryboot
unavailable"). With `--fw` (`CZ_FIRMWARE=1`, core: `cfg.firmware`) and an SD image, the core plays
the Raspberry Pi boot firmware exactly like `czrun --fw` (docs/modules/update.md):

* Before **every** QEMU launch (first boot, guest reboot, watchdog reset, Cmd+R, power on) it reads and
  clears `czpv_header.reboot_flags` (one-shot) and runs `python3 tools/emu/czfw.py select --sd SD.img
  [--tryboot] --out FILE --boot N`, i.e. the same Python code as `czrun --fw`: `tryboot.txt` when the
  flag `CZPV_REBOOT_F_TRYBOOT` is set (`config.txt` if it is missing), else `config.txt` (+ `include
  os.txt`), `[all]`/`[none]`/`[tryboot]`/model filters, last `kernel=` wins, default `kernel8.img`; a trial
  kernel that is not on the card = power cycle → normal boot. The chosen kernel is extracted with mtools
  and booted; `-k` is ignored (`emu/run.sh` only uses it to create a missing SD image).
* `CZPV_F_FIRMWARE` is set in `host_features`, so the kernel reports `tryboot: available`.
* Watchdog during a trial (tryboot) boot: QEMU's PM watchdog resets at once, so the kernel does not arm
  it in the emulator. Instead a guest panic (`guest_state` PANIC for 1.5 s) or a PV heartbeat stalled
  for 15 s (`CZ_FW_WDOG=S`) relaunches QEMU, and the firmware boots `config.txt` (the old slot).
  A panic outside a trial boot stays on screen as before.
* The firmware's lines go into the serial stream / serial log, as in czrun:
  `[czfw] boot 1: config.txt + os.txt -> kernel8.img`, `[czfw] reset (guest reboot)`,
  `[czfw] boot 2: tryboot.txt -> kernel8b.img (tryboot)`, `[czfw] trial boot crashed: watchdog reset in 1.5 s`.
* `--fw-no-tryboot` (`CZ_FW_NO_TRYBOOT=1`): firmware without tryboot (flag ignored).
* Needs `python3` and mtools (`brew install mtools`); both are also searched in `/opt/homebrew/bin` and
  `/usr/local/bin` (an `.app` started from Finder has a minimal `PATH`; `CZ_PYTHON` overrides).
  Without `--fw` nothing changes.

The SD image keeps its slots between runs (`build/<dir>/sd.img`); `emu/run.sh --fw` prints which kernel
`os.txt` selects. `--fresh-sd` re-creates the card with the freshly built kernel in slot A.

## USB device port ("Connect to PC")

The core advertises `CZPV_F_USB` and initialises the two USB message rings like czrun (`CZ_USB=0` /
`--no-usb` turns it off), so the USB app's **Connect to PC** and `usb drive` work in the GUI emulator.
The PC side is `tools/emu/usbhost.py`, attached to the emulator's shared RAM file:

```sh
python3 tools/emu/usbhost.py list                     # running emulators
python3 tools/emu/usbhost.py info                     # device port state (no bus traffic)
python3 tools/emu/usbhost.py copy x.czu /update.czu   # plug in, enumerate, copy like a PC, sync, eject, unplug
python3 tools/emu/usbhost.py read /os.txt os.txt      # plug in, copy a file from the card (stays plugged in)
python3 tools/emu/usbhost.py ls /  |  eject  |  disconnect
python3 tools/usbupdate.py --emu x.czu                # tools/usbupdate.py's steps (remove older .czu, copy,
                                                      # read back + verify, eject) over the emulated port
```

* **Finding the emulator**: launch mode (GUI plugin, `czhelper --launch`) registers each instance in
  `$TMPDIR/czemu-instances/<pid>-<n>.info` (`pid=`, `shm=` RAM file, `offset=0x1b000000`, `sd=`,
  `kernel=`, `firmware=`, `usb=`, `started=`), removed when it exits; entries of crashed emulators are
  pruned by `usbhost.py` (with their private `czemu-*` RAM directory). `--shm auto` (default) = newest
  running emulator, `--pid PID` / `--shm pid:N` = that emulator
  process, `--shm PATH` = any RAM file (e.g. czrun's). The plugin logs its RAM file and registry entry.
* The commands wait up to `--wait` s (60) for the device: open the USB app → Connect to PC first.
* **One USB host at a time**: the port has a single host. `usbhost.py` (CLI, for its run) and czrun's
  `usb ...` verbs (for the czrun lifetime) take an exclusive `flock()` on the RAM file; a second host
  fails with `busy: another USB host ...`. The GUI plugin itself never drives the USB rings.
* The cable state lives in the shared RAM (`vbus`): `copy` unplugs at the end, `read`/`ls` leave the
  cable in (like a PC with the drive mounted), `eject` ejects, `disconnect` unplugs. A guest reboot
  clears the port (the next command enumerates again).

## Trying an OS update over USB

Step by step (two terminals; kernel A on the card, update package with another build):

```sh
python3 tools/build.py -B build/emu -j8                      # kernel A (build id printed in the OK line)
python3 tools/mkimage.py --emu -B build/emu                  # build/emu/sd.img: slot A = kernel A
python3 tools/build.py -B build/emu-b -j8                    # same tree linked again = new build id
python3 tools/mkupdate.py -k build/emu-b/kernel8.img -o build/emu-b/update.czu
emu/run.sh --fw -B build/emu --no-build                      # terminal 1: the emulator, firmware mode
```
1. In the emulator: `u` (jump to **USB**) → Enter; Down → **Connect to PC** → Enter → **Yes**.
   Status: *Waiting for the PC* (serial: `usbdrive: SD card exported over USB`).
2. Terminal 2 (the PC): `python3 tools/usbupdate.py --emu build/emu-b/update.czu`
   (or `python3 tools/emu/usbhost.py copy build/emu-b/update.czu /update.czu`).
3. The device mounts its card again and asks *Update CardputerOS 0.1 (A) -> 0.1 (B)?* → **Yes** (Enter).
   Progress, then "Restarting into the new version": the emulator relaunches QEMU with
   `[czfw] boot 2: tryboot.txt -> kernel8b.img (tryboot)`.
4. After `update.commit_s` (10 s) with the launcher running: *Updated to CardputerOS 0.1*;
   `version` in the terminal prints `build: <B>, slot B`, and `os.txt` on the card now says
   `kernel=kernel8b.img` (`mtype -i build/emu/sd.img@@1048576 ::os.txt`). The next start of
   `emu/run.sh --fw` boots slot B. USB app → *Previous version* rolls back.

To see the fail-safe path, build B with `python3 tools/build.py -B build/emu-b -j8 -D
CZ_TEST_PANIC_ON_BOOT` and put a file `/system/update/test-panic` on the card (e.g. in the same USB
session: `usbhost.py copy --no-eject flag.txt /system/update/test-panic`, then the package): B panics in
its trial boot, the emulated watchdog restarts slot A 1.5 s later, and A reports *Update failed*.
`tests/host/emu/run.sh --update` runs this whole flow in the GUI emulator automatically.

## Camera, IMU and the Lite model

The Cardputer Zero has a camera and an IMU; the **Cardputer Zero Lite** has neither. The emulator
simulates both by default and leaves them out for the Lite. The guest then sees what a Lite shows: no
feature bit, so the camera and IMU drivers register nothing, Camera and Level vanish from the
launcher, and `camera` / `imu` print "no camera / no IMU on this device".

| | Full model (default) | Lite |
|---|---|---|
| czrun | — | `--lite` or `CZ_MODEL=lite` |
| GUI (`emu/run.sh`) | — | `--lite` or `CZ_MODEL=lite` |
| `czhelper --launch` | — | `--lite` |
| feature bits | `CZPV_F_IMU`, `CZPV_F_CAMERA` | none |

Two implementations of one model: `tools/emu/czsensors.py` (czrun) and `emu/core/sensors.c` (GUI and
`czhelper --launch`, service `CZEMU_SVC_SENSORS`). Keep them in step.

* **IMU** (`struct czpv_imu`): the device's orientation (pitch, roll, heading) gives the accelerometer
  ("up", 1 g) and the magnetometer (30 µT north, 35 µT down); gyro as set; 25 °C. Flat and facing
  north at start.
* **Camera** (`struct czpv_camera`, 4 frame buffers in the PV window): one 640x480 RAW8 RGGB scene
  (sky, sun, house, hills, a colour chart) rendered at start with the response red 0.55, green 1,
  blue 0.7. Each frame is the scene × exposure × gain / (10 ms × 1x) × light + black level 16, written
  at the guest's frame rate into the next buffer the guest is not reading.

Driving them:

* czrun script: `imu tilt PITCH ROLL [HEADING]`, `imu accel X Y Z`, `imu gyro X Y Z`, `imu nomag`,
  `camera light L` (1 = daylight). In Python tests: `emu.sensors.set_tilt(p, r, h)`,
  `emu.sensors.light = L`.
* GUI: `CZ_IMU_TILT=pitch,roll[,heading]` at start. The core API is `czemu_imu_tilt()`,
  `czemu_imu_gyro()` and `czemu_camera_light()` (`emu/include/czemu.h`).

## Infrared

`struct czpv_ir` (`CZPV_F_IR`, both models) carries signals as lists of durations in µs, mark first.

* **czrun** (`tools/emu/czir.py`): `ir nec ADDR CMD [REPEATS]` and `ir raw US US ...` press a key of a remote control
  (an error while the guest does not listen); `ir loop on|off` reflects what the guest sends into its
  receiver. Every signal the guest sends is printed. In Python tests: `emu.ir.send(durations)`,
  `emu.ir.listening()`, `emu.ir.sent` (carrier, duty, durations).
* **GUI and `czhelper --launch`** (`emu/core/ir.c`): a demo remote presses a key every 1.5 s while the guest
  listens (NEC, address 4, eight commands in turn), so the Remote app can be tried. What the guest sends is logged.

## Headless tests: czrun

```sh
python3 tools/emu/czrun.py -k build/<agent>/kernel8.img --net \
    --run 'wait boot complete; sleep 1; serial wifi connect CafeFree\n; waitnew pv0: ip
           wait sshd: listening; host (sleep 2) | nc -w 4 127.0.0.1 $SSH_PORT | grep -aq SSH-2.0'
```
(For a real login put a public key in `/sd/system/ssh/authorized_keys` on the SD image, as
`tests/host/shell/ssh.czs` does.)

Additions by emu (old CLI and `Emu.push_event` unchanged):
* `--net` (spawns czhelper; built on demand), `--net-link-up`, `--hostfwd SPEC`, `--ssh-port N`,
  `--trace-net` (one line per frame: `net h->g DHCP ACK ...`), `--audio-fast`. Audio is now
  drained in real time (`--audio x.wav` records the true duration).
* `waitnew <regex>`: like `wait`, but only matches output that arrived after the last input/control
  command. Plain `wait` searches the whole log, so it can match an earlier line.
* `serial <text>`: UTF-8, spaces kept (also at the end), escapes `\n \r \t \b \e \x3b`(;). Quoted
  form `serial "a; b\n"` may contain `;` (`\"` = quote). Same for `type` and `pvcon`. Other `\xHH`
  pass through literally, for guest `echo -e`.
* `serialhex 03` (raw bytes, e.g. Ctrl-C), `pvcon <text>` (lossless input via the PV console ring).
* `key NAME[+mods]` now carries the character: `key SPACE` → ' ', `key a+shift` → 'A',
  `key 2+shift` → '@', `key ENTER` → '\r'. Punctuation names: MINUS SLASH COMMA DOT ...
* `key_down`/`key_up NAME[+mods]`, `matrix_down`/`matrix_up R C` (hold keys/modifiers, key repeat).
* `btdev connect|drop NAME`, `btdev report NAME HEX` (with `--net`): a simulated Bluetooth device connects to the guest, loses
  its link, sends a HID report. `--mic FILE`, `--headphones`: the microphone and the headphone jack.
* `ap_down SSID`, `ap_up SSID`, `link up|down` (with `--net`), `host <cmd>` (fails on exit != 0).
* `--lite`, `imu ...`, `camera light L`: see [Camera, IMU and the Lite model](#camera-imu-and-the-lite-model).
* `--hdmi [WxH]` (default 1920x1080) attaches an emulated HDMI monitor: the guest's HDMI driver uses
  QEMU's mailbox frame buffer and publishes it in the PV header. `hshot FILE [SCALE]` saves it as a PNG
  (default scale 0.5: 960x540 for 1080p; nothing is written while the output is off),
  `hdmi plug|unplug` toggles hot-plug, `--hdmi-unplugged` boots without a monitor. The GUI plugin does
  not show the HDMI picture yet.
* `--mouse [rel|tablet][@PORT]` (default `tablet@1`) adds QEMU's `usb-mouse` (relative) or
  `usb-tablet` (absolute) on the guest's USB host port, after any `--qemu-arg` (so `rel@1.2` can sit
  behind a `-device usb-hub,port=1` given there), and a QMP socket in czrun's temporary directory.
  Script verbs send `input-send-event` through it: `mouse move DX DY`, `mouse at X Y` (screen pixels:
  the HDMI mode with `--hdmi`, else 320x170; tablet only), `mouse abs X Y` (0..32767),
  `mouse down|up|click|dclick [left|right|middle]`, `mouse wheel N` (+ = up). QEMU's hub is full speed,
  so no split transactions happen in the emulator (they have a host test, usb-host.md).
* `--usbkbd [PORT]` (default `1`) adds QEMU's `usb-kbd` (a boot keyboard with LEDs) the same way;
  with `--mouse` too, both on their default ports, czrun puts a `usb-hub` on port 1 with the mouse
  on 1.1 and the keyboard on 1.2. `usbkey KEY[+mods]` presses and releases a key (a QEMU qcode such
  as `a`, `ret`, `esc`, `home`, `f5`, `kp_1`, `caps_lock`, `ro`, `yen`, `meta_l`, or one character;
  mods `shift ctrl alt meta altgr`), `usbkey_down` / `usbkey_up` hold it (key repeat), `usbtype TEXT`
  types like a US keyboard (`\n \t \b \e`). QEMU's DWC2 asserts when a device is removed with a
  transfer queued, so `device_del` does not work for an unplug test (use `usbhost stop`).
* Serial output is decoded as UTF-8 incrementally (multi-byte characters split across reads are kept).
* czrun returns as soon as the guest powers off.

czhelper standalone: `emu/build/czhelper --shm FILE [--offset 0x1B000000] [--hostfwd SPEC]...
[--ssh-port N] [--link-up] [--no-net|--no-wifi|--no-bt] [--trace-net] [--ppid PID]`. In attach mode
stdin takes control lines (`ap_down SSID`, `ap_up SSID`, `link up|down`, `btdev ...`, `quit`).
`czhelper --launch -k kernel8.img [--sd sd.img]` runs QEMU too (serial on stdio), with the USB port
(`--no-usb`), the simulated camera and IMU (`--lite`: none) and registered for `usbhost.py`; `--fw` (+ `--fw-no-tryboot`, `--fw-wdog S`,
`--fw-panic-reset S`, `--fw-tool PATH`, `--python PATH`) = headless firmware mode (`-k` not needed).

## Plugin environment variables

`CZ_KERNEL`, `CZ_SD` (`none` = no card), `CZ_QEMU`, `CZ_ROOT` (repo root; found automatically from
the plugin path), `CZ_HOSTFWD`, `CZ_SSH_PORT` (0 none), `CZ_NET=0`, `CZ_NET_LINK=up`,
`CZ_NET_TRACE=1`, `CZ_BATTERY=40` / `40c` (charging), `CZ_HEADPHONES=1`, `CZ_AUDIO=0`,
`CZ_SERIAL_LOG=file`, `CZ_SERIAL_ECHO=0`, `CZ_SERIAL_STDIN=1`, `CZ_CONSOLE_LOG=1`,
`CZ_SKIN_KEYS=key`, `CZ_HOST_REPEAT=1`, `CZ_POWEROFF=stay`, `CZ_VERBOSE=1`, `CZ_KEY_TRACE=1`,
`CZ_USB=0` (no USB device port), `CZ_FIRMWARE=1` (boot firmware emulation, needs `CZ_SD`),
`CZ_FW_NO_TRYBOOT=1`, `CZ_FW_WDOG=15` (trial boot heartbeat watchdog, s), `CZ_PYTHON` (for czfw.py),
`CZ_MODEL=lite` (no camera, no IMU), `CZ_IMU_TILT=pitch,roll[,heading]`.
`CZ_SCRIPT='cmd; cmd'` drives the GUI for tests (`sleep`, `wait REGEX`, `type`, `key NAME[+mods]`,
`click X Y`, `skinkey NAME`, `lcdshot FILE`, `serial TEXT`, `power`, `reset`, `battery`,
`ap_down/ap_up SSID`, `stats`, `quit`). `CZ_SCRIPT_TIMEOUT` sets the timeout. `type`/`key x` send
key down/up only (no synthetic `SDL_TEXTINPUT`: that crashes inside sdl2-compat); the plugin then
sends the key's US character, as for any key without text input.

## Tests

```sh
tests/host/emu/run.sh                      # C unit tests (WiFi sim, rings, keymap) + czhelper vs fake guest
tests/host/emu/run.sh --guest --gui -k build/emu/kernel8.img
    # + real guest: WiFi connect, DHCP, ping, AP loss/reconnect, ssh banner through the forward
    # + GUI: emulator 15 s with the plugin, frames rendered, keyboard/skin keys reach the guest,
    #   window capture (screencapture -l) in build/emu/plugin-test/
tests/host/emu/run.sh --update -k build/emu/kernel8.img [--kernel-b build/emu-b/kernel8.img]
    # + OS update over USB in the GUI (firmware mode): launcher `u` -> USB app -> Connect to PC (keys),
    #   usbhost.py --shm auto copy, Enter on the prompt, relaunch tryboot.txt -> kernel8b.img, commit,
    #   `version` = build B slot B, os.txt on the card = kernel8b.img; LCD shots + window captures of
    #   the prompt and the final launcher in build/emu/update-test/
python3 tests/host/emu/test_plugin.py --emulator "/path/M5CardputerZero Emulator.app"   # prebuilt app
```
The default part also runs `tests/host/emu/test_fw.py` (seconds, no window): `czfw.py select` against
czrun's `Firmware.select_kernel` on several cards (same kernel, config file, bytes, log line; power
cycle fallback, failure exit) and the C core through `czhelper --launch --fw` with a fake QEMU (tryboot →
`tryboot.txt`; trial panic / hang → watchdog reset → `config.txt`; commit → plain reboot boots
`kernel8b.img`; `--fw-no-tryboot`; no reset outside a trial; without `--fw` unchanged; feature bits, USB
ring geometry, registry, `usbhost.py --pid info`, second USB host refused).

## Limitations

* macOS only for the GUI build scripts (the core/helper are portable C11 + POSIX).
* The plugin is compiled against the emulator's LVGL 9.5 headers/`lv_conf.h`. A prebuilt app with
  a different LVGL build may be ABI-incompatible (the 2026-06-04 dev build works).
* The PV power button is a counter, so a long press (power-off request) cannot be made from the skin.
  Use the guest's `poweroff` command.
* Firmware mode: QEMU restarts on every reboot (a fresh process; serial log, window and registry stay).
  The emulated watchdog is the czfw one (panic / heartbeat), not the BCM2835 PM watchdog.
* The emulated USB port has no PC of its own: nothing enumerates the drive until `usbhost.py` runs, so
  the USB app shows *Waiting for the PC* (like a cable without a PC behind it).
* Closing the window sets `host_request = CZPV_REQ_SHUTDOWN`, but the guest does not handle it yet
  (docs/requests/emu.md), so QEMU is stopped after 1.5 s without a clean unmount.
