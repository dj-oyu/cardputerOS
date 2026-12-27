# update: fail-safe OS updates over USB (A/B slots + tryboot)

Owner: `services/update` (+ the **USB** launcher app `apps/usb`, PC tools `tools/mkupdate.py`,
`tools/usbupdate.py`, emulator firmware `tools/emu/czfw.py`).

A PC copies an update package (`.czu`) onto the SD card over USB (the card is exported as a
USB mass-storage drive, `include/cz/usb_msc.h`). CardputerOS writes the new kernel into its
**inactive slot**, restarts once into it with the Raspberry Pi firmware's one-shot **tryboot**
flag, and only makes it the default (**commit**) after it has run properly. Any crash, hang or
power loss during that trial boot brings the old version back by itself.

## User flow

1. On the PC: `make release` / `tools/mkimage.py --release` also writes
   `cardputeros-<ver>-update.czu` (or `python3 tools/mkupdate.py -k kernel8.img -o x.czu`).
2. Device: USB switch → **Slave**, right USB-C port → PC. Launcher → **USB** → *Connect to PC*
   (shell: `usb drive`). Music stops, settings are saved, `/sd` is unmounted (EBUSY retried for
   2 s; the error names the open files) and the card appears on the PC as `CARDPUTER`.
3. PC: copy the `.czu` to the drive and eject it — or `python3 tools/usbupdate.py x.czu`
   (finds the drive on macOS/Linux/Windows, verifies, copies via a hidden temp file, reads back,
   syncs, ejects).
4. Eject / cable out / *Stop* (Esc) ends the session: the card is mounted again (`fs_init`
   order sd0p1..sd0p3, sd0), settings re-read, packages scanned. The USB app asks
   *"Update CardputerOS 0.1 → 0.2?"* → progress (check / write / verify) → restart.
   A package found at boot (e.g. copied with a card reader) also opens this dialog.
5. The new version starts (trial). After `update.commit_s` seconds (default 10, 3..300) with
   the UI running it commits and notifies *"Updated to CardputerOS 0.2"*. If it fails, the old
   version comes back and notifies *"Update failed"*.

Shell: `update [status | check | apply [FILE] [--no-tryboot] | commit | rollback]`,
`usb [status | drive | stop | app]`. The USB app also shows running version/build/slot, the
last failed update, an *Install update* row and *Previous version* (rollback).

## Files on the card

| File | Written by | Purpose |
|---|---|---|
| `config.txt` | mkimage | firmware config; **no `kernel=`**, ends with `[all]` + `include os.txt` |
| `os.txt` | mkimage, updater | exactly 64 bytes: `kernel=kernel8.img` (slot A) or `kernel=kernel8b.img` (slot B) + padded comment; rewritten **in place** (one data sector, same size, read back) |
| `kernel8.img` / `kernel8b.img` | mkimage / updater | slot A / slot B |
| `tryboot.txt` | updater | read by the firmware **once** after a tryboot reboot: a self-contained copy of `config.txt` (comments, `kernel=` and `include os.txt` dropped) + `[all]` `kernel=<new slot>`; deleted on commit |
| `system/update/state.ini` | updater | `state=trial/committed/failed/rolledback`, `slot`, `build`, `version`, `prev_slot/prev_build/prev_version`, `tryboot`, `tries`, `time`, `package`, `reason` |
| `*.czu`, `update/*.czu` | PC | packages (dot files such as macOS `._x.czu` ignored); after a commit moved to `update/applied/` (only the newest kept) |

Why `tryboot.txt` is a full copy and not `include config.txt`: the Raspberry Pi docs state
"The bootcode.bin or EEPROM bootloaders do not support the include directive", and settings the
bootloader handles (`gpu_mem`, `uart_2ndstage`, `start_file`, ...) only take effect in the
top-level file. `config.txt` itself relies on the documented 64-bit default kernel
(`arm_64bit=1` → `kernel8.img`) when `os.txt` is missing, and `include os.txt` is its last line
inside `[all]` (CM0 sees `[cm0]`, `[pi02]`, `[pi0w]`, `[pi0]`, not `[pi3]`). Cards made before
A/B updates are migrated on the first install: `os.txt` (slot A) is written first, then
`[all]` + `include os.txt` is appended to `config.txt` (there the last `kernel=` wins).

## Oxide

`mkimage.py` installs slot A. `mkupdate.py` packages the compiler from
`gen/lib_tamago/probe.bin` beside the kernel's build outputs. For a detached
kernel pass `--probe PATH`. Format 2 appends the compiler after the kernel.
The kernel contains `CZTOOL2`, a NUL and the 32-byte SHA-256 digest of that
compiler. The updater checks the package before overwriting the inactive
slot, reads both files back, and checks the selected pair before commit
and rollback. Both QEMU and hardware use these paths on the card.

| Slot | Kernel | Compiler |
|---|---|---|
| A | `/kernel8.img` | `/oxide/probe-a.bin` |
| B | `/kernel8b.img` | `/oxide/probe-b.bin` |

