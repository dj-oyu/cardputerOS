# CardputerOS architecture

CardputerOS is a bare-metal operating system for the M5Stack Cardputer Zero (Raspberry Pi CM0).
No Linux: the Raspberry Pi firmware loads `kernel8.img` and our kernel owns the machine.
Goals: instant boot, small, long battery life, WiFi + Bluetooth, SSH (server and client), music playback.

## Layers

```
 apps/        launcher, terminal, ssh client, music, files, settings, about          (UI apps, threads)
 userapps/    bambuddy, v3d_bench, shaderlab, ...: apps on the SD card, not in the kernel (services/appmod loads them)
 services/    shell, player (playback engine), power manager, sshd glue
 gui/         gfx (frame buffer, fonts) · ui (app framework, status bar, widgets) · term (VT100)
 net/         core (lwIP NO_SYS, sockets API, DHCP/DNS/SNTP) · ssh (SSH-2 client+server)
 fs/          FatFs + VFS (/sd) + settings store
 lib/         libc (string, stdio, math...) · crypto · codecs (wav/mp3/flac)
 drivers/     soc (mailbox, gpio, i2c, spi, dma, uart, rng) · display (ST7789V) · input (TCA8418)
              storage (SDHOST/SDHCI) · audio (I2S + ES8389) · wifi (CYW43436 SDIO) · bt (HCI H4)
              board (m5ioe1, RX8130, BQ27220, power-fail) · pv (paravirtual devices for the emulator)
 kernel/      arch (boot, vectors, MMU) · core (scheduler, IRQ, time, log) · mm (heap) · hal (backend dispatch)
```
Public APIs are in `include/cz/*.h` — that is the contract between modules.

## Execution model
* Core 0 runs the whole system. Cores 1-3 sleep (power); `cz_parallel_for()` (`cz/smp.h`) lends them to one
  computation at a time, whose items only read and write memory ([modules/kernel.md](modules/kernel.md), "Worker cores").
* **Cooperative threads** (`cz_thread_create`). A thread runs until it blocks or calls `cz_yield()`.
  No locks are needed between threads except across blocking calls (`cz_mutex_t`).
* IRQ handlers are short; they wake threads with `cz_waitq_wake_*` / `cz_sem_post`.
* **Privilege.** The kernel, drivers, built-in apps and Python run at EL1 and are trusted. ELF apps from the card run at
  EL0, each in an address space of its own, with system calls and permissions ([modules/elf.md](modules/elf.md)). They are
  the only code that is preempted.
* Kernel threads run on SP_EL0, exceptions on a dedicated SP_EL1 stack. FP/SIMD is enabled everywhere and
  fully saved on IRQ entry.
* **Tickless idle**: with nothing runnable the scheduler programs the ARM generic timer for the earliest
  sleeper and executes WFI. There is no periodic tick (except the 10 ms PV poll in the emulator).
* Software timers (`cz_timer_start`) run in the high-priority "timer" thread.
* Boot: `CZ_INIT(fn, level)` registers init functions (levels EARLY..APP) collected by the linker.
  `CZ_APP(...)` registers apps, `CZ_SHELL_CMD(...)` shell commands — no central lists to edit.

## User apps
`/sd/apps/<id>.app` files are position-independent images that `services/appmod` loads into the heap at
the first start and binds to the kernel's public API by symbol name. They run like built-in apps: same
address space, same `CZ_APP()` / `CZ_SHELL_CMD()` registration. See [modules/appmod.md](modules/appmod.md).

## Memory
Identity mapped, 2 MiB blocks (first 2 MiB with 4 KiB pages; page 0 unmapped to trap NULL). The kernel image
is mapped write-xor-execute, and nothing outside its code is executable. ELF apps live from 4 to 5 GiB in tables of their own.
Heap = end of image .. 0x1A000000 (cacheable). 16 MiB non-cacheable DMA pool at 0x1A000000.
16 MiB PV window at 0x1B000000 (emulator only). Peripherals as Device-nGnRnE.

## Platforms
`cz_platform()`:
* `CZ_PLATFORM_HW` — real device: hardware backends.
* `CZ_PLATFORM_EMU` — QEMU raspi3ap + emulator bridge: PV backends (display, keyboard, audio, net, wifi, bt, power).
* `CZ_PLATFORM_QEMU` — plain QEMU (no bridge): headless; serial console only.

Drivers register HAL backends (`cz_display_register_backend`, `cz_audio_register_backend`,
`cz_wifi_register_backend`, `cz_bt_register_transport`, `cz_netdev_register`, ...) depending on the
platform; everything above the HAL is identical on hardware and in the emulator.

## Power strategy (battery life)
* Only core 0 running unless a computation is shared; WFI whenever idle; no periodic tick.
* CPU clock scaled via the firmware mailbox (600 MHz idle / up to 1 GHz under load, policy in services/power).
* Display: dim after inactivity, then backlight off + ST7789 sleep-in; any key wakes.
* Codec + speaker amp powered down when no audio stream is open; I2S/DMA stopped.
* WiFi power-save mode (PM2) when associated; WiFi/BT radios off unless enabled.
* Unused blocks off (USB, HDMI) via mailbox; `config.txt` minimises GPU memory and clocks.
* Large DMA transfers for LCD/audio/SD so the CPU sleeps during I/O.

## Emulator
`emu/` contains the bridge for https://github.com/CardputerZero/emulator: a plugin library the emulator
loads (`cardputer-emu path/to/libczbridge.dylib`). It starts QEMU raspi3ap with the guest RAM in a shared
file and serves the PV devices: LCD frame buffer -> emulator skin, emulator keyboard -> PV input ring,
PCM ring -> host audio, Ethernet frames -> libslirp NAT (with host port forward 2222 -> guest 22 for sshd),
simulated WiFi access points and Bluetooth controller. `tools/emu/czrun.py` is the headless test runner.

## Build
`python3 tools/build.py [-B build/<dir>] [--strict]` builds every module (directories with `module.json`).
Failing modules are reported but do not block the link (their previous archive or nothing is used;
unresolved symbols resolve to 0 and fault loudly). See [AGENTS.md](../AGENTS.md) for the development workflow.
