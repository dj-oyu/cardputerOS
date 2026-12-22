# CardputerOS SDK

Apps for CardputerOS that live on the SD card: ELF files in `/sd/apps` that the launcher lists next
to the built-in apps and loads when they start. They are written in C against the kernel's own API,
the same one the built-in apps use. The SDK holds everything needed to build them: the kernel's
headers, the list of what it exports, make rules, a template, an example and a tool that copies an
app to the device.

Each build of CardputerOS has its own SDK: `cardputeros-<version>-<date>-sdk.zip` next to the SD card
image of a release or a CI run, or `make sdk` in the source tree. `sdk.json` names the kernel build it
belongs to.

## What you need

* **An AArch64 bare-metal GCC.** macOS: `brew install aarch64-elf-gcc`. Linux, macOS or Windows (WSL):
  the [Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads) for
  `aarch64-none-elf`, with its `bin/` on `PATH`. The make rules find either one; another prefix goes
  in `CROSS=`.
* **make** and **Python 3** (the `czapp.py` tool: new projects, copying apps to the device).
* A device running the CardputerOS build of this SDK (see "Versions" below).

## A first app

```sh
python3 cardputeros-sdk/tools/czapp.py new snake       # ./snake/: snake.c, Makefile, .gitignore
cd snake
make                                                    # snake.elf
make run                                                # onto the device and start it
```

`czapp.py new ID [DIR]` copies `template/` and fills in the id, the title (`--title`) and the tile's
letter (`--glyph`). The id is 1 to 23 characters of `a-z 0-9 . _ -`; it is also the app's file name and
what `app ID` starts on the device. `examples/hello/` is a fuller app: keys, the mouse, a tick, a
dialog and a launcher icon.

## Copying it to the device

`make install` copies `NAME.elf` to `/sd/apps`. `make run` copies it and starts it; a copy that is
still running is quit first, so the new build starts. Both go over

* **the USB console** (the default): the USB switch on **Slave**, the right USB-C port to the computer,
  and `usb console on` once on the device (or `usb.console=1` in `/sd/system/settings.ini`). The port
  is found by its USB ID; `python3 tools/czterm.py ports` lists it.
* **SSH**: `make run DEVICE=cardputer@<address>` with WiFi connected and the SSH server on (`sshd start`,
  or `ssh.enabled=1` in the settings). ssh asks for the password (`ssh.password`), or put your public
  key in `/sd/system/ssh/authorized_keys`. More options: `SSH_OPTS="-p 2222 -i ~/.ssh/key"`.

Or copy the file into `/apps` on the card some other way: a card reader, the device's USB drive mode.
The launcher picks up new and changed apps whenever it shows; `elf scan` on the device does it at once.

## Writing an app

```c
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/elfapp.h>
#include "appkit.h"

static void my_main(void *arg)
{
    cz_gfx_clear(cz_theme()->bg);
    cz_gfx_text_center(60, "Hi", &cz_font_8x16, cz_theme()->fg, cz_theme()->bg);
    ak_draw_footer("Esc back");
    cz_gfx_present();
    cz_ui_event_t ev;
    for (;;) {
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT || (ak_key_down(&ev) && ak_key_is_back(&ev.key)))
            return;
    }
}

CZ_ELF_APP("myapp", .title = "My App", .glyph = 'M', .color = CZ_RGB(40, 160, 255), .main = my_main);
```

`main()` runs on the app's own thread. It draws with `include/cz/gfx.h` and waits in
`cz_ui_get_event()` (`include/cz/ui.h`), which sleeps until there is a key, a pointer event, a tick
(`cz_ui_set_tick`), a redraw or the request to quit. `include/appkit.h` draws like the built-in apps:
footers with the keys of the screen, lists, toggles, dialogs, busy boxes. The screen is 320x170
RGB565 with the status bar on top (`CZ_UI_APP_Y`); on the HDMI desktop the app runs in a window of the
same size. The headers' comments are the API's documentation.

