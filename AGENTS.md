# AGENTS.md: working on CardputerOS

This guide is for coding agents (and people) who change this repository. Read it before you edit
anything. For the design, see [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md); for pins and chips,
[docs/HARDWARE.md](docs/HARDWARE.md). Each module is documented in `docs/modules/<module>.md`, and the
user guide is [docs/USAGE.md](docs/USAGE.md).

## What this is

CardputerOS is a bare-metal OS for the M5Stack Cardputer Zero: Raspberry Pi CM0, BCM2710A1,
Cortex-A53, 512 MB. The Raspberry Pi GPU firmware loads `kernel8.img` and there is no Linux. It is
freestanding C11 built with `aarch64-elf-gcc` against our own libc (`include/libc`, `lib/libc`). It
uses one core, cooperative threads and tickless WFI idle; the other three only compute (`cz_parallel_for`, `cz_offload`, `cz_away`, and ELF apps at EL0). Battery life is a primary goal.

It runs in two places, and `cz_platform()` tells them apart:

* **QEMU `raspi3ap` with paravirtual (PV) devices** (`CZ_PLATFORM_EMU`). Every automated test runs
  here. `tools/emu/czrun.py` runs it headless, and `emu/` holds the bridge for the CardputerZero emulator GUI.
* **The real device** (`CZ_PLATFORM_HW`). The following have been checked on hardware:
  * boot, LCD, keyboard, SD (IRQ + DMA), RTC and the battery gauge;
  * WAV/MP3/Opus/AAC playback, playlists and cover art;
  * WiFi WPA2/WPA3 with DHCP/SNTP and mDNS, the SSH server with SFTP/scp, TLS (HTTPS downloads), and BT
    on/scan/pairing and A2DP headphones (two models) with reconnecting, buttons and the volume link, with WiFi connected;
  * the panic restart (watchdog), the guard (hung code, ELF apps that hang or crash) and boot entropy from the firmware DTB;
  * IPv6 (SLAAC, DNS, ping, outgoing TCP) and TLS 1.3;
  * the USB serial console, USB, SSH and online updates (tryboot; from the GitHub release v0.2),
    `pkg` from a test index, and Python;
  * the Web app (`--web --oxide`): its test pages, three sites, scripts, canvas 2D (run 86) and WebGL (test page and five public samples, run 105), without keys pressed by hand;
  * ELF apps from the SD card, and the SDK's `make run` over SSH;
  * CHIMERA speaking Japanese sentences prepared on a PC (understood by the user, run 79);
  * ELF apps at EL0: isolation, refused calls, crashes and hangs that end only the app (run 44), the permission question and Settings > App permissions (tried by the user);
  * resizing windows and full screen on the HDMI desktop, and pulling the SD card and putting it back (tried by the user, run 51);
  * czgit with GitHub: clone, pull and push over HTTPS (with a token) and over SSH (run 86);
  * infrared: the receiver decodes what the LED sends, in every protocol, a light with its remote (run 45), and learning and
    sending in the Remote app (tried by the user, run 51);
  * the wired LAN (USB host mode: the GL852G hub and the SR9900A, USB switch on Host);
  * the IMU (BMI270 + BMM150, the compass lying flat) and the camera (IMX219, indoor light, frame rate);
  * the USB drive (mass storage) mode with macOS (mount, copy, eject) and Windows;
  * a USB mouse (a full-speed receiver behind the hub), a USB keyboard (US layout), and the HDMI desktop (a capture
    device and a 1080p monitor, also plugged in after the boot).

  The following have not:
  * the USB drive with Linux, and a cable pulled while it copies;
  * the JIS layout and the lock LEDs of USB keyboards, and monitors other than 1080p;
  * the drawing speed of Terminal and SSH with many more columns on the HDMI desktop;
  * the limits on the worker cores 1-3 (75 °C, battery at 10 %) and a hang on one of them (speed, current and a fault: run 47);
  * reconnecting Bluetooth headphones after a lost link (emulator only so far);
  * the microphone of wired headsets (the built-in one, that of Redmi Buds and the Recorder app work);
  * Bluetooth keyboards and mice, and LE pairing;
  * the compass while tilted, and the camera outdoors or under other lamps;
  * pulling the SD card while it is written to, and GPT cards;
  * ALAC, gapless playback between sample rates, several sounds at once, and copy and paste in the Terminal;
  * HTTP/TLS from an ELF app;
  * infrared with air conditioners (the presets too) and the range;
  * key clicks while music plays, and selecting with Shift + arrows in the Terminal;
  * standby current.

  Each device run is recorded under "実機の記録" in [docs/HW_BRINGUP.md](docs/HW_BRINGUP.md).

