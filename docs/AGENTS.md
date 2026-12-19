# Parallel development rules (several agents share this working tree)

These rules are for agents that work in the tree **at the same time**. The project was first built
this way, by about 20 agents. For everything else (build, tests, the real device, conventions) the
guide is [AGENTS.md](../AGENTS.md) at the repository root. Read it first. Where they differ, these
rules add to it for parallel work.

Read `docs/ARCHITECTURE.md`, `docs/HARDWARE.md` and the headers in `include/cz/` first.

## Ownership
* Every agent owns specific paths (listed in its task). **Only create/modify files in your owned paths.**
  Others are working in the same tree at the same time.
* `include/cz/<header>.h` files are contracts. You may make **additive** changes (new functions, new
  fields at the end, new enums) to headers of the module you own. Never change or remove existing
  signatures. If you need something from another module that does not exist yet: code against the
  header, and if the symbol is missing add nothing — the build links anyway (see below). If you need a
  new API in someone else's header, write the request in `docs/requests/<your-agent-name>.md`.
* New public headers: `include/cz/<yourmodule>_*.h` (prefix with your module name).
* Do not run `git` commands that change state (commit, checkout, reset, stash, clean). The lead commits.
* Do not delete or reformat other people's files. Do not touch `tools/build.py`, `kernel/arch/linker.ld`,
  `include/cz/pv.h` (ask via docs/requests/ if needed).

## Building
* **Always use your own build directory**: `python3 tools/build.py -B build/<agent-name> -j4`
  (never the default `build/default`, never `-j` > 4: 20 builds run concurrently).
* A module = a directory containing `module.json` (see `tools/build.py` docstring for keys:
  `cflags`, `include`, `exclude`, `sources`, `public_include`). Nested modules are allowed.
* A module that fails to compile is reported (`MODULE FAILED`) but the kernel still links without it.
  Symbols that nobody defines yet resolve to address 0 (`UNRESOLVED SYMBOLS` line) and fault if called
  (page 0 is unmapped → "CPU EXCEPTION ... FAR=0"). This lets everyone progress independently.
* Your module must compile with **zero errors** and ideally zero warnings with `-Wall -Wextra`.
* `--strict` = fail on any module failure or unresolved symbol (used for the final integration).
* The toolchain is `aarch64-elf-gcc` 16 (freestanding, `-nostdinc`). Our own libc headers live in
  `include/libc/` (string.h, stdio.h, stdlib.h, ctype.h, errno.h, time.h, limits.h, ... math.h is
  provided by the libc agent). No newlib, no POSIX threads, no BSD sockets.

## Testing (mandatory: test what you build)
* Headless emulator: `python3 tools/emu/czrun.py -k build/<agent>/kernel8.img --run '<script>'`
  (QEMU raspi3ap + paravirtual devices). Script commands: `wait <regex>`, `sleep <s>`, `type <text>`,
  `key UP`, `key C+ctrl`, `matrix <row> <col>`, `shot <file.png>` (LCD screenshot — look at it with your
  image-reading tool), `battery <pct>`, `power`. `--audio out.wav` records guest audio.
  `--sd image.img` attaches an SD card image. See `python3 tools/emu/czrun.py -h`.
* Kernel self test: `python3 tools/build.py -B build/<agent> -D CZ_SELFTEST` (kernel/core/selftest.c).
  You may add your own self tests guarded by `#ifdef CZ_SELFTEST_<MODULE>` and build with `-D`.
* Portable code (crypto, codecs, ssh protocol, terminal parser, keymaps, fs logic) should also have
  **host unit tests** under `tests/host/<module>/` built with the host `cc` (macOS clang). Provide a
  `tests/host/<module>/run.sh`. Keep the code compiling for both targets.
* Hardware-only code (ST7789, TCA8418, ES8389, CYW43, BT UART) cannot run in QEMU. Write it carefully from
  the datasheet / Linux reference drivers in `tools/cache/ref/`, make it compile, and gate it on
  `cz_platform() == CZ_PLATFORM_HW`. QEMU-emulated SoC blocks (mailbox, GPIO, SDHCI/SDHOST, DMA, timers,
  PL011, RNG, I2C controller) can and must be tested in QEMU.
* Write temporary scratch files to `build/<agent-name>/` (gitignored), not to the repo root.

## Coding conventions
* C11 (gnu11), 4-space indent, `cz_` prefix for public symbols, `static` for everything else.
* Errors: return `-CZ_E*` (include/cz/types.h). Log with `CZ_LOGI/W/E/D("tag", ...)`.
* Cooperative scheduling: never busy-wait for long; use `cz_sleep_ms`, wait queues, semaphores.
  Long computations must `cz_yield()` regularly (every ~5 ms of work).
* No floating point in IRQ handlers is required (FP state is saved, but keep handlers tiny).
* DMA buffers: `cz_dma_alloc()` (non-cacheable) or clean/invalidate caches (`include/cz/mem.h`).
  DMA engines use bus addresses: `CZ_PHYS_TO_BUS(ptr)`; peripherals `CZ_PERIPH_BUS(offset)`.