| Field of `CZ_ELF_APP(id, ...)` | |
|---|---|
| `id` | 1 to 23 characters `a-z 0-9 . _ -`; must not be taken by another app (built-in or ELF) |
| `.title` | up to 31 bytes, the launcher's label (default: the id) |
| `.glyph`, `.color` | the tile's letter and colour (`CZ_RGB(r, g, b)`); the glyph defaults to the id's first letter, the colour to one made from the id |
| `.flags` | `CZ_APP_F_*` (`CZ_APP_F_TEXT_INPUT` for an app that reads text all the time, `CZ_APP_F_FULLSCREEN`, …) |
| `.order` | the launcher's position (built-in apps go up to 90; the default, 100, puts it after them) |
| `.main` | `void main(void *arg)` |
| `CZ_ELF_APP_ICON = { … };` | optional: a 32x32 RGB565 icon, 0xF81F transparent (white on the tile colour looks like the built-in icons; see hello.c) |

Keys: Esc goes back (`ak_key_is_back`), Fn + Esc goes HOME (the app gets `CZ_UI_EV_QUIT`). F, Z, X and
C arrive as the arrow keys unless the app reads text (`CZ_APP_F_TEXT_INPUT`, or
`cz_ui_set_text_input(true)` around a screen that does), so do not give them single-letter shortcuts.

### What an app can use

Every global function and variable of the kernel named `cz_*` or `ak_*`, and the whole C library
(`include/libc`: `snprintf`, `strlen`, `malloc`, `sinf`, …): about 1350 symbols, listed in
`lib/exports.txt` (`elf exports TEXT` on the device shows those containing TEXT). Nothing else: no
`static` functions, no driver internals, no POSIX threads or sockets beyond `include/cz/net.h`.
`make` refuses an app that uses anything else ("uses symbols the kernel does not export"). A weak
reference (`__attribute__((weak))`) to a missing symbol is allowed and becomes NULL.

### Rules

* **Fresh every start.** The file is loaded anew each time it starts, so globals start at their
  initial values. Nothing of the app stays in memory after `main()` returns.
* **Stop what you start.** Before `main()` returns, stop every timer, thread and callback the app gave
  the kernel (`cz_timer_*`, `cz_thread_create`, …; a `cz_ui_set_tick` is stopped by the UI). Their code
  is unloaded with the app, and one that runs later crashes the system.
* **Pointers.** The UI copies titles, toasts and window titles. Do not hand the kernel any other pointer
  into the app's memory that it keeps after `main()` returns.
* **Cooperative threads.** The app runs until it waits (`cz_ui_get_event`, `cz_sleep_ms`, a semaphore…).
  A long computation calls `cz_yield()` about every 5 ms. Without it the rest of the system stands still
  for 100 ms; then the app is stopped now and then, at the lowest priority, to let the others run.
  Threads of the app that share data over such a computation need a `cz_mutex_t`. An app that also
  ignores QUIT is ended.
* **Battery.** No busy loops and no polling: wait for events (`cz_ui_get_event(&ev, -1)`), and use a
  tick only while something moves.
* **No registration sections.** `CZ_APP`, `CZ_SHELL_CMD` and `CZ_INIT` do not work in an app. Constructors
  and destructors (`__attribute__((constructor))`) do, around `main()`.
* **C.** C++ is untested (there is no C++ runtime in the kernel).
* **Trust.** An app runs with the kernel's full rights; there is no memory protection between apps. A
  crash in the app's own code ends only the app, but what it overwrote before that stays overwritten.

## The project's Makefile

```make
APP    = snake
CZ_SDK ?= /path/to/cardputeros-sdk
include $(CZ_SDK)/mk/app.mk
```

