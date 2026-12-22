# elf: apps loaded from the SD card (services/elf, sdk/)

Paths: `services/elf/**`, `include/cz/elfapp.h`, `sdk/**` (the SDK's source), `tools/mksdk.py`,
`tools/mkelfapp.py`, `tests/host/elf/**`, `tests/integration/test_elf.py`; in `tools/build.py` the
`"elfapp"` modules and the export table; the app offsets in `kernel/arch/exceptions.c`.

An ELF app is an app that is not linked into the kernel. It is a file in `/sd/apps` (`*.elf`), and the
launcher shows it next to the built-in apps. Starting it loads the file into memory, binds it to the
kernel and runs it; when it returns, it is unloaded again. Inside, it is an ordinary app: the same
headers, the same `cz_ui_get_event` loop, the same appkit (`apps/about/appkit.h`). Only the `CZ_APP`
line becomes `CZ_ELF_APP`.

## Writing and building apps

The app author's guide is [sdk/README.md](../../sdk/README.md), which is also the SDK's README: the
`CZ_ELF_APP` descriptor and its fields, what an app may call, the rules (fresh globals each start,
stop what you start, no registration sections, cooperative threads), the make rules, copying to the
device and reading a crash. `sdk/examples/hello/hello.c` is a complete app: keys, the mouse, a tick, a
dialog and an icon.

There are three ways to build one:

* **The SDK** (`sdk/`), for apps outside the tree. `tools/mksdk.py -B build/<v>` (`make sdk`) writes
  `build/<v>/sdk/cardputeros-<ver>-<date>-sdk/` and its zip; CI builds one for every run and release
  (`.github/workflows/build.yml`) and builds `examples/hello` and a `czapp.py new` project with it.
  It holds `include/` (the tree's `include/cz`, `include/libc` and `apps/about/appkit.h`),
  `lib/exports.txt` (the build's export list), `mk/app.mk` (`sdk/mk/app.mk`, the make rules) with
  `mk/config.mk` (generated: `tools/build.py`'s `APP_CFLAGS`, `BASE_ASFLAGS`, `ARCH_FLAGS` +
  `APP_LDFLAGS`, so the flags have one source), `template/`, `examples/` (without `module.json`),
  `tools/czapp.py` (`sdk/tools/czapp.py`: `new`, `install`, `run`) with a copy of `tools/czterm.py`,
  and `sdk.json` (version, kernel build id, `CZ_ELF_ABI`, export count, commit). `app.mk` compiles
  with the kernel's flags, links `APP.debug.elf`, checks its undefined symbols (`nm -D`, type `U`)
  against `lib/exports.txt` and strips it into `APP.elf`. `sdk/` itself is not an SDK (no
  `config.mk`); `app.mk` says so.
* **A module in the tree** (like `sdk/examples/hello`): a directory with a `module.json` of
  `{ "elfapp": true, "include": ["apps/about"] }`. `tools/build.py` compiles it with `-fPIC
  -fvisibility=hidden`, links it `-shared` into `build/<v>/elfapps/<dir>.elf` (stripped; the
  `.debug.elf` next to it keeps the symbols) and checks its undefined symbols against the export
  table; `"elfapp": "name"` names the file. `tools/mkimage.py` copies the apps to `/apps` on the card
  (also with `--keep`; `--no-apps` leaves them out). `--keep --extra FILE=apps/FILE` adds an app built
  elsewhere to the emulator's card.
* **`tools/mkelfapp.py`**: sources against the tree and a kernel build's `exports.txt`, without an SDK
  (`-B DIR`, `-I`, `-D`, `--no-check`); the host and integration tests build their fixtures with it.

Link flags in all three: `-shared -nostdlib -Wl,-z,text -Wl,-z,max-page-size=4096
-Wl,--hash-style=sysv -Wl,-z,noexecstack -Wl,--build-id=none`, plus `libgcc.a`. Any AArch64 GCC that
builds the kernel works (`aarch64-elf-gcc`, the Arm GNU Toolchain's `aarch64-none-elf-gcc`); built
from the same sources with the same compiler, the SDK's `hello.elf` is byte for byte the one of
`tools/build.py`.

**Installing.** `czapp.py install` copies the file with the shell's `recv PATH SIZE SHA256` (written
to `PATH.part`, checked, renamed), over the USB console (`czterm.Port.put`) or over `ssh DEST
"mkdir -p /sd/apps ; recv … && elf scan"`, then checks that `elf scan` listed it and did not refuse it.
`czapp.py run` adds `elf run FILE`.

## How it works

**Listing.** The launcher calls `cz_elfapp_scan()` each time it starts. The scan reads the directory
`/sd/apps`, and for each `*.elf` whose size or time changed it reads the descriptor `cz_app_info` and
the icon `cz_app_icon` straight from the file (`elf_peek`: the symbol's bytes in the file, nothing is
loaded or run). A good one is registered with `cz_app_register()` (`gui/ui/ui.c`, up to 32 dynamic apps
next to the `CZ_APP` ones). The launcher sees the registry's generation change and rebuilds its list.
A file that is gone is unregistered (when its app is running, after it returns). A file that is not an
app, or whose id is taken, is skipped with a log line and shown by `elf`.

**Starting.** The registered `cz_app_t` has `.run` instead of `.main`, so the UI starts it like any
app, on its own thread. `elf_run` reads the file (at most 8 MiB), then `elf_load`
(`services/elf/elf_load.c`):

1. checks the headers: ELF64, little-endian, AArch64, `ET_DYN`, program headers inside the file;
   refused: `PT_TLS`, `DT_NEEDED` (no shared libraries), a `PT_LOAD` aligned to more than 4 KiB (link
   with `-z max-page-size=4096`), an image over 32 MiB;
2. allocates the span of all `PT_LOAD` segments, 4 KiB aligned (`cz_memalign`; ADRP needs the page
   offsets of the link), copies the file parts and clears the rest (`.bss`);
3. reads `PT_DYNAMIC`: `DT_RELA`, `DT_JMPREL`, `DT_SYMTAB`, `DT_STRTAB`, `DT_HASH` (or the section
   headers) for the symbol count, `DT_INIT(_ARRAY)`, `DT_FINI(_ARRAY)`;
4. applies the relocations: `R_AARCH64_RELATIVE`, `ABS64`, `GLOB_DAT`, `JUMP_SLOT` (bound at once, there
   is no lazy binding) and `NONE`. A symbol the app defines binds to itself, any other to the kernel's
   export table (`cz_export_find`: a binary search of the sorted names), a weak undefined one to 0.
   Every offset, index and string is bounds-checked; a missing symbol fails the load with its name.

Then `cz_icache_sync` (data cache clean to the point of unification, instruction cache invalidate,
over the image), the constructors, `main(arg)`, the destructors, and `cz_free`. A failure is logged,
kept for `elf`, and shown as a toast ("My App needs cz_foo").

**Restarting.** `elf run ID|FILE` quits a copy of the app that is still running (`cz_app_quit`, which
sets the app's QUIT and waits up to 3 s for `main()` to return), scans again so that a rebuilt file's
descriptor is read, and starts it: the file's current contents run, which is what `make run` after a
rebuild needs. `app ID` would only bring the running copy to the front.

**Crashes.** `kernel/arch/exceptions.c` asks `cz_elfapp_where(addr)` about the PC, `x30` and every
backtrace address. For an address inside a running app's image it gives `FILE.elf+0xOFFSET`, the
address in `FILE.debug.elf` (the image is loaded from vaddr 0), so the report shows
`pc  000000000042f1d8 = crash.elf+0x1d8` (and so does the panic line, when it is a panic).
`addr2line -f -e crash.debug.elf 0x1d8` names the function. It reads the app table without a lock;
`kernel/stubs` has a weak version for kernels without this module.

**Apps that hang or crash.** `elf_run` gives the thread the image's address range and a `setjmp` target
(`cz_thread_image_enter`, kernel.md "Guard"). An app that computes for more than 100 ms without yielding is
stopped in its own code and continues in 10 ms slices at the lowest priority, so the rest of the system
keeps running. When it is told to quit (HOME, `app quit`) and still keeps the CPU after 1 s, it is ended:
its thread leaves through the `setjmp`, its helper threads end when they next return to its code, its
timers are stopped, and a toast says "did not respond, ended". A CPU fault in the app's code, or in a kernel
function it called directly with a bad argument, ends it the same way ("crashed") after the usual report on
the console.

**The export table.** `tools/build.py` lists the global symbols of the kernel's module archives with
`nm` (`cz_*`, `ak_*`, everything of `lib/libc`), writes `build/<v>/gen/exports/cz_exports.S`, sorted by
name (`.quad name, symbol` pairs, the names in `.rodata`), and links it first. Referring to every
exported symbol keeps them from `--gc-sections`: the kernel image grows by about 120 KiB (the table and
the names about 40 KiB, the rest functions no built-in code calls).

## Shell

```
elf                  the apps in /sd/apps, with refused files and the last start error
elf scan             look at /sd/apps again (the launcher does it whenever it shows)
elf info FILE        descriptor, then a trial load (relocations, kernel symbols): nothing runs
elf run ID|FILE      start an app; a copy that is running is quit first (the file's current version starts)
elf kill ID          end an app: ask it to quit, after 3 s stop it in its own code
elf exports [TEXT]   the number of exported symbols, or those whose name contains TEXT
```

Apps from the internet: a release's index lists its ELF apps (`app.<id>.*` with the `abi` from the
descriptor, read by `tools/mkupdate.py --index`); `pkg` and Settings > *Software update* download one
into `/sd/apps` (size and SHA-256 checked) and call `cz_elfapp_scan()`, or delete it. An app whose
`abi` differs from `CZ_ELF_ABI` is shown as needing a newer OS and not installed. An app is
recognised as installed by its file name. See docs/modules/update.md, "Online updates and apps".

## Tests

* `sh tests/host/elf/run.sh`: the loader on the host (ASan/UBSan) with a real AArch64 app built by
  `tools/mkelfapp.py` (`tests/host/elf/fixture.c`): descriptor and icon read from the file; every
  relocation type (pointers into the app, a kernel data symbol, a weak undefined symbol, the GOT);
  a missing symbol; damaged headers (magic, machine, type, offsets, alignment); an unsupported
  relocation, an offset out of the image, a bad symbol index; out of memory; 4000 randomly damaged
  copies (no out-of-bounds access, no leak).
* `run_all.py -k elf` (`test_elf.py`): `hello.elf` is listed, `elf info` loads it, its launcher tile
  (`elf-launcher.png`); started twice (`elf-hello.png`, `elf-hello-moved.png`): it draws, the arrows
  move the dot, Esc unloads it, the heap is back to where it was; a garbage file and a copy with the
  same id are refused and disappear when removed; an app that calls a missing function fails with a
  message (`elf-missing.png`) and the launcher comes back.
* `run_all.py -k elf` (`elf_sdk`): `tools/mksdk.py` makes the SDK into the artifacts; with it alone,
  `make` builds `examples/hello` byte for byte like `tools/build.py`, a `czapp.py new` project, an app
  that is no app and an app that crashes, and refuses one that needs a missing function. The guest
  boots with an SSH key: `czapp.py run --ssh` copies and starts the project (`sdk-demo.png`), a rebuilt
  copy replaces the running one (`sdk-demo-2.png`), `app quit` ends it, `czapp.py install` reports the
  file that is no app as refused. The crashing app's report names `crash.elf+0x…` for the PC, and
  `addr2line` finds `crash_here` at that offset in `crash.debug.elf`.
* `run_all.py -k elf_misbehave`: an app that loops without yielding (its FP registers checked over the
  preemptions) leaves the shell usable and is ended by HOME and by `elf kill`, with its helper thread and
  timer; an app that crashes, and one that passes `memset()` a bad pointer, end alone; `hello` runs
  afterwards. `-k elf_stuck`: a hang with interrupts masked is reported after 10 s.
* CI builds the SDK of every run and builds `examples/hello` (compared with `tools/build.py`'s) and a
  `czapp.py new` project with it, with GCC 15.2 found by the make rules.

## Limitations

* **On the device** (run 35 in [HW_BRINGUP.md](../HW_BRINGUP.md)): `hello` ran on the HDMI desktop
  (drawing, keys, the mouse, a dialog), six loads and unloads left the heap where it was, and two apps
  whose code differs at the same address ran correctly in turn (`cz_icache_sync`; QEMU keeps the
  instruction cache coherent by itself). The device's WiFi stopped during the run (the chip stopped
  granting send credit while a large SSH output went out, unrelated to the apps; see run 35). In run 36 the SDK's `make run` over SSH
  installed and started a new project, replaced it while it ran, and `app quit` ended it. The app
  offsets in crash reports have run only in QEMU; `czapp.py`'s USB console path has not run at all.
* At most 32 ELF apps, files up to 8 MiB.
* No shared libraries between apps, no thread-local storage, no lazy binding.
* The kernel's own symbols named neither `cz_*` nor `ak_*` (driver internals, lwIP, MicroPython,
  FreeType) are not exported.
* Containment, not isolation: apps share the kernel's address space and run at its privilege level, so
  an app that writes through a wild pointer can damage anything before it is caught. What an ended app had
  allocated, and its image, stay in memory until a restart. An app is not ended while it waits inside the
  kernel or holds a kernel mutex, and a fault inside a deeper kernel call, in a timer callback or with a
  smashed stack is still a panic.
* An app built without frame pointers or with several threads may see one of them stopped for the others
  after 100 ms without a yield: threads that share data over such a computation need a `cz_mutex_t`.
* Preemption, `elf kill`, contained crashes and the 10 s hang restart were checked on the device in run 43.