The boot slot selects the compiler, including during tryboot while `os.txt`
still selects the previous slot. No compiler copy is needed on fallback.
Keep the old shared compiler in place for any legacy `CZTOOL1` kernel.

**First upgrade from a format-1-only updater.** Use a fresh card made by
the current `mkimage.py`, or first install and commit a non-Oxide build
with the new updater as a format-1 package. Then apply the paired package.
The bridge build occupies the rollback slot after this migration.

Run the end-to-end test from the repository root with the Oxide dependencies
and TamaGo toolchain installed. The scratch directory holds the card and logs.

```sh
python3 tools/build.py -B build/pair-a --oxide -D CZ_ZCODE -D CZ_CZGITFS -D CZ_ZCLAW -D CZ_IME_SKK
python3 tools/build.py -B build/pair-b --oxide -D CZ_ZCODE -D CZ_CZGITFS -D CZ_ZCLAW -D CZ_IME_SKK -D CZ_OXIDE_WORKERS -D CZ_TEST_PANIC_ON_BOOT
timeout -k 6s 380s python3 tests/integration/oxide_update.py build/pair-a build/pair-b build/pair-qa
```

## Package format (`.czu`, little endian)

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | magic `CZUPDATE` |
| 8 | 4 | format = 1 (kernel only) or 2 (kernel and compiler) |
| 12 | 4 | header size = 256 (≤ 4096, multiple of 16; the image starts here) |
| 16 | 4 | flags = 0 |
| 20 | 4 | image type = 1 (`kernel8.img`) |
| 24 | 8 | image size (64 KiB .. 32 MiB) |
| 32 | 32 | SHA-256 of the image |
| 64 | 32 | board `cardputer-zero` |
| 96 | 32 | version `0.2` |
| 128 | 24 | build id (16 hex) |
| 152 | 56 | `CardputerOS 0.2 (Dec 19 2026 12:00:00)` |
| 208 | 8 | creation time (unix) |
| 216 | 8 | compiler size (zero in format 1, 1 byte .. 64 MiB in format 2) |
| 224 | 32 | SHA-256 of bytes 0..223 (header checksum) |

The device checks: header checksum, board, type, sizes, file size = header + image + compiler, image
SHA-256 (streamed), exactly one `CZBUILDID=<16 hex>` marker equal to the header's build id, a
`CardputerOS x.y (...)` string, and an aarch64 `Image` header if present. Errors are reported in
plain words ("checksum mismatch (copy it again)", "package for another device", ...).

**No signature**, on purpose: whoever can copy a file onto the card over USB mass storage has raw
write access to the whole card (and could replace `kernel8.img` directly), so a signature would
protect nothing there. The checksums protect against bad copies.

**Build id**: `services/update/buildid.c` holds `CZBUILDID=0000000000000000`; `tools/build.py`
replaces the zeros with 8 random bytes (hex) in `kernel8.elf` and `kernel8.img` after every link
(printed in the `OK` line, saved to `kernel8.buildid`). `cz_build_id()` returns it. The updater
uses it to tell "the new kernel is running" from "the old kernel came back".

## Install, trial, commit

```
 old kernel (slot A)                firmware                    new kernel (slot B)
 ─────────────────────              ─────────                   ──────────────────
 verify package (SHA-256 stream)
 free space check
 write /sd/kernel8b.img, fsync,
 drop sector cache, read back+verify
 write tryboot.txt (kernel8b.img)
 state.ini: state=trial build=B
 sync; set tryboot flag ──────────▶ (mailbox 0x00038064 = 1;
 reboot (NOTIFY_REBOOT 0x00030048)   EMU: czpv reboot_flags)
                                    flag set → clear it,
                                    read tryboot.txt ─────────▶ boots kernel8b.img
                                                                 state=trial && build==mine
                                                                 → tries++, arm PM watchdog
                                                                   (15 s, HW), kick it
                                                                 healthy: uptime ≥ commit_s
                                                                   and UI foreground app
                                                                 → os.txt := B (in place)
                                                                   delete tryboot.txt
                                                                   move package to applied/
                                                                   state=committed, stop wdog
                                                                   notify "Updated to ..."
 ── failure: crash / hang / power cut in the trial ──
                                    watchdog reset or power
                                    cycle: flag already
                                    cleared → config.txt
 boots kernel8.img (os.txt = A) ◀── + os.txt
 state=trial && build!=mine
 → state=failed, reason, notify
   "Update failed"; the failed build
   is not offered again
```

`update rollback`: in a committed system, switches `os.txt` to the other slot if it holds a
valid CardputerOS kernel with another build id (state `rolledback`) and reboots.
`update apply --no-tryboot` (only for firmware without tryboot): switches `os.txt` at once; the
new kernel gives up and reverts `os.txt` itself after 3 boots that did not commit.

### Failure cases

