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

Firmware blobs (Raspberry Pi boot firmware, WiFi/Bluetooth firmware) and the weights of the Japanese reading model are **downloaded**, not stored
in the repository: `python3 tools/fetch_firmware.py` (needs internet once; cached in `tools/cache/`).
The weights go onto the cards you build, not into the published ones; use `mkimage.py --no-models` for a card you pass on.

On Linux the Arm GNU Toolchain for bare-metal AArch64 also works, as in CI (below): unpack
`arm-gnu-toolchain-<ver>-x86_64-aarch64-none-elf.tar.xz` from developer.arm.com, put its `bin/` on
`PATH` and build with `CROSS=aarch64-none-elf-`.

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

A module with `"elfapp": true` in its `module.json` is not part of the kernel: it becomes an app for
the SD card, `build/<v>/elfapps/<dir>.elf` (`sdk/examples/hello`), and `tools/mkimage.py` copies it to
`/apps`.

A module with `"userlib": "NAME"` (`lib/libcz`) becomes the library that such apps run with. Its own sources
and those of the modules in `"uses"` are compiled a second time with `-fPIC -DCZ_USER_LIB` (`build/<v>/uobj/`),
only what is needed is linked into `build/<v>/libcz.so` (symbols: `libcz.debug.so`), and that file is embedded
in the kernel image. Its symbols are what apps may use (`build/<v>/exports.txt`).

## SDK for apps

```sh
make sdk              # kernel + build/default/sdk/: cardputeros-<ver>-<date>-sdk/ and its .zip
python3 tools/mksdk.py -B build/me -o somewhere/
```

The SDK builds apps for the SD card without this tree: the kernel's headers and the list of libcz's symbols, make
rules (`make`, `make run` onto the device), a template (`tools/czapp.py new NAME`) and the example.
Its README is [sdk/README.md](../sdk/README.md); how the apps are loaded is in
[docs/modules/elf.md](modules/elf.md). Inside the tree, `python3 tools/mkelfapp.py -o app.elf app.c`
builds an app without an SDK.

Apps in the tree are modules with `"elfapp": true` in their `module.json` (`sdk/examples/hello`, `apps/bambuddy`,
`apps/chimera`, `apps/v3dbench`): `tools/build.py` puts them into `build/<dir>/elfapps/`, `mkimage.py` onto the card.

## SD card images

```sh
make image            # kernel + a fresh build/default/sd.img (256 MiB, FAT32) for QEMU / the emulator
make release          # build/release/: sdcard/ folder, cardputeros-<ver>-<date>-sdcard.zip,
                      #                 cardputeros-<ver>-<date>-sd.img, SHA256SUMS
python3 tools/mkimage.py --emu -B build/me --set wifi.enabled=1 --authorized-keys ~/.ssh/id_ed25519.pub
python3 tools/mkimage.py --release -B build/me --size 512M
```

`make run`, `make console` and `make emu` create `sd.img` when it is missing and otherwise only
replace its `kernel8.img` and the ELF apps (`mkimage.py --emu --keep`), so files and settings you changed on the
emulated card survive rebuilds. `make image` always writes a fresh card.

### Japanese font