## Map

| Path | Contents |
|---|---|
| `kernel/` | boot, MMU, vectors, scheduler, IRQ, time, heap, HAL dispatch, weak stubs |
| `drivers/` | `soc` (mailbox, GPIO, I2C, SPI, DMA, UART), `display` (ST7789), `input` (TCA8418, keymaps, layers, USB keyboard keys), `storage` (SDHOST/SDHCI), `audio` (I2S + ES8389, microphones), `wifi` (CYW43439 SDIO), `bt` (HCI, A2DP, HFP microphone, HID and LE), `board` (IO expander, RTC, gauge), `usb` (DWC2), `imu` (BMI270 + BMM150), `ir` (infrared LED and receiver, codec, `.ir` files), `camera` (IMX219, Unicam CSI-2, software ISP), `hdmi` (firmware KMS planes, hot-plug), `vc` (VCHIQ transport to the VideoCore), `pv` (emulator devices) |
| `fs/` | VFS, FatFs glue, ramfs, settings store (`cz_setting_*`) |
| `net/` | `core`: lwIP port, sockets, DHCP/DNS/SNTP, mDNS · `ssh`: SSH-2 client and server, SFTP/scp · `tls`: BearSSL port, certificates, HTTP(S) client (`wget`, `curl`) |
| `lib/` | `libc` + libm, `libcz` (the library ELF apps run with at EL0: the API over system calls), `crypto`, `codecs` (WAV/MP3/FLAC/Vorbis/Opus/AAC, playlists), `image` (cover art: JPEG/PNG), `bearssl` and `opus` (build rules of the vendored libraries), `python` (MicroPython port), `web` (the Web app, only with `build.py --web`), `tgl` (TinyGL sketches: C compiler, register VM, preview), `nn` (small neural networks on the CPU: GGUF, 4-bit linear layers, attention; the Japanese reading model chibi-yomi and voice model chibi-tts) |
| `gui/` | `gfx` (drawing contexts, HiDPI scale, fonts, shapes) · `font` (FreeType glyphs) · `ui` (app framework, status bar, widgets, input routing, `wm.c`: the HDMI desktop) · `term` (VT100) |
| `services/` | `shell`, `player`, `recorder`, `power`, `usb` (gadget, MSC, ACM console), `update` (A/B slots, online updates and apps), `diag`, `elf` (apps from `/sd/apps`: loader, processes at EL0, system calls, permissions), `video` (H.264: MMAL decode, `h264` command) |
| `apps/` | launcher, settings, files, music, terminal, sshclient, python, usb, camera, level, recorder, remote, about (= "System"; also holds `appkit`, the shared app helpers). Also czgit, tour (the introduction: things to try) and shaderlab (C++), and as ELF apps on the card bambuddy, chimera and v3dbench |
| `include/cz/` | public headers: the contracts between modules |
| `sdk/` | the SDK's source (README, make rules `mk/app.mk`, `template/`, `tools/czapp.py`) and the example ELF app `examples/hello` (an `"elfapp"` module); `tools/mksdk.py` (`make sdk`) makes the SDK from a kernel build |
| `emu/` | emulator bridge: plugin, `czhelper` (libslirp NAT), WiFi/BT simulators, simulated IMU, camera and infrared |
| `tools/` | `build.py`, `mkimage.py`, `emu/czrun.py`, `czterm.py` (device console), `qa.py`, `symbolize.py`, `fetch_firmware.py`, `mkupdate.py` (packages, release index), `freetype.py`, `bearssl.py`, `opus.py`, `stb_image.py`, `aac_tables.py`, `mkelfapp.py`, `mksdk.py`, … |
| `.github/workflows/build.yml` | CI: the kernel (`--strict`, no warnings), the release SD card and the SDK for every push and pull request; tags `v*` become releases |
| `tests/host/<module>/run.sh` | host unit tests (macOS clang, ASan/UBSan) |
| `tests/integration/` | QEMU integration tests (`run_all.py`) |
| `tests/hwmode/` | real-hardware driver paths under plain QEMU |
| `config/` | `config.txt`, default `settings.ini`, `hwcheck.sh` |
| `third_party/` | vendored libraries (lwIP, FatFs, Monocypher, BearSSL, MicroPython, FreeType, minimp3, dr_flac, stb_vorbis, libopus, stb_image) |

