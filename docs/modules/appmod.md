# appmod: user apps on the SD card

Paths: `services/appmod/`, `include/cz/appmod.h`, `tools/appsdk.py`, `tools/buildapp.py`,
`tools/app.ld`, `userapps/`, `examples/hello/`.

The kernel image holds the **system apps** (launcher, settings, files, music, terminal, python, ssh,
usb, about: `apps/`). Everything else is a **user app**: one file, `/sd/apps/<id>.app`, installed and
replaced without touching the kernel. Both kinds use the same API and look the same in the launcher.

## Write one

Copy [examples/hello](../../examples/hello): a directory with `.c` files and an `app.json`. The code is
that of a built-in app: one `CZ_APP(id, ...)` and up to 8 `CZ_SHELL_CMD(...)`.

```sh
python3 tools/build.py -B build/me --strict                # the kernel, and every app in userapps/
python3 tools/buildapp.py -B build/me ~/src/myapp          # one app, anywhere -> build/me/apps/<id>.app
python3 tools/czterm.py install build/me/apps/myapp.app    # over USB, while the device runs
```

`app.json` (all optional): `version` (shown by `app list`), `sources` (more files, e.g. a vendored
library), `include`, `cflags` (C and C++), `cxxflags` (C++ only). Paths are relative to the app's directory.

Other ways to install: copy the file into `/apps` on the card (USB drive, card reader; the launcher
looks every time it opens), or `app install FILE` in the shell. `mkimage.py` puts `build/<dir>/apps/*.app`
on the cards it makes.

**What an app can call**: every function and `extern` variable that the public headers listed in
`API_HEADERS` (`tools/appsdk.py`) and `include/libc` declare. `tools/buildapp.py --list` prints them,
and the build fails if the app needs anything else. To add an API, declare it in one of those headers.

**C++** (`.cpp`, C++17) builds with the flags and the small `include/cpp` headers of the kernel's C++
modules: no exceptions, RTTI or libstdc++. The kernel headers and `CZ_APP()` are C, so keep those in a
`.c` file and call the C++ code through an `extern "C"` header, as `userapps/shaderlab` does.

**What does not work**: C++ globals that need a constructor and `new` / `delete` (use placement new in
`cz_malloc()` memory), `CZ_INIT()`, more than one `CZ_APP()` per app. The build stops on each of them.

**Rules**
* A user app runs in the kernel's address space with all rights, like a built-in one: a bad pointer
  panics the OS. The crash report names the app and the offset (`PC is in user app hello at offset
  0x250`); look it up with `tools/symbolize.py build/<dir>/apps/hello.elf 0x250`. Install only apps you
  trust: packages have a checksum, not a signature.
* An app stays in RAM once it was started, so its static variables keep their values until the next boot
  or until another version is installed. Its shell commands see the same variables.
* The file is needed only for the first start. A replaced or removed app that is still running goes on
  running from RAM; the RAM of old versions is free again after a reboot.

## Shell

`app list` (user apps show `(SD card, <version>)`), `app install FILE`, `app remove ID`, `app info ID`
(version, file, memory, load address), `app rescan`.

## How it works

`tools/build.py` compiles one file that includes the public headers with `-aux-info`, which lists the
declared functions, keeps those the kernel's archives define, and links a table of (FNV-1a 64 hash of
the name, address), sorted by hash. The table also keeps API functions in the kernel that no
built-in app calls.

`tools/appsdk.py` compiles an app with `-fPIC`, links it as a shared object at address 0
(`tools/app.ld`) and packs it (`services/appmod/czapp.h` describes the format): header, icon, command
names, needed symbols, relocations, image. The loader allocates the memory (page-aligned: ADRP), copies
the image, patches the pointers and cleans the caches (`cz_icache_sync`). There is no ELF parser in the
kernel.

A scan reads only headers, icons and command names. The checksum and every table are checked when the
app is loaded or installed, before anything is written to the image. `app install` checks the package completely, writes
`<id>.new` and renames it, so a failed install leaves the old version in place.

A user app cannot replace a built-in app with the same id: the file is ignored, with a line in `dmesg`.

## Compatibility

Symbols are bound by name, so a user app keeps working across kernel updates as long as the functions
it uses exist and mean the same. If one is missing, the app does not start and says which.

`CZ_APP_ABI` (`include/cz/appmod.h`) covers what names cannot: signatures, constants and struct
layouts. Raise it when one of them changes incompatibly; apps built for another number are refused until
they are rebuilt. `services/appmod/abi.c` stops the build when the size of a struct that apps allocate
changes. Growing such a struct *at the end* is a breaking change too: the kernel would write past the
app's copy. (2: the drawing contexts, HiDPI and external keyboards changed several of them.)

## Tests

* `sh tests/host/appmod/run.sh`: checking and linking packages, damaged ones included (ASan/UBSan).
* `run_all.py -k userapps`: the shipped apps start from the card; install, replace, remove, refused
  packages, a loader probe (timer, worker cores, pointers in data), the crash report.

* `run_all.py -k tour`: `userapps/tour`, its sketches and its Python page. With ZClaw: `zclaw_tour.py -B build/zclaw`.
* `run_all.py -k shaderlab`: an app with C++ code, on one core and on all.

* Real device (run 34 in `docs/HW_BRINGUP.md`): `czterm.py install` of bambuddy, v3dbench and hello,
  first start, shell commands, `tests/device/v3d.czb`, remove. Not run there yet: replacing an app
  that is running, the crash report, an app that needs a newer kernel.