* Register things through the linker sections: `CZ_INIT(fn, level)`, `CZ_APP(...)`, `CZ_SHELL_CMD(...)`.
* Battery life is a primary goal: power down what you do not use, prefer interrupts/DMA over polling.
* Third-party code goes to `third_party/<name>/` with its LICENSE file; add a line to
  `third_party/README.md` (name, version, URL, license). Only permissive licenses (MIT/BSD/ISC/zlib/
  public domain/CC0). Give it a `module.json` (or compile it from your module via `sources`).

## Finishing
When done, write `docs/modules/<agent-name>.md`: what you built, APIs, how it was tested (commands),
what is hardware-only/untested, known limitations, TODOs. Keep it short and factual.

## Agents and owned paths

| Agent | Owns | Provides |
|---|---|---|
| kernel | `kernel/**`, `drivers/pv/**`, `include/cz/kernel.h`, `mem.h`, `hal.h`, `pv_guest.h` | scheduler, IRQ, time, heap, HAL dispatch, console RX/TX, panic screen, PV core |
| libc | `lib/libc/**`, `include/libc/**` | libc + libm, stdio FILE on VFS, time.h, optimised mem*/str* |
| soc | `drivers/soc/**`, `include/cz/soc.h` | mailbox, GPIO(+IRQ), I2C, SPI(+DMA), DMA, PL011 UART0, RNG, watchdog, clock manager |
| display | `drivers/display/**` | ST7789V driver, backlight, display power; PV display |
| input | `drivers/input/**`, `include/cz/keys.h` | TCA8418 driver, keymaps/layers, key repeat, LEDs; PV input |
| storage | `drivers/storage/**`, `fs/**`, `include/cz/vfs.h` | SD (SDHOST/SDHCI), block layer, FatFs, VFS, settings store (`cz_setting_*`) |
| audio | `drivers/audio/**`, `include/cz/audio_*.h` | I2S/PCM+DMA, ES8389, amp/headphones, PV audio |
| music | `lib/codecs/**`, `services/player/**`, `apps/music/**` | WAV/MP3/FLAC decoders, player service, Music app, `play` cmd |
| net | `net/core/**`, `include/cz/net.h`, `include/cz/net_*.h` | lwIP port, sockets API, DHCP/DNS/SNTP/ping, PV netdev, net cmds |
| wifi | `drivers/wifi/**`, `include/cz/wifi_*.h` | CYW43436 SDIO driver, PV wifi, WiFi manager, `wifi` cmd |
| bt | `drivers/bt/**`, `emu/sim/bt/**`, `include/cz/bt_*.h` | HCI H4 (UART/PV), HCI core, scan/pair, host-side BT controller simulator, `bt` cmd |
| crypto | `lib/crypto/**`, `include/cz/crypto.h` | SHA2, HMAC, X25519, Ed25519, ChaCha20-Poly1305, AES-CTR, CSPRNG, base64 |
| ssh | `net/ssh/**`, `include/cz/ssh.h` | SSH-2 server (sshd) + client, key files, `ssh`/`sshd` cmds |
| term | `gui/term/**`, `apps/terminal/**`, `apps/sshclient/**` | VT100 terminal widget, Terminal app, SSH client app |
| shell | `services/shell/**`, `include/cz/tty.h` | tty helpers, line editor, shell, system/file commands, serial console shell |
| gui | `gui/gfx/**`, `gui/ui/**`, `include/cz/gfx.h`, `include/cz/ui.h` | frame buffer gfx, fonts, UI manager, status bar, widgets, app switching |
| apps | `apps/launcher/**`, `apps/settings/**`, `apps/files/**`, `apps/about/**` | launcher, settings (display/WiFi/BT/sound/SSH/power), file manager |
| power | `drivers/board/**`, `services/power/**`, `include/cz/services.h` (power/board parts) | m5ioe1, RX8130, BQ27220, power-fail, PM governor, reboot/poweroff, PV battery |
| emu | `emu/**` (except `emu/sim/bt`), `tools/emu/**` | emulator plugin bridge, headless helper with libslirp NAT, WiFi sim, audio, emulator build |
| image | `tools/**` (except `tools/build.py`, `tools/emu`), `config/**`, `tests/integration/**`, `docs/*.md` (except AGENTS.md, ARCHITECTURE.md, HARDWARE.md), `README.md`, `Makefile` | SD image builder, firmware fetch, config.txt, integration tests, user docs, QA builds |
| python | `lib/python/**`, `apps/python/**`, `third_party/micropython/**` (vendored: only via `tools/micropython.py update`), `tools/micropython.py`, `tools/mpy_genhdr.py`, `tools/mpy_runtests.py`, `tests/integration/test_python.py` | Python 3 (MicroPython port): `python` cmd, REPL/raw REPL, VFS + os/time/sys port, upstream pin/update/test tooling |

Unit tests: `tests/host/<agent>/` belongs to that agent. `third_party/<lib>/` belongs to whoever adds it;
`third_party/README.md` is shared (append one line, don't rewrite).