## Rules

1. **Git.** Don't commit, push or change git state (checkout, reset, stash, rebase, clean) unless
   the user asks. Commits on the maintainer's machine are GPG-signed and wait for a Touch ID
   confirmation, so an unrequested `git commit` just hangs.
2. **Secrets.** Never run `cfg list` on the real device, and never paste its output anywhere: it prints
   saved WiFi passwords. Keep SSIDs, LAN addresses, passwords and personal names out of code, docs,
   committed logs and test fixtures. The emulator's `CardputerNet` / `cardputer` are fine to use.
3. **Licences.** Only permissive licences are allowed: MIT, BSD, ISC, zlib, public domain, CC0, and
   font licences of the same kind (ProggyClean MIT, Spleen BSD-2, Bitstream Vera for DejaVu).
   * Put the licence file next to the code or asset, and add one line to
     [third_party/README.md](third_party/README.md).
   * Firmware blobs and model weights are downloaded by `tools/fetch_firmware.py` (pinned, SHA-256 checked) into
     `tools/cache/` and are never committed.
   * Downloads go to `tools/cache/` or `build/` (both gitignored), with a pinned SHA-256.
4. **Never execute downloaded upstream code on the host.** That includes the Makefiles, scripts and
   test suites of a cloned project.
   * Read upstream data with our own tools, as `tools/mpy_genhdr.py` does.
   * Run upstream tests inside QEMU.
   * One exception, approved by the user: `tools/web_engine.py` runs the pinned Blood compiler (docs/modules/web.md).
   * `tools/mpy_runtests.py --cpython` feeds upstream tests to host CPython. Only the user opts into it.
5. **Real device.** Talk to it only through `tools/czterm.py`, which finds the port by USB ID
   `1209:0001` "Cardputer Zero". Never open any other `/dev/cu.usbmodem*` port: other boards (a
   MicroPython Pico) are attached to the same Mac. Do device work only when the task asks for it, and
   leave the device on a committed, working build.