| | |
|---|---|
| `make` | `APP.elf` (stripped: the file for the card), `APP.debug.elf` (with symbols), `compile_flags.txt` |
| `make install`, `make run` | to the device (above); `DEVICE=user@host` for SSH, `SSH_OPTS=` |
| `make clean` | removes `build/` and the two ELF files |
| `SRCS = a.c b.c lib/x.S` | the sources (default: every `.c` and `.S` in the directory) |
| `CFLAGS`, `ASFLAGS`, `CPPFLAGS`, `LDFLAGS`, `LDLIBS` | added after the SDK's own flags (`mk/config.mk`) |
| `CROSS=aarch64-none-elf-` | the toolchain's prefix, when it is not found by itself |
| `V=1` | show the commands |

The compiler flags are the kernel's (`-O2 -g -std=gnu11 -ffreestanding -Wall -Wextra`, Cortex-A53, plus
`-fPIC -fvisibility=hidden`); the link is `-shared -nostdlib` with `libgcc`. Objects go into `build/`
and are rebuilt when a header, the Makefile or the SDK changes.

**Editors.** `compile_flags.txt` tells clangd (VS Code with the clangd extension, Neovim, Emacs, Zed…)
where the headers are, so completion and errors work in the editor too.

## When something goes wrong

* `elf` on the device lists the apps of `/sd/apps`, the files it refused and why, and the last start
  error. `elf info /sd/apps/NAME.elf` tries to load the file without running it.
* A start that fails shows a toast ("Snake needs cz_foo") and the launcher stays.
* `dmesg` shows the kernel log, with `elf: NAME loaded at 0x…` and `elf: NAME unloaded`.
* **A crash** in the app's code ends the app with a toast ("Snake: crashed"). A crash deeper in the kernel, in a
  timer callback or with a damaged stack stops the system with a panic screen, whose first line gives the address.
  The USB console shows the register dump and the backtrace either way, with the addresses inside apps
  named by file and offset: `pc  000000000042f1d8 = snake.elf+0x1d8`. Look
  the offset up in the file with symbols:

  ```sh
  aarch64-elf-addr2line -f -e snake.debug.elf 0x1d8          # (or aarch64-none-elf-addr2line)
  ```

## Versions

An app is bound to the kernel by name when it starts, so a function that is missing on the device fails
the start with its name instead of crashing. A changed structure or function signature in the headers
is not caught that way. Build an app with the SDK of the build that runs it (`version` on the device
shows the build; `sdk.json` and `make`'s last line show the SDK's). `CZ_ELF_ABI` in
`include/cz/elfapp.h` is raised when the descriptor or the loading rules change; the device refuses apps
built for another one.

| SDK file | |
|---|---|
| `include/cz/`, `include/libc/`, `include/appkit.h` | the kernel's headers |
| `lib/exports.txt` | what the kernel exports to apps |
| `mk/app.mk`, `mk/config.mk` | the make rules; the flags and the version of this build |
| `template/`, `examples/` | the template of `czapp.py new`; the example apps |
| `tools/czapp.py`, `tools/czterm.py` | new projects and copying to the device; the USB console |
| `sdk.json` | CardputerOS version, kernel build id, ELF ABI, number of exports, source commit |

## In the CardputerOS source tree

This directory, `sdk/`, is the SDK's source: `make sdk` (`tools/mksdk.py`) puts the SDK of the current
build into `build/default/sdk/`, and CI attaches it to every build. In the tree an app can also be a
module: a directory with a `module.json` of `{ "elfapp": true, "include": ["apps/about"] }`, as
`examples/hello` has. `tools/build.py` then builds it into `build/<v>/elfapps/` and `tools/mkimage.py`
puts it on the card, also the emulator's (`make run`). An app built elsewhere goes onto the emulator's
card with `python3 tools/mkimage.py --emu --keep -B build/default --extra snake/snake.elf=apps/snake.elf`.
`tools/mkelfapp.py` builds sources against the tree without an SDK. How the loading works:
[docs/modules/elf.md](../docs/modules/elf.md).