The three DejaVu fonts (Latin letters on the HDMI desktop) are downloaded and put on every card. A Japanese font is
not: without one, Japanese is drawn with the kernel's bitmap font. Download a `.ttf` or `.otf` yourself, for example
[BIZ UDGothic](https://fonts.google.com/specimen/BIZ+UDGothic) (SIL Open Font License), and either copy it to
`system/fonts/` on a finished card (`/sd/system/fonts/` on the device), or put it into the image:

```sh
python3 tools/mkimage.py --release -B build/default --extra BIZUDGothic-Regular.ttf=/system/fonts/BIZUDGothic-Regular.ttf
```

`--emu` takes the same option. `make image` and `make release` write fresh cards without it. Open the Web app again after
copying a font; the HDMI desktop uses it after `font reload` or a restart. With several such fonts, the setting `font.cjk` names the one to use (docs/USAGE.md).

### SKK dictionary

Japanese input (`-D CZ_IME_SKK`, see [USAGE.md](USAGE.md#shared-skk-input)) types kana without a dictionary but cannot
convert them: Space shows `No zcode.skk`. The cards are made without one, also those of the releases. Make it with

```sh
python3 apps/zcode/skk_pack.py build/skk/zcode.skk
```

This downloads the source archive of Debian's skkdic (pinned, SHA-256 checked) and packs its `SKK-JISYO.L` into a file
of 4.5 MB. The dictionary is under the GPL, so it is not part of this repository. Copy the file to the card as
`/sd/zcode.skk` (`python3 tools/czterm.py put build/skk/zcode.skk /sd/zcode.skk` over USB), or put it into the image:

```sh
python3 tools/mkimage.py --release -B build/default --extra build/skk/zcode.skk=/zcode.skk
```

It is used from the next conversion on. How to pack another dictionary: [modules/apps.md](modules/apps.md#shared-skk-input-optional-qemu).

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
make hosttest         # host unit tests of the portable modules (tests/host/*/run.sh), several at once
make selftest         # kernel self test in QEMU
python3 tests/integration/run_all.py -k ui,audio -v     # a subset, verbose
python3 tests/integration/run_all.py -j1     # one test at a time (default: up to 8 at once)
python3 tools/qa.py   # full QA round; regenerates docs/STATUS.md
```

Test artifacts (screenshots of the launcher and every app, captured audio, guest logs,
`results.md`) are written to `build/test-artifacts/`.

## Continuous integration

`.github/workflows/build.yml` runs on every push to `main`, every pull request and on demand
(Actions > build > Run workflow), on `ubuntu-24.04`:

1. the Arm GNU Toolchain `aarch64-none-elf`, pinned by version and SHA-256 (`ARM_GNU`,
   `ARM_GNU_SHA256` at the top of the workflow; the download is cached), mtools, flac and lame;
2. `tools/fetch_firmware.py` (cached by the hash of the script);
3. `tools/build.py --strict`; the job also fails on any `warning:` in the build output;
4. `tools/mkimage.py --release`, then the image is compressed with xz;
5. `tools/mksdk.py`, then `examples/hello` (compared with the kernel build's) and a new `czapp.py new`
   project are built with the unpacked SDK, as an app's author would;
6. `.github/workflows/ci.yml` with that kernel: the host unit tests on four machines (`tests/host/run_all.py --shard I/4`), and
   on a fifth a boot in QEMU and the kernel self test (a build of its own), whose log is replayed on the Lean models.

At the same time as the build, because it needs no kernel, `.github/workflows/formal.yml` checks the Lean proofs and the models
of `formal/` (`formal/run.sh`, all parts at once) and runs the host tests that replay `side.c` and `runq.h` on the proofs. Lean is
pinned like the toolchain (`.github/actions/lean/action.yml`; the version also in `formal/side/check.sh`). The checked proofs
are cached between runs: only those that changed, or rest on one that did, are proved again. A release waits for all this.

The artifact `cardputeros-<date>-<commit>` holds `cardputeros-<ver>-<date>-sdcard.zip`,
`cardputeros-<ver>-<date>-sd.img.xz`, `cardputeros-<ver>-update.czu`,
`cardputeros-<ver>-<date>-sdk.zip`, `kernel8.img`, `kernel8.elf` and `SHA256SUMS`. A pushed tag `v*` (e.g. `git tag v0.2 && git push origin v0.2`)
also makes a GitHub release with these files and generated notes.

To move to a newer toolchain, change `ARM_GNU` and `ARM_GNU_SHA256` (the `.sha256asc` file next to
the tarball on developer.arm.com) and check that the build still has no warnings. Of the
integration tests (`run_all.py`) CI runs `boot.selftest` only: the others stay local (see Tests).

## Clean

```sh
make clean            # removes build/ (the firmware cache in tools/cache/ is kept)
```