6. **Generated files.** Change the generator and regenerate; never hand-edit the output.

   | Output | Generator |
   |---|---|
   | `gui/gfx/fonts/*.c` | `gui/gfx/tools/genfonts.py` |
   | `apps/launcher/assets.c` and `apps/about/ak_icons.c` | `apps/launcher/tools/gen_assets.py` (PIL; downloads DejaVu into `build/fontsrc/`). It rewrites both files, so `cmp` the one you did not mean to change. |
   | `apps/usb/usb_icon.c` | `apps/usb/tools/gen_icon.py` |
   | `apps/chimera/ch_tables.c`, `apps/chimera/chimera_icon.h` | `apps/chimera/tools/gen_tables.py` (needs a checkout of the original), `gen_icon.py` |
   | `docs/STATUS.md` | `tools/qa.py`. Only the `<!-- notes -->` block is hand-written. |
   | `third_party/micropython/**` | `tools/micropython.py update` only |
   | `third_party/freetype/**` | `tools/freetype.py update` only |
   | `third_party/bearssl/**` | `tools/bearssl.py update` only |
   | `third_party/opus/**` | `tools/opus.py update` only |
   | `third_party/stb_image/**` | `tools/stb_image.py update` only (it also writes the patch notes) |
   | `lib/codecs/aac_tables.c` and `lib/codecs/LICENSE-aac-tables.txt` | `tools/aac_tables.py` |
7. **Strict-clean.** `tools/build.py --strict` must pass with zero warnings and zero unresolved
   symbols.
8. **Test what you change, and look at what you drew.** UI work is not done until you have opened the
   screenshots yourself. When you report, list what you could not test, hardware especially.
9. **Power.**
   * No busy-waits and no polling loops.
   * No timers that keep firing while the system is idle.
   * Power down what is unused, and prefer IRQ + DMA.
   * If you touch an idle path, check `power` (wakeups/s) before and after.

## Build

```sh
python3 tools/build.py -B build/<task> -j8 --strict   # -> build/<task>/kernel8.img (+ kernel8.elf)
python3 tools/mkimage.py --emu -B build/<task>        # -> build/<task>/sd.img for QEMU
python3 tools/mkimage.py --emu -B build/<task> --keep # replace only kernel8.img, keep the card's files/settings
```

* **Build directory.** Use your own, `build/<task>`. `build/default` belongs to `make` and
  `build/release` to `make release`, and the user may be running the emulator from them.
* **`-D` flags.** A build directory remembers its `-D` flags and rebuilds everything when they change.
  Keep one directory per flag set: `-D CZ_SELFTEST` for the kernel self test, `-D CZ_FORCE_PLATFORM_HW`
  for hardware paths in QEMU, and `-D CZ_STALLCHECK` for a device that freezes without a trace. That build
  resets after 4 s without scheduling and logs where it hung at the next boot (docs/modules/kernel.md,
  "Stall check").
* **Without `--strict`.** A module that fails to compile is reported (`MODULE FAILED`) and the kernel
  still links. Symbols nobody defines resolve to address 0, and calling one faults with `FAR=0`.
* **Modules** are directories with a `module.json`; the keys are in the `tools/build.py` docstring.
  New `.c` files in an existing module are picked up automatically.
* **Toolchain.** `aarch64-elf-gcc` with `-nostdinc`: there is no newlib, no POSIX threads and no BSD
  sockets beyond `include/cz/net.h`.
* **CI.** GitHub Actions builds with the Arm GNU Toolchain (`aarch64-none-elf`, GCC 15.2, see
  docs/BUILD.md) and fails on any compiler warning, so code must also be warning-free there.

* **Apps outside the kernel** are ELF apps made with the SDK (`sdk/`, [docs/modules/elf.md](docs/modules/elf.md)); in the
  tree, a module with `"elfapp": true` (`apps/bambuddy`, `apps/chimera`, `apps/v3dbench`). What an app may do beyond its window needs a
  permission (`CZ_PERM_*`). An app that needs what ELF apps cannot have (the shell, message ports, worker cores) is
  built into the kernel, like shaderlab, czgit and tour.

## Test

Build `--strict` first, then pick the tests by what you touched:

| You changed | Run |
|---|---|
| portable code with a host suite (gfx, input keymaps, crypto, codecs, ssh, term, fs, update, usb, …) | `sh tests/host/<module>/run.sh` |
| anything in the kernel image | `python3 tests/integration/run_all.py -B build/<task> --artifacts build/<task>/test-artifacts -k <area>` (`--list` shows tests and areas) |
| UI, apps, drawing | the line above with `-k ui`, then **open the PNGs**; script your own screens with czrun (below) |
| a larger change, before handing over | `run_all.py` without `-k` (or `--quick`), plus every host suite you touched |
| hardware driver paths | a `-D CZ_FORCE_PLATFORM_HW` build + `tests/hwmode/run.py` (paths must fail cleanly without chips), then the real device |
| a full QA round | `python3 tools/qa.py`, which rewrites `docs/STATUS.md` |

`run_all.py` runs up to 8 tests at once (`-j N`; `-j1` for one at a time). Always pass `--artifacts` with your own directory. The default, `build/test-artifacts`, is shared.

### Driving QEMU with czrun

```sh
python3 tools/emu/czrun.py -k build/<task>/kernel8.img --sd build/<task>/sd.img --timeout 30 --run '
  wait boot complete; sleep 1
  serial app settings\n; sleep 1; shot build/<task>/settings.png
  key DOWN; key ENTER; sleep 0.5; shot build/<task>/settings-wifi.png'
```

* **Screenshots.** `shot` writes the 320x170 LCD at 2× (640x340 PNG). Open it with your
  image-reading tool.
* **Shell commands.** `serial <command>\n` runs a shell command on the console. `app <id>` brings an
  app to the front; the ids are `settings files music terminal python ssh usb camera level recorder remote about`.
  Prefer it to walking the launcher.
* **Keys.**
  * `key NAME[+mods]` sends a translated key.
  * `matrix <row> <col>` presses a raw keyboard-matrix position, which goes through the real keymap
    and layer logic.
  * In the launcher, letters jump to apps.
  * F/Z/X/C act as arrows wherever no text is typed; Aa + the letter types it.
* **Networking.** `--net` starts `emu/build/czhelper`: libslirp NAT, simulated APs (`CardputerNet` /
  `cardputer`) and a BT controller. The guest's SSH port is forwarded to `$SSH_PORT`.
* **Camera and IMU.** Simulated by default (`imu tilt P R [H]`, `camera light L` in a script).
  `--lite` emulates the Cardputer Zero Lite, which has neither; test both models when you touch them.
* **Infrared.** `ir nec ADDR CMD [REPEATS]` and `ir raw US US ...` press a key of a remote control while the guest listens;
  `ir loop on` reflects what the guest sends into its receiver. Tests read `emu.ir.sent`.
* **Bluetooth devices.** With `--net`, `btdev connect|drop NAME` and `btdev report NAME HEX` drive the simulated keyboards
  (`BT`, `LE`) and headphones (`CZ`).
* **Microphone.** czrun feeds a tone, or `--mic FILE`; `--headphones` plugs a headset in.
* **HDMI.** `--hdmi [WxH]` attaches a monitor (default 1920x1080) and starts the desktop; `hshot FILE`
  saves it (960x540 PNG), `hdmi unplug|plug` toggles hot-plug. Open those screenshots too.
* **Mouse.** `--mouse [rel|tablet][@PORT]` plugs QEMU's usb-mouse or usb-tablet (default) into the USB
  host port (`rel@1.2` behind a hub from `--qemu-arg`); the script drives it with `mouse move DX DY`,
  `mouse at X Y` (HDMI pixels with `--hdmi`, else LCD), `mouse click|dclick|down|up [button]` and
  `mouse wheel N`. Without a device, the guest's `mouse` shell command does the same.
* **Boot firmware.** `--fw` emulates the boot firmware (A/B slots, tryboot) for update tests.
* **Clock.** The emulator re-syncs the wall clock from the host, so `date set` does not stick there.
* **Processes.** Stop only the QEMU / emulator processes you started.
* **More.** `python3 tools/emu/czrun.py -h` lists every script command, including `waitnew`,
  `matrix_down`, `battery`, `power`, `host` and `ap_down`.