| Case | Result |
|---|---|
| bad / truncated / foreign package | refused before anything is written |
| card full | refused (needs the image size + 128 KiB free, counting the old slot B file) |
| write or read-back mismatch | refused; slot B may be garbage but `os.txt` still points to A |
| power cut before the reboot | state=trial but A boots → *failed: did not start*, harmless |
| new kernel panics in the trial | HW: watchdog (15 s, kicked only by the update thread) → reset → A; EMU: czfw resets after the panic |
| new kernel hangs after the update module started | watchdog → A |
| new kernel hangs **before** the watchdog is armed (before `CZ_INIT_FS`) | stays hung until the user power-cycles (hold power / unplug); then A boots (flag was one-shot) and reports the failure |
| firmware ignores tryboot, or the new kernel dies before `CZ_INIT_FS` | config.txt → A → *failed: the new kernel did not start (early crash or no tryboot)* |
| power cut during the commit | `os.txt` is rewritten in place (one sector); before → A boots and marks failed; after → B |
| same build already running / trial running | refused |

## Emulator: boot firmware emulation (`czrun --fw`)

QEMU boots one `-kernel` directly. `czrun --fw --sd card.img` (or `czfw.attach(emu)` in tests)
emulates the firmware at every (re)boot: QEMU runs with `-no-reboot`; when the guest resets,
`czfw` reads and clears `czpv_header.reboot_flags` (`CZPV_REBOOT_F_TRYBOOT`), picks
`tryboot.txt` or `config.txt`, interprets `[all]`, `[none]`, `[tryboot]`, model filters (CM0),
`include` and `kernel=`, extracts the kernel with mtools and restarts QEMU (serial log, script,
PV RAM stay). It advertises `CZPV_F_FIRMWARE` (bit 9) so the kernel knows tryboot works.
Because QEMU's PM watchdog resets at once (no countdown), the kernel never arms it in the
emulator; instead czfw treats a panic (guest_state PANIC for 1–1.5 s) or a stalled PV heartbeat
(`--fw-wdog`, 15 s) during a tryboot boot as the watchdog reset, and tags those panic lines
`trial-boot crash` so scripts don't abort. `--fw-no-tryboot` emulates firmware without tryboot.
Lines `[czfw] boot N: config.txt + os.txt -> kernel8b.img` are part of the log (`waitnew` works
across restarts). Without `--fw` nothing changes (tryboot reported unavailable). The CardputerZero GUI
emulator has the same firmware emulation (`emu/run.sh --fw`, it runs `czfw.py select` before every
QEMU launch) and a USB port that `tools/emu/usbhost.py --shm auto` / `tools/usbupdate.py --emu`
drive as the PC: see docs/modules/emu.md.

## Tests

* `tests/host/update/run.sh`: `upd_core.c` on the host (package good/truncated/bad hash/wrong
  board/bad headers, marker split across chunks, state file, boot decisions, os.txt size and
  parsing, tryboot.txt, rollback eligibility, package choice) + Python: mkupdate ↔ C parser,
  `mkimage.os_txt()` = kernel bytes, `usbupdate.py` on a fake volume (never ejects), czfw's
  config interpreter.
* `tests/integration/test_update.py` (area `update`, kernel B = `<artifacts>/update-kernel-b` built with
  `-D CZ_TEST_PANIC_ON_BOOT`): commit (+ reboot stays on B), rollback, crash in the trial →
  back on A and `failed`, firmware ignoring tryboot, the USB app, and the real USB path
  (`czrun usb connect/copy/eject`, skipped until czrun has those verbs).

## Hardware bring-up checklist

1. `update status` → `tryboot: available` (mailbox `GET_REBOOT_FLAGS` 0x00030064 answers).
   If not: install still works with `--no-tryboot` (less safe).
2. Firmware honours `include os.txt`: edit `os.txt` on a PC to `kernel=kernel8b.img` with a
   different build in slot B → `update status` shows slot B. Check `start_x.elf` really reads
   `os.txt` (UART with `uart_2ndstage=1` shows the config files it loads).
3. Tryboot: `update apply x.czu` → after the reboot `update status` says `TRIAL`, then
   `committed`. Power-cycle **during** the trial (before commit) → old version, `failed`.
4. Watchdog: package built with `-D CZ_TEST_PANIC_ON_BOOT` + `/sd/system/update/test-panic`
   → panic screen, ~15 s later the old version boots and reports the failure.
5. `NOTIFY_REBOOT` + reboot path: the flag must survive our PM reset (Linux sends
   `SET_REBOOT_FLAGS` then `NOTIFY_REBOOT` before resetting; we do the same).
6. USB: Slave switch + right USB-C → `usb drive` → macOS/Windows/Linux mount `CARDPUTER`,
   copy, eject → card remounted, update offered. Cable pulled without eject → remount still OK.
7. Power cut while writing slot B (pull the battery during "Writing") → A still boots.
8. Old card without `include os.txt` → first install appends it (check `config.txt`).

## Open points / hardware-only risks

* Not verified on hardware: tryboot via `start_x.elf` (the strings `tryboot`, `tryboot.txt`,
  `include` exist in it), `include` handling in the firmware, mailbox reboot-flag tags,
  the flag surviving our PM reset, FAT corruption on power loss, real USB MSC throughput.
* A trial kernel that hangs before `CZ_INIT_FS` is only recovered by a manual power cycle.
* PC-side recovery is always possible: edit `os.txt` (`kernel=kernel8.img`), or rename files.
