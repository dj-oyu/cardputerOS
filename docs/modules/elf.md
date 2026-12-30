# elf: apps loaded from the SD card (services/elf, sdk/)

Paths: `services/elf/**`, `lib/libcz/**`, `include/cz/elfapp.h`, `sdk/**` (the SDK's source), `tools/mksdk.py`,
`tools/mkelfapp.py`, `tests/host/elf/**`, `tests/integration/test_elf.py` with `elf_attack.c` and `elf_api.c`; in
`tools/build.py` the `"elfapp"` and `"userlib"` modules. EL0 itself is the kernel's ([kernel.md](kernel.md), "EL0").

An ELF app is an app that is not linked into the kernel. It is a file in `/sd/apps` (`*.elf`), and the
launcher shows it next to the built-in apps. Starting it makes a process: an address space of its own, in
which the app runs at EL0, the CPU's unprivileged level. When it returns, crashes or is ended, all of it is
given back. Inside, it is an ordinary app: the same headers, the same `cz_ui_get_event` loop, the same appkit (`apps/about/appkit.h`). Only the `CZ_APP`
line becomes `CZ_ELF_APP`.

## What an app can and cannot do

| | |
|---|---|
| Memory | its own only. The kernel, the other apps and the hardware registers are not accessible at EL0; no page is writable and executable; stacks and images have unmapped gaps around them and random addresses |
| CPU | stopped at any point; it cannot mask interrupts or keep the CPU (kernel.md, "Guard") |
| Always | its window, dialogs and notifications (with its title), sound, the IMU, the battery level, its folder `/sd/apps/data/ID` (relative paths lead there), its settings (`app.ID/KEY` in the store; at most 64), and reading a few public settings (time zone, 24 h, theme) |
| `CZ_PERM_NET` | TCP, UDP, TLS, HTTP, DNS, ping, listening on ports from 1024. Never this device's own addresses (its SSH server), whatever name or spelling leads there |
| `CZ_PERM_FILES_READ`, `CZ_PERM_FILES` | the card and `/tmp`, read or read and write |
| `CZ_PERM_MIC`, `CZ_PERM_CAMERA`, `CZ_PERM_CLIPBOARD` | those |
| `CZ_PERM_GPU` | the V3D: TinyGL, textures, shader programs, the raytracers (see "The V3D") |
| Never | `/sd/system` (settings with the WiFi passwords, SSH keys, logs, certificates), `/sd/apps` except its own folder; writing the card's top folder, `firmware`, `overlays`, `update`, `lib`, or files that others run (`.py .mpy .sh .elf .czu .img`, JavaScript and TypeScript) outside its folder; the shell, starting apps, key injection, the player, WiFi/Bluetooth/power control |
| Limits | 16 threads, 64 open handles, 64 MiB of memory (32 MiB stay free for the kernel); 8 MiB for the V3D (3 MiB of its pool stay free) |

The descriptor's `.perms` lists what the app asks for. At the first start `elf_apps.c` shows the question
(`cz_ui_confirm_no`: No is preselected) and stores the answer as `perm.ID = asked,granted`; an update that asks for
more is asked about the new part only. Permissions belong to the id: `pkg remove` forgets them, after deleting a
file by hand `elf reset ID` does. Without a permission the calls return `-CZ_EPERM`.

What this does not protect against: an app may draw anything in its window (a fake password dialog), fill the
card through its folder, and use the network it was allowed. Side channels between apps are not considered. The
built-in apps, Python and the shell run in the kernel and are trusted.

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
  `lib/exports.txt` (libcz's symbols), `mk/app.mk` (`sdk/mk/app.mk`, the make rules) with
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
  `.debug.elf` next to it keeps the symbols) and checks its undefined symbols against libcz's; `"elfapp": "name"` names the file. `tools/mkimage.py` copies the apps to `/apps` on the card
  (also with `--keep`; `--no-apps` leaves them out). C++ sources work here (`kernel/hal/cpprt.cpp` among
  the `sources` is the runtime; `"sources"` may name files of other modules: `apps/bambuddy`). `--keep --extra FILE=apps/FILE` adds an app built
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
app, on its own thread. `elf_run` reads the file (at most 8 MiB), asks for permissions, and `proc_run`
(`services/elf/proc.c`) makes the process. It maps an instance of libcz and loads the app at its
own randomized address. The loader in `services/elf/elf_load.c` checks the embedded library once
and each app on load. It

1. checks the headers: ELF64, little-endian, AArch64, `ET_DYN`, program headers inside the file;
   refused: `PT_TLS`, `DT_NEEDED` (no shared libraries but libcz, which is implied), a `PT_LOAD` aligned to more than 4 KiB (link
   with `-z max-page-size=4096`), a segment that is writable and executable, segments that share a page, an image
   over 32 MiB;
2. allocates the span of all `PT_LOAD` segments, 4 KiB aligned (`cz_memalign`; ADRP needs the page
   offsets of the link), copies the file parts and clears the rest (`.bss`);
3. reads `PT_DYNAMIC`: `DT_RELA`, `DT_JMPREL`, `DT_SYMTAB`, `DT_STRTAB`, `DT_HASH` (or the section
   headers) for the symbol count, `DT_INIT(_ARRAY)`, `DT_FINI(_ARRAY)`;
4. applies the relocations: `R_AARCH64_RELATIVE`, `ABS64`, `GLOB_DAT`, `JUMP_SLOT` (bound at once, there
   is no lazy binding) and `NONE`. A symbol the app defines binds to itself, any other to libcz
   (its `DT_HASH`), a weak undefined one to 0.
   Every offset, index and string is bounds-checked; a missing symbol fails the load with its name.

The segments are then mapped with their protections (code read and execute, constants read, data read and write), the
code is made visible to the instruction cache, and the app's kernel thread enters EL0 at `cz__ustart` in libcz, which
runs the constructors, `main(arg)` and the destructors. A failure is logged, kept for `elf`, and shown as a toast
("My App needs cz_foo").

**libcz** (`lib/libcz`) is what the app is bound to: the public API as a shared object, embedded in the kernel image
(`tools/build.py`, `"userlib"`). Most of it is the tree's own code compiled a second time
with `-DCZ_USER_LIB`: the C library, the heap, `gfx`, ShapoGFX (`cz/shapo.h`), the appkit,
image decoders, crypto, HTTP, cJSON. All apps share this one copy: they do not link the sources themselves. `lib/libcz/ucz_*.c`
replaces the rest by system calls: threads and locks (`ucz_core.c`), the window (`ucz_gfx.c`: the app draws into its own
surface, `cz_gfx_present` hands the changed rectangle over), files, sound, network and TLS (`ucz_io.c`).

`libcz_image()` keeps one immutable template for the lifetime of the kernel.
`elf_clone_library()` maps read-only and executable segments directly from
the template when they contain no relocation destinations. Each process gets
private pages for writable segments and any segment containing a fixup. Its
RELA entries are applied again using that process's load address. Constructor
tables, globals and the GOT therefore retain the same behavior as a full
private load. Each process still pays for the whole virtual span against its
64 MiB limit. The load log reports shared and private backing bytes separately.
Only the private allocation is freed after the last thread exits. App images
from SD remain private.

### Oxide in an ELF process

Build with `--oxide-el0` to include the optional interpreter in libcz. This
uses the pinned QuickJS-Oxide submodule and an offline Cargo build targeting
`aarch64-unknown-none`. Absolute pointer tables in the prebuilt bare-metal
Rust sysroot go into private relocatable data. The linker still enforces
`-z text`. The kernel shell option `--oxide` is independent. Enabling both
includes both copies. Existing kernel JavaScript callers are unchanged.

Call `cz_oxide_eval` from the main app thread. The first successful evaluation
creates a process-local interpreter. Later calls compile new source in that
realm and preserve its globals. A script may contain up to 64 KiB of source
and must return an int32. Use `cz_oxide_eval_reset` at navigation or exit.
A compilation, execution or result-type failure also discards the realm.
The VM heap setting is 4 MiB. Execution has a cooperative 500 ms budget
excluding compilation. This is not a hard deadline. This mode selects the
bytecode interpreter and refuses native code publication.

Run `-k oxide_el0` to keep two EL0 applications alive with separate globals,
exercise a loop timeout and verify reset. For a single-process on-device
measurement, build `tests/device/oxide_el0.c` with mkelfapp against that same
kernel. Run the app as `oxelcheck` and read its `app.oxelcheck/` settings.
`first`, `last` and `reset` are process heap deltas in bytes. `cold_us` includes
runtime creation and `warm_us` averages 100 short source evaluations.

This provides an isolation boundary per ELF process. It does not move a
browser's existing page implementation, DOM or WebGL bindings into that
process. Native code and JS in the same process still share its permissions.

**System calls.** `svc #0` with the number in `x8`, arguments in `x0`–`x5`, the result in `x0`
(`services/elf/usys.h`; the numbers may change with every build, since libcz comes with the kernel). `sys.c`
checks everything it gets: addresses against the process's regions (`uptr`, `copy_in`, `copy_out`, `copy_str`), handles
against its table, numbers against their range, paths and settings against `policy.c`. TLS runs in the kernel, so
that certificate checks and the trust store are the system's.

**The V3D** (`gpu.c`, `lib/libcz/ucz_gpu.c`). The chip has no memory protection: it reads and writes any address it is
given. So an app never gives it one. A classic frame takes one system call.

The loader checks the app's imports at bind time. On hardware, binaries using
only the original TinyGL ABI retain the full object-space V3D vertex stream.
Apps importing extended GL functions use the programmable frontend in libcz.
The import check only selects a frontend. A regular context and every GPU
system call require the GPU grant. QEMU uses CPU coverage. On hardware the
frontend tries a linked V3D draw before using the private CPU evaluator.

* Hardware triangle lists require an aligned RGB565 default target up to
  panel size, full viewport and colour writes, and no textures, MSAA, depth,
  blending, stencil or polygon offset. A compatible shared interleaved
  float VBO in declaration order goes straight to the GPU. For indexed
  draws and other layouts, libcz reads the validated elements into a
  process-owned stream of at most eight floats per vertex. The kernel
  never receives client index pointers. Unsupported shader features
  and unavailable shared storage retain the software path. Both paths account
  for earlier draws to the same target. glGetError alone no longer implies
  that a later eligible programmable draw will use software.
* libcz snapshots linked GLSL while the attached source still matches its
  compiled stage. On first eligible draw gpu_link copies two bounded strings
  (4095 bytes each plus terminators). The kernel compiles its own straight-line
  graphics stages on a separate stack without the shared stage cache.
  The optional third gpu_link argument selects nearest 12.4 rounding
  for pixel layers when equal to one. It cannot select arbitrary code.
  No app-generated instructions, sampler configuration or bus addresses
  are accepted. A successful replacement invalidates the previous
  process-local handle. libcz retries a stale link once.
* The shared vertex stream can remain queued until a mapping or GL state
  barrier, frame end or fence submission. A worker can drain the stream
  after glFenceSync. The kernel validates the optional top-down scissor
  rectangle against the target before constructing the clip window.
* gpu_linked snapshots the descriptor and only the uniform prefixes used by
  the compiler. Vertices and pixels stay in distinct process-owned DMA
  mappings. The kernel checks the complete strided input and padded target,
  builds the control lists and waits for completion. VBO storage counts
  against GL payload and existing process GPU limits. glMapBufferRange writes
  directly into this storage. glBufferData with initial data still copies
  the caller's bytes, and a final UI blit may copy pixels.
* On an ambiguous hardware timeout or I/O failure the process cannot submit
  further linked draws. Keep the participating DMA allocations and program
  quarantined through exit. Unsupported state may use CPU rendering, but a
  failed hardware submission is not silently replayed.

Run the host ELF suite and integration tests elfgl and elf_attack for
ownership, bounds, lifecycle and permission checks. The mapped-VBO test
also checks V3D completion when launched on hardware.

`glDispatchCompute` sends a fixed operation, scale and up to 65,536 floats per
buffer to `gpu_ssbo`. The service checks the destination, snapshots both inputs
in aligned kernel memory, runs the existing NEON/QPU dispatcher and copies the
result back. This keeps app addresses out of DMA and permits aliased buffers.
The DMA and heap reserves still apply. The kernel retains potentially active
storage on an ambiguous hardware timeout. Run the integration suite with
`-k elfgl` to check denial, relaunch, compute, textured drawing and a fence.

* Linked draws may use cacheable, page-aligned memory allocated by the kernel
  and mapped only into the owning process with matching cache attributes.
  Streams are input-only and cached RGB565 targets are output-only for
  linked submissions. Both count against the same 8 MiB GPU budget.
  The driver cleans the vertex span before use, cleans and invalidates
  cached output before submission and invalidates it after completion.
  Use `cz_gl_create_cached` for CPU composition, with `cz_gl_create` as
  fallback. Cached targets cannot be swapped or sent directly to the LCD.
  The allocator reuses pages only within each role.
* *Classic vertices and pictures* are pages of the DMA pool that the app and the V3D both see (`gpu_mem`, `CZ_PROT_NC`: mapped
  uncached like the kernel's mapping). Nothing is copied and nobody looks at the values: odd coordinates make an odd
  picture. The pages stay the app's until it ends; `cz_dma_free()` keeps them for the next `cz_dma_alloc()`.
* GPU operations that return results in a request check the entire writable span
  before submission. Texture uploads check the destination mip rectangle and
  all source rows before writing the first texel. Pitch padding is not read.
* *A frame* (`gpu_draw`) is a list of draws. The service checks address inputs: the ranges lie in the app's
  vertex buffer, the picture in its memory, texture numbers are its own, booleans are 0 or 1 (the driver indexes with them).
  The driver writes control lists, shader records and addresses.
* *Shader programs* can compute addresses, so the driver goes through one when it is new (`v3d_user_shader.h`) and knows
  the last four again. A pass runs the kernel's copy.
* *Raytracers* (`cz_v3d_rt_pass`): the driver makes the rectangle, as those vertices carry no clipping, and refuses loop counts
  beyond its tables.
* `cz_gfx_direct()` sends such a picture to the LCD without a copy. It says no in a window, or while a toast is shown;
  draw it with `cz_gfx_blit()` then.
* Not there: registers, bus addresses, DMA, `cz_v3d_lend()` and the chain, untransformed (NV) vertices. A width that is no
  multiple of 16 needs a buffer as if it were.
* An app can keep the chip busy or hang it; the driver's time limit then resets it, and other users wait that long.

**Paths** (`policy.c`) are made absolute and normalised, then compared without regard to case. FAT knows more spellings of
a name (8.3 aliases, trailing dots and spaces, letters that fold to ASCII); those are refused.

**Threads.** An app's thread is a kernel thread that loops: run at EL0, deal with the exception, go on. The API promises
cooperative threads, so only one thread of an app is at EL0 at a time (`uproc_t.run`); it changes over in the calls marked `B` in
`usys.h`, which may block. Timer callbacks run on a thread of libcz.

### Cores
An app has nothing to do for this. A thread that has computed for 300 us without a system call goes on on a worker core (`cz_user_go()`, `kernel/core/away.c`); its kernel
thread waits on core 0, with `p->run`, so the threads of one app still take turns at EL0. A system call, a fault or the end of the app bring it home: the kernel's
side is always on core 0. After two stretches of less than 100 us it stays there until it computes again. All apps together have two cores at most, and none if the power manager allows
none or somebody else waits for one: then it is on core 0 as before. The log says at the end how often (`cores was on a worker core 129 times`).
* **While one thread computes, core 0 may serve another one of the same app.** So a call that may block can no longer count on the app's memory to stay as it is, not even between two lines:
  check a copy, use the copy.
* A stop (`elf kill`, HOME) reaches it by a message to its core. An app that has been away for 100 ms without a call that may block counts as one that hangs when it is told to quit.
* Rules and proofs: `formal/side/Trip.lean`. Tests: `elf_cores`, `elf_attack_far` (the break-outs from a worker), `elf_misbehave`.
* On the device (docs/HW_BRINGUP.md, 2026-12-30): a call costs 0.79 us (0.71 us before), a yield 1.13 us (1.04 us).

### Adding a call

1. Add it to `USYS_LIST` in `usys.h` (`B` if it can block) and write `SYS(name)` in `sys.c`. Copy structures in once and use
   only the copy (another thread of the app may change the original meanwhile, on another core); clear structures that go out. Never keep a user address after the call. Ask `NEED(CZ_PERM_…)`.
2. Add the function to `lib/libcz/ucz_*.c` with the signature of the public header.
3. Try to misuse it in `tests/integration/elf_attack.c`, use it in `elf_api.c`, and run `-k elf`.

**Restarting.** `elf run ID|FILE` quits a copy of the app that is still running (`cz_app_quit`, which
sets the app's QUIT and waits up to 3 s for `main()` to return), scans again so that a rebuilt file's
descriptor is read, and starts it: the file's current contents run, which is what `make run` after a
rebuild needs. `app ID` would only bring the running copy to the front.

**Crashes.** A fault at EL0 ends the process, and only that. The console and `dmesg` get the reason, the registers and the
backtrace, addresses as `FILE.elf+0xOFFSET` (the address in `FILE.debug.elf`) or `libcz.so+0xOFFSET`
(`build/<v>/libcz.debug.so`); a toast says what happened. `addr2line -f -e crash.debug.elf 0x1d8` names the function.

**Apps that hang.** An app that computes without waiting shares the CPU after 100 ms, at the lowest priority. When it is told
to quit (HOME, `app quit`) it is ended after 1 s if it keeps the CPU, after 3 s in any case, with a toast "did not respond,
ended". The end comes at EL0 or in an interruptible wait; a thread in a longer system call (a connection attempt) finishes that
first, and the memory goes when the last thread is gone.

## Shell

```
elf                  the apps in /sd/apps, with refused files and the last start error
elf scan             look at /sd/apps again (the launcher does it whenever it shows)
elf info FILE        descriptor, then a trial load (relocations, symbols): nothing runs
elf run ID|FILE      start an app; a copy that is running is quit first (the file's current version starts)
elf kill ID          end an app: ask it to quit, after 3 s end it
elf perms [ID]       what the apps ask for and may do
elf allow ID all|none|ask|PERMISSION...   change it (net files-read files mic camera clipboard; ask: ask again)
elf reset ID         forget an app's permissions and settings (its folder stays)
elf exports [TEXT]   the number of symbols libcz offers, or those whose name contains TEXT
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
  copies (no out-of-bounds access, no leak); images placed at another address, page protections.
  The loader test compares two instances with distinct virtual addresses against a full load,
  checks that only immutable segments share backing, and tests independent teardown.
  Set `LIBCZ=build/<task>/libcz.so` to repeat the sharing checks with the kernel's actual library.
  `test_policy.c`: paths and settings.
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
  afterwards. `-k elf_noquit`: two spinning threads, and an app that ignores QUIT.
* `run_all.py -k elf_attack` (`elf_attack.c`): hostile apps, without and with all permissions. Calls that must be refused
  (system files in every spelling, boot files, other settings, this device's addresses, bad pointers, stale and wrong handles,
  exhaustion) and 18 ways to break out, which each end the app alone; the heap is back to where it was.
  `-k elf_fuzz`: random system calls with random arguments for 12 s each.
* `run_all.py -k elf_api` (`elf_api.c`): the permission question and its default, Settings > *App permissions*, and the API through
  libcz: threads, locks, timers, heap, files, settings, clipboard, sound, microphone, camera, images, IMU, HTTP, TLS,
  crypto, dialogs, full screen; then `hello` on the HDMI desktop.
* `run_all.py -k elf_window_full` (`elf_full.c`): an app that covers the monitor (`cz_ui_set_window_full`) with a screen of
  its proportions (`cz_ui_set_reflow`), unplugged and plugged in again.
* `tests/host/elf/test_gpu.c`: every check of `gpu.c` over a pretended driver, as QEMU has no V3D: there the calls end at
  "no such device". `run_all.py -k more-apps` starts Bambuddy, CHIMERA and the V3D bench.
* CI builds the SDK of every run and builds `examples/hello` (compared with `tools/build.py`'s) and a
  `czapp.py new` project with it, with GCC 15.2 found by the make rules.

## Limitations

* See [hardware runs](../HW_BRINGUP.md) for the programmable VBO, framebuffer
  and permission tests on the device. Arbitrary malformed geometry was not
  part of the timing runs.

* **On the device** (run 35 in [HW_BRINGUP.md](../HW_BRINGUP.md)): `hello` ran on the HDMI desktop
  (drawing, keys, the mouse, a dialog), six loads and unloads left the heap where it was, and two apps
  whose code differs at the same address ran correctly in turn (`cz_icache_sync`; QEMU keeps the
  instruction cache coherent by itself). The device's WiFi stopped during the run (the chip stopped
  granting send credit while a large SSH output went out, unrelated to the apps; see run 35). In run 36 the SDK's `make run` over SSH
  installed and started a new project, replaced it while it ran, and `app quit` ended it. The app
  offsets in crash reports have run only in QEMU; `czapp.py`'s USB console path has not run at all.
* At most 32 ELF apps, files up to 8 MiB.
* Only libcz has shared read-only mappings. No thread-local storage or lazy binding.
* Apps get the API that libcz has (`elf exports`), not the whole kernel: no player, decoders, shell or tty, SSH client, app
  launching, key injection, drivers or device control.
* A thread in a system call that waits for something not interruptible delays the release of the app's memory, by at most 30 s.
* The font files of `cz_vfont` are rendered by the kernel; the app gets the coverage bitmaps.

### GL layers

ELF applications importing cz_gl_create_layer or cz_gl_present_layer require the
GPU permission. The layer stream follows the same process budget, registration,
source validation and submission path as linked vertex buffers. No raw hardware
addresses cross the application boundary. The elfgl test covers overflow,
transparent presentation and clearing an empty frame in addition to permission
revocation.