Kernel self test: `make selftest`, or build with `-D CZ_SELFTEST` and boot. Modules can add their own
tests behind `#ifdef CZ_SELFTEST_<MODULE>`.

## Real device

* **Enable the console.** Run `usb console on` on the device, or set `usb.console=1` in
  `/sd/system/settings.ini`. Put the USB switch on **Slave** and connect the right USB-C port to the Mac.
* **Commands.** `python3 tools/czterm.py run '<command>'` prints the output and the exit status. Also
  available: `ports`, `shell`, `get`, `put`. On Windows it needs pyserial and has no `shell`.
* **Checks in one go.** `python3 tools/czterm.py batch -f tests/device/<area>.czb --out build/hw/<run>
  [--update build/<task>/kernel8.img]` runs many commands over one connection, with `@expect` /
  `@reject` / `@status` checks and `@shot` screenshots, and ends with PASS/FAIL and the time taken.
  Prefer it to a chain of `run` calls.
* **Install a kernel.** `python3 tools/czterm.py update build/<task>/kernel8.img` installs the kernel
  to the other slot and trial-boots it (tryboot). It then waits for the new build to answer and commit.
  A build that hangs or crashes falls back to the old slot by itself.
* **See the screen.** `python3 tools/czterm.py shot out.png` takes a 2× PNG of the device's display
  (the `screenshot` shell command, read back over the console). Open it like a czrun screenshot. The
  home screen shows the user's WiFi name and IP address, so device screenshots stay in `build/` or
  your scratchpad, never in the repository.
* **The user may be using the device** (music, apps). Look before you change what is on its screen:
  `app list` shows the foreground app, `np` the player.
* **Logs.** `python3 tools/czterm.py logs build/hwlogs/<run>` copies `/sd/system/logs`.
  * Keep the matching `kernel8.elf` next to the logs.
  * Resolve addresses with `tools/symbolize.py <elf> <file|0xaddr…>`.
* **Record the run.** After device work, add a run section to "実機の記録" in
  `docs/HW_BRINGUP.md` (Japanese): the build id, what you measured, what you fixed.
* **Hardware-only code.**
  * Gate it on `cz_platform() == CZ_PLATFORM_HW`.
  * Write it from datasheets and vendor drivers; reference sources go in `tools/cache/ref/`.
  * Say in the module doc what has not run on hardware yet.

## Code conventions

* **Style.** C11 (gnu11), 4-space indent. Public symbols take the `cz_` prefix; everything else is
  `static`.
* **Headers.** Public APIs live in `include/cz/<module>*.h`. Change existing headers additively; never
  break a signature other modules use. Installed ELF apps are bound to these headers: an incompatible
  change (also a struct that grows) needs a new `CZ_ELF_ABI` (`include/cz/elfapp.h`).
* **Errors and logs.** Return `-CZ_E*` (`include/cz/types.h`). Log with `CZ_LOGI/W/E/D("tag", ...)`.
* **Cooperative threads.** A thread runs until it blocks or calls `cz_yield()`.
  * Wait with `cz_sleep_ms`, wait queues, semaphores or `cz_timer_*`.
  * Long computations call `cz_yield()` about every 5 ms.
  * IRQ handlers stay short and only wake threads.
* **Worker cores.** `cz_parallel_for()` (`include/cz/smp.h`) shares a long computation with cores 1-3; `cz_offload()` and `cz_away()` send one there (docs/modules/kernel.md, "Worker cores"). What runs there may
  read and write memory and use the heap, nothing else: no other kernel call, no static scratch buffer without a slot per core. A `-D CZ_CORECHECK` kernel panics at the usual mistakes.
