# Building CardputerOS

## Requirements

| tool | why | macOS (Homebrew) | Debian/Ubuntu |
|---|---|---|---|
| `aarch64-elf-gcc` (GCC ≥ 13, freestanding) | compiler | `brew install aarch64-elf-gcc` | `apt install gcc-aarch64-linux-gnu` and run with `CROSS=aarch64-linux-gnu-` |
| Python ≥ 3.9 | build driver, image tools, tests (stdlib only) | preinstalled / `brew install python` | `apt install python3` |
| QEMU ≥ 8 (`qemu-system-aarch64`, machine `raspi3ap`) | headless runs and tests | `brew install qemu` | `apt install qemu-system-arm` |
| mtools (`mformat mcopy mmd mdir mtype`) | FAT32 SD images without root | `brew install mtools` | `apt install mtools` |
| ffmpeg **or** flac + lame (optional) | FLAC/MP3 sample tracks | `brew install ffmpeg` or `brew install flac lame` | `apt install ffmpeg` |
| OpenSSH client (optional) | SSH integration test | preinstalled | `apt install openssh-client` |

Firmware blobs (Raspberry Pi boot firmware, WiFi/Bluetooth firmware) are **downloaded**, not stored
in the repository: `python3 tools/fetch_firmware.py` (needs internet once; cached in `tools/cache/`).

## Build the kernel

```sh
python3 tools/build.py                 # -> build/default/kernel8.img   (same as `make`)
python3 tools/build.py -B build/me -j4 # private build directory
python3 tools/build.py --strict        # fail on any module error or unresolved symbol (release builds)
python3 tools/build.py --list          # list modules
python3 tools/build.py -D CZ_SELFTEST  # kernel self test build
```

`tools/build.py` compiles every directory that contains a `module.json`. A module that fails to compile
is reported (`MODULE FAILED`) but does not stop the link; symbols nobody defines resolve to address 0 and
fault loudly if called (`UNRESOLVED SYMBOLS` line). `--strict` turns both into errors.
The build directory remembers its `-D` flags: building the same directory with different `-D` flags
rebuilds everything automatically (no `make clean` needed), but it is faster to keep one directory per
flag set (`make selftest` uses `<BUILD>-selftest`).

## User apps

`tools/build.py` also builds the apps in `userapps/` into `build/<dir>/apps/*.app` (`--no-apps` skips
them, and so does `--skip`, whose kernel lacks API they need). They are not in the kernel but on the SD card. `python3 tools/buildapp.py -B build/<dir> DIR` builds
a single one: see [modules/appmod.md](modules/appmod.md).

## SD card images

```sh
make image            # kernel + a fresh build/default/sd.img (256 MiB, FAT32) for QEMU / the emulator
make release          # build/release/: sdcard/ folder, cardputeros-<ver>-<date>-sdcard.zip,
                      #                 cardputeros-<ver>-<date>-sd.img, SHA256SUMS
python3 tools/mkimage.py --emu -B build/me --set wifi.enabled=1 --authorized-keys ~/.ssh/id_ed25519.pub
python3 tools/mkimage.py --release -B build/me --size 512M
```

`make run`, `make console` and `make emu` create `sd.img` when it is missing and otherwise only
replace its `kernel8.img` and the built user apps (`mkimage.py --emu --keep`), so files and settings you changed on the
emulated card survive rebuilds. `make image` always writes a fresh card.

Card contents and layout: see [docs/modules/image.md](modules/image.md). Firmware settings:
[config/config.txt](../config/config.txt) (every line is commented). Default settings:
[config/settings.ini](../config/settings.ini).

## Run

```sh
make run                                   # boot headless with build/default/sd.img (serial log on stdout)
make console                               # plain QEMU, interactive serial console (Ctrl-A X to quit)
python3 tools/emu/czrun.py -k build/default/kernel8.img --sd build/default/sd.img \
    --run "wait boot complete; sleep 1; shot /tmp/screen.png"     # scripted run + LCD screenshot
make emu                                   # CardputerZero emulator with the device skin (emu/)
```

## Tests

```sh
make test             # integration suite (QEMU): boot, shell, SD, settings, UI screenshots, audio, power, network
make test-quick       # same without the slow tests (self test build, networking)
make hosttest         # host unit tests of the portable modules (tests/host/*/run.sh)
make selftest         # kernel self test in QEMU
python3 tests/integration/run_all.py -k ui,audio -v     # a subset, verbose
python3 tools/qa.py   # full QA round; regenerates docs/STATUS.md
```

Test artifacts (screenshots of the launcher and every app, captured audio, guest logs,
`results.md`) are written to `build/test-artifacts/`.

## Clean

```sh
make clean            # removes build/ (the firmware cache in tools/cache/ is kept)
```