* **DMA.**
  * Take buffers from `cz_dma_alloc()` (the non-cacheable pool). Any other buffer always needs
    `cz_dcache_clean` / `cz_dcache_invalidate` (`include/cz/mem.h`), whatever its address: on the
    device, the RAM above the PV window is a second, cacheable heap pool (see `include/cz/board.h`).
  * Hand DMA engines bus addresses: `CZ_PHYS_TO_BUS(ptr)`, `CZ_PERIPH_BUS(offset)`.
* **Registration.** `CZ_INIT(fn, level)`, `CZ_APP(...)` and `CZ_SHELL_CMD(...)` go into linker
  sections, so there are no central lists to edit.
* **ELF apps are untrusted.** They run at EL0 and reach the kernel only through `services/elf/sys.c`. A public
  function that apps should have needs a wrapper in `lib/libcz` and a system call that checks every argument,
  the permission and the paths (docs/modules/elf.md, "Adding a call"). Add its misuse to
  `tests/integration/elf_attack.c`. Never pass a pointer from an app on without `uptr` / `copy_in`.
* **Settings.** Read with `cz_setting_get_int("module.key", default)` or
  `cz_setting_get("module.key", default)` for strings. Document new keys in the
  module doc and in `docs/USAGE.md`. Defaults that should be visible on the card go in
  `config/settings.ini`.
* **Host portability.** Code built by a host suite must stay portable: no inline asm or MMIO outside
  the hardware files.

## UI and apps

* **Screen.** 320x170 RGB565 with a status bar on top. The bottom line lists the keys of the current
  screen.
* **Apps.** An app is a `CZ_APP(id, ...)` with its own thread and event loop; see
  [docs/modules/gui.md](docs/modules/gui.md) and [docs/modules/apps.md](docs/modules/apps.md). Shared
  helpers (rows, toggles, busy boxes) are in `apps/about/appkit.h`.
* **Keys.** Esc goes back, Fn + Esc goes HOME, and in lists a letter jumps to the next entry.
* **Arrows without Fn.** F/Z/X/C arrive as UP/LEFT/DOWN/RIGHT while the foreground app does not read
  text.
  * An app that reads text all the time sets `CZ_APP_F_TEXT_INPUT`.
  * An app that reads text only on some screens wraps them in `bool was = cz_ui_set_text_input(true);`
    … `cz_ui_set_text_input(was);`, as `cz_ui_input` and the SSH session do.
  * Don't give F, Z, X or C a single-letter shortcut.
* **Anti-aliasing.** `cz_gfx_round_rect` and `cz_gfx_circle` are anti-aliased and blend with the pixels
  underneath. Clear the area before you redraw one, or the edges get darker every frame.
* **Screenshots for docs.** The integration tests take screenshots of every app (`-k ui`).
  `docs/images/` holds copies of them for the README.

## Docs

| Change | Update |
|---|---|
| anything a user notices (keys, apps, commands, settings) | `docs/USAGE.md`, and both READMEs if it changes the feature list or the key table |
| a module's behaviour, API or tests | `docs/modules/<module>.md` |
| work on the device | `docs/HW_BRINGUP.md` ("実機の記録") |
| a new dependency | `third_party/README.md` |

`README.md` (English, the default) and `README.ja.md` (Japanese) have the same content: always change
both. `docs/HW_BRINGUP.md` and `docs/BENCHMARK.md` are in Japanese and the other docs in English. Keep
each file in its own language.

**Parallel agents.** The project was first built by about 20 agents working in one tree at once.
[docs/AGENTS.md](docs/AGENTS.md) (path ownership, one build directory per agent, at most `-j4`) and
`docs/requests/` come from that phase. Follow `docs/AGENTS.md` whenever several agents work in the
tree at the same time.

## Handing over

This project only accepts pull requests that an LLM wrote (see the top of `README.md`). Hand-written
pull requests are not accepted. A hand-over message or a pull request description covers:

* what changed;
* which tests you ran, with their results;
* which screenshots you looked at;
* what is untested, hardware especially.

Leave scratch files in `build/` or your scratchpad, never in the source tree.
