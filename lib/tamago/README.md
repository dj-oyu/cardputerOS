# TamaGo on CardputerOS (G1–G7)

This tests a single ARM64 Go runtime sharing the kernel's
address space. No Go toolchain is needed for normal builds. No upstream
runtime source is vendored. Use the official [TamaGo 1.27.5 release](https://github.com/usbarmory/tamago-go/releases/tag/tamago-go1.27.5)
for Linux amd64. Its archive SHA-256 is
`b00faf20f962e336f638afa0ceff488867462f9cc0b2058d7a74f34e2a554deb`.
The compiler must be explicitly installed and approved for host use.
The integration tests run in QEMU. Hardware accepts `goprobe worker`
with both `CZ_SELFTEST_TAMAGO` and `CZ_POOL_RESIDENT` enabled. Without
G4 the hardware image is `/sd/go-time.bin`. With G4 and G5, worker, parse and
bind use `/sd/g4probe/probe.bin`. A G6 build uses `/sd/g6probe/probe.bin`
for all modes. G7 uses `/sd/g7probe/probe.bin` so that rollback preserves
the previous payload. The alternative esbuild image goes in
`/sd/esjsx/probe.bin`. These standalone probes use `/sd/probe.bin` on QEMU. For Oxide shell builds see [the slot layout](../oxide/SHELL.md).
Cancellation tests and execution on core 0 remain emulator-only.

From the repository root with the normal QEMU build prerequisites installed:

```sh
export CROSS=aarch64-linux-gnu-
export TAMAGO=/absolute/path/to/tamago-go/bin/go
python3 tools/build.py -B build/go -j4 --strict -D CZ_SELFTEST_TAMAGO
python3 tests/integration/tamago.py -B build/go
```

The test creates its own temporary SD card. For interactive use put
`build/go/gen/lib_tamago/probe.bin` at `/sd/probe.bin` and run `goprobe`.
Rebuild and replace the file together after changing the Go probe.

## Boundary

* G1 uses TamaGo's GOOSPKG mechanism to supply `runtime/goos` from
  `goos/`. The default Linux user hooks would emit SVC instructions.
  `tools/tamago.py` checks for those instructions, undefined symbols and
  dynamic linkage, then flattens ELF load segments at build time.
  The kernel stores image metadata and the expected digest. G6 also records the offset
  of the runtime memory counter.
* G2 asks the OS heap (`cz_alloc_at`) for a 32 MiB test arena at `RamStart` of `goos/cz.go`, near the
  heap's upper end, and fails if something is in use there. There is no
  fixed reservation at boot. The 32 MiB includes code, data, stack and Go
  heap and is a fixture size, not a budget for tsgo. The command streams
  the SD file into that allocation and verifies it before execution.
  The first two words hold the call gate and saved OS stack pointer.
  The ARM64 bridge switches back to the original stack on every OS call,
  including output and exit. It preserves AAPCS64 callee-saved registers.
* G3 runs one Go processor on the calling OS thread. A producer sends
  2,048 buffers through an unbuffered channel. It explicitly calls
  `goos.Yield()` every 64 messages. A separate OS test thread blocks on
  a semaphore between handoffs. The test checks that it ran during all
  32 yields. The runtime's Idle hook uses the OS monotonic clock and
  timed sleep. The fixture rejects indefinite or over-ten-second waits.
  The test checks GC activity, retained Go heap, timer delivery, OS heap
  integrity after release, a second run and rejection of a modified file.

## G3.5 on a worker core

`-D CZ_POOL_RESIDENT` lends a worker core to the Go image while it runs (`include/cz/resident.h`,
[kernel.md](../../docs/modules/kernel.md), "Lending a core"). The same SD payload runs on the calling thread or on the worker.

```sh
python3 tools/build.py -B build/go-all -j4 --strict -D CZ_SELFTEST_TAMAGO -D CZ_POOL_RESIDENT
python3 tests/integration/tamago.py -B build/go-all --resident
```

* `goprobe worker` shares a computation among the other cores once the image has reported, and completes the Go
  channel, GC and timer checks. Run `tests/device/tamago.czb` with czterm to check two consecutive launches.
  Times use the OS monotonic clock in microseconds. `Probe_us ready` includes
  allocation, file operations, SHA updates, arena clearing, yields and cache
  maintenance. `read` and `sha` sum just the read calls and digest updates.
  `Worker_us init` measures Go entry to the first main hook, including RNG
  waits. `Go_us work` includes automatic GC and checkpoint waits.
  `pause_total` overlaps work and forced GC. `Go_bytes` samples runtime
  counters after explicit collection except for the initial heap size.
  Probe total ends after heap verification, before the final summary lines.
* `goprobe cancel` cancels it while it runs, `goprobe parked` while it waits for core 0. Both require exit 130 before
  the full workload completes. The test then runs the normal path again and verifies the heap.
* Core 0 services random data requests and timer deadlines, and waits for changes of the state without polling. Text is
  bounded and printed by the owner after exit. The arena is not freed before the worker publishes EXITED.
* One at a time: a second start gets `-CZ_EBUSY`, and so does one while the power manager allows only one core.

The gate supports this one trusted fixture. It provides no isolation, relocation, VFS bindings for Go, extra Go OS threads
or forced preemption. A CPU-bound goroutine without explicit handoffs can starve the OS on core 0 or delay cancellation
indefinitely on the worker. An exception on the worker still panics the kernel. The probe polls for foreground Ctrl+C.
Process stop signals cancel it, and process teardown waits for its exit.

## G4 native TypeScript parser

The optional probe uses Microsoft's [typescript-go parser](https://github.com/microsoft/typescript-go/tree/89d5d5b2849a/internal/parser)
directly. The separate `tsgo.mod` places the adapter under the import path
required by Go's internal package rule. The build adds cancellation checkpoints to a private copy of the
verified upstream sources. The shared module cache stays unchanged.
The default G1–G3.5 build does not require the extra modules.

Set TAMAGO and CROSS as above, then run:

```sh
python3 tools/tsgo_deps.py
python3 tools/build.py -B build/go-all -j4 --strict -D CZ_SELFTEST_TAMAGO -D CZ_POOL_RESIDENT -D CZ_SELFTEST_TSGO
python3 tests/integration/tsgo.py -B build/go-all
python3 tests/integration/tamago.py -B build/go-all --resident
```

Only the first command needs network access. The helper downloads the five
pinned modules under build/tsgo-deps. Go module checksums and raw archive
SHA-256 values are pinned. Keep the generated licenses directory with
the SD payload when redistributing it.

To prepare the device inputs run
`python3 tests/integration/tsgo.py -B build/go-all --export-fixtures`.
Install the matching kernel and put `gen/lib_tamago/probe.bin`, its
`licenses/` directory and the contents of `g4-inputs/` from that build
under `/sd/g4probe/`. Use `goprobe parse /sd/g4probe/Counter.tsx` or
the commands in `tests/device/tsgo.czb` after boot (use `batch -f` on
czterm versions supporting batches). Run
`python3 tests/device/tsgo_metrics.py build/go-all/device.log` to measure
ten rounds of four files with a fresh worker launch for each input.
The log path must be new. Add `--replay` to regenerate the CSV from a log.
Core 0 reads one UTF-8 .ts or .tsx file
of up to 128 KiB and retains the snapshot through EXITED. The worker
borrows the bytes without another source copy. It builds an AST and
returns counts and up to three syntax diagnostics in a 1 KiB output
buffer. Positions are one-based lines and UTF-16 columns, with zero-based
UTF-8 byte offsets and byte lengths. The AST lives only in the Go arena.
No type checking, code generation, project resolution or execution of
user code occurs. Existing tsc and zcode still use the SD JS compiler.

`parse_us` brackets ParseSourceFile, including any GC inside it. The
worker checks for cancellation before and after parsing and every 256
calls to `nextToken`. `heap` and `sys`
are Go counters sampled after parsing, not peaks. `worker_us` includes
runtime startup. `initial_heap` is HeapAlloc before parsing, `stack` is
StackInuse after parsing, and `pause_us` is the delta of PauseTotalNs
in microseconds. `Probe_us source` includes opening, allocating, reading
and closing the source. `read` and `sha` sum image reads and hash
updates on their respective cores. They overlap. `load` measures elapsed
time from SHA initialization through finalization, including worker setup,
handoffs, yields and the last join. `wait` counts the owner's handoffs and
join. `hash_core` is the verifier core (0 for serial fallback).
`total_us` also includes allocating the arena, loading
and verifying the entire SD image on each invocation, reading the source
and teardown. Use trusted test files only. The input limit alone cannot
bound AST memory usage or guarantee timely cancellation.

With `CZ_POOL_RESIDENT`, core 0 reads directly into the final arena in
32 KiB chunks and wakes a single verifier to hash each completed chunk
in file order. Only one chunk is in flight while the next read proceeds.
The resident WAITING sequence acknowledges the previous chunk. On a
short file or read failure the owner cancels an active verifier and waits
for EXITED before releasing its context or the arena. The Go worker starts
only after successful close and full digest verification. Without a worker
slot the loader hashes inline. No worker stays allocated between launches.

## G5 single-file declaration binding

Run `goprobe bind /sd/Scope.ts` with the same build flags as G4.
The worker calls TypeScript-Go's `binder.BindSourceFile` on the existing
AST after a successful parse. Syntax errors skip binding. The worker
reports symbol count, binder diagnostics, elapsed microseconds, allocated
bytes, heap after binding and GC count. Every 256 binder visits it checks
for cancellation. Each invocation loads the SD image and releases its
arena on exit. No symbols survive to the next invocation.

The QEMU integration test covers duplicate block-scoped declarations,
nested scopes, syntax errors, TSX and large files. Binding does not check
assignment types or resolve imports. The editor and tsc still use the
existing compiler.

## G6 single-file type checking on a worker

Enable `CZ_SELFTEST_TSGO_CHECK` in addition to G4's flags. Use a matching
kernel and SD payload. The G5-only build still uses the smaller image.

```sh
python3 tools/build.py -B build/go-g6 -j4 --strict -D CZ_SELFTEST_TAMAGO -D CZ_POOL_RESIDENT -D CZ_SELFTEST_TSGO -D CZ_SELFTEST_TSGO_CHECK
python3 tests/integration/tsgo_check.py -B build/go-g6 --rounds 3
```

`goprobe check /sd/Bench.ts` runs the upstream TypeScript-Go program and
semantic checker in single-threaded strict mode with no emit. Its read-only
file system exposes a borrowed input snapshot and the pinned ES5, decorators
and legacy decorators declarations (233,387 bytes together). The three
files live inside the SD executable. No DOM or ambient Node declarations are
loaded. The compiler binds the libraries but skips checking their bodies.
Imports cannot access other files. The checker checks for cancellation every
256 source element visits. The probe is intended for trusted test files.

`goprobe check-nolib /sd/Bench.ts` uses the same executable with NoLib.
This is a measurement baseline. Global diagnostics (including missing built-in
types) are counted separately. In this mode the exit code reflects input
diagnostics only. The integration test checks TS2322 in both modes and the
availability of Math only with the library.

For hardware, export the same inputs with
`python3 tests/integration/tsgo_check.py -B build/go-g6 --export-fixtures`.
Install the matching kernel and place the contents of `g6-inputs/`,
`gen/lib_tamago/probe.bin` and its licenses under `/sd/g6probe/`.
Use `python3 tests/integration/tsgo_check.py -B build/go-g6 --device`
with a fresh log path. It writes `device.log` and `device.csv`.
The serial port can be selected with `--port`.

### QEMU measurements

The benchmark creates 1,000 numeric constant declarations. Each run starts
a fresh worker and runtime. The order switches each round. The test writes
all samples to `check.csv` in the build directory. These are per-column
medians of three cold runs with a 14,649,632-byte SD image.

| Metric | NoLib | ES5 |
| --- | ---: | ---: |
| Program creation and syntax (ms) | 37.64 | 77.10 |
| Binding (ms) | 7.35 | 29.83 |
| Semantic and global diagnostics (ms) | 50.11 | 63.16 |
| Analysis elapsed (ms) | 95.37 | 170.37 |
| Entire command including SD and verification (ms) | 4636.50 | 4625.58 |
| Heap after parsing (bytes) | 1,336,424 | 2,488,264 |
| Heap after binding (bytes) | 1,606,448 | 3,488,472 |
| Heap after checking (bytes) | 2,168,520 | 4,041,144 |
| Runtime Sys after checking (bytes) | 5,402,624 | 9,924,608 |
| Arena high-water offset (MiB) | 26 | 32 |

Analysis elapsed includes intermediate memory sampling and safe points.
The three phase durations exclude those samples. The full command varied
from 4.62 to 7.33 seconds in QEMU. Use the phase measurements to compare
compiler work. No benchmark round collected garbage. HeapAlloc is a sample
and includes allocations awaiting collection.

The pinned TamaGo sbrk maintains `runtime.blocMax`. After EXITED the owner
reads this address using the offset from the verified image's ELF symbols.
The reported high-water offset is relative to the arena base and includes
the executable, static data, alignment gaps and runtime reservations.
It excludes the initial stack at the top. Do not add Sys or HeapAlloc to it.
The original 32 MiB arena failed a 4 MiB runtime allocation in all three
ES5 benchmark runs. G6 reserves 40 MiB for both modes, leaving 8 MiB above
the observed high-water offset. This is a test configuration, with no
guarantee that other inputs fit. Core 0 holds the separate source snapshot
until exit, then frees both allocations.

## G7 single-file JavaScript output

The G7 and standalone esbuild benchmarks below describe the historical
two-engine setup at CardputerOS c57b637. Use that revision to reproduce
them. For the current SD payload and test commands see
[the Oxide build guide](../oxide/SHELL.md).

Use a matching SD image and kernel. Enable the G6 flags plus
`CZ_SELFTEST_TSGO_EMIT`. The QuickJS execution test also needs `CZ_NODE`.

```sh
python3 tools/build.py -B build/go-g7 -j4 --strict -D CZ_SELFTEST_TAMAGO -D CZ_POOL_RESIDENT -D CZ_SELFTEST_TSGO -D CZ_SELFTEST_TSGO_CHECK -D CZ_SELFTEST_TSGO_EMIT -D CZ_NODE
python3 tests/integration/tsgo_emit.py -B build/go-g7
```

On the device, install `gen/lib_tamago/probe.bin` and its licenses under
`/sd/g7probe/`. The shell commands below transpile and then run a trusted
input as separate steps. An existing JavaScript destination is replaced
on successful emission. Check the exit status before running the output.

```sh
goprobe emit /sd/Main.ts /sd/Main.js
node /sd/Main.js
```

The worker runs TypeScript-Go's `Program.Emit` on the same single-file
host as G6. The options follow the upstream isolated-module transpiler
with ES2022, ES modules and the editor's `UI.createElement` and
`UI.Fragment` JSX factories. A TSX app needs a host providing those
bindings. Imports stay in the output. Transpile each dependency separately
and use its runtime path. No bundling, declaration generation, source maps
or type checking is performed. Use `goprobe check` for semantic diagnostics.
The regular tsc command and zcode still use the existing compiler.

The Go side retains one immutable string. The worker hands off its address
and length and exits. Core 0 validates the range in the still-owned arena,
writes up to 16 KiB per step through the VFS stage API and publishes only
after success. It then frees the arena. Syntax errors, cancellation before
publication and failed stage writes leave the previous file available.
The emitter checks for cancellation during type erasure and printing.
`emit_us` measures the emit call, `elapsed_us` includes program creation,
`save_us` covers staging and publication, and `total_us` includes loading,
verification and teardown.

### Optional G7 bundle test

Run `tests/integration/tsgo_bundle.py` with the G7 build above.

```sh
python3 tests/integration/tsgo_bundle.py -B build/go-g7
```

The host stages a SHA-256 pinned Rollup browser module and its license.
For manual packaging run `python3 tools/rollup.py -B build/go-g7` and
copy `build/go-g7/bundle/` to `/sd/tools/bundle/`. With the two test
sources on SD, the device commands are

```sh
goprobe emit /sd/Lib.ts /sd/Lib.js
goprobe emit /sd/Main.ts /sd/Main.js
node /sd/tools/bundle/bundle.mjs /sd/Main.js /sd/Bundle.js
node /sd/Bundle.js
```

Rollup runs under guest QuickJS in a separate invocation. The result is
ES module source. Relative imports must include the .js suffix. The
loader supports absolute /sd/ paths and leaves node: imports external.
There is no npm lookup or CommonJS conversion. Output must fit one
chunk of at most 1 MiB. Choose a distinct output path including FAT
aliases. Only the final write publishes the bundle.

`bundle-ok` reports module count, input and output bytes, graph creation
through save (µs), process uptime (µs) and VM peak bytes. Uptime starts
inside runtime.js and includes loading Rollup for the bundling command.
The test alternates launch order and samples uptime and VM peak at the
application log statement. These figures exclude early VM startup and
teardown. They do not measure sustained throughput or physical SD speed.

## esbuild worker

This is a separate SD payload. Use the same TAMAGO and CROSS environment
as G7. Use an unpacked Hono 4.12.15 package for the integration fixture.
The build verifies the Go proxy archive SHA-256 before extraction. Only
the guest runs esbuild and the Hono code.

```sh
mkdir -p build/esdeps
curl -fSL https://proxy.golang.org/github.com/evanw/esbuild/@v/v0.25.12.zip -o build/esdeps/es.zip
python3 tools/build.py -B build/go-es -j4 --strict -D CZ_SELFTEST_TAMAGO -D CZ_POOL_RESIDENT -D CZ_SELFTEST_ESBUILD -D CZ_NODE
python3 tests/integration/hono_stage.py /path/to/hono/package build/hono
python3 tests/integration/esbuild_hono.py -B build/go-es --hono build/hono
```

Use esbuild for application bundles in this configuration. Rollup remains
available for benchmarking. Example shell commands for files on SD:

```sh
esbuild /sd/main.ts /sd/main.js
node /sd/main.js
esbuild /sd/view.jsx /sd/view.js
jsapp /sd/view.js
```

JSX and TSX use UI.createElement and UI.Fragment from jsapp. With CZ_ZCODE and CZ_SELFTEST_ESBUILD, F5 on a lower-case .ts, .tsx
or .jsx entry under /sd uses the same worker. The preview process lends
the unsaved snapshot until worker exit and reads other modules from SD.
It copies only the emitted bundle out of the Go arena for QuickJS and
Install. No temporary JS file is published. Esc and HOME cancel the
process and join it before the editor releases the snapshot. Ctrl+Enter
still invokes the TypeScript checker. Plain JS keeps the direct VM path.
Run tests/integration/zcode_preview.py and zcode_install.py with
`-B build/go-es --esbuild` and the TypeScript tools staged in that build.

With the launcher open and /sd/esui absent, run
`python3 tests/integration/esbuild_ui.py --device --jsx -B build/esui`
to compare interactive TSX and JSX frames on hardware.

Each command (`esbuild` or its alias `goprobe bundle`) starts
one Go runtime in a resident worker for this invocation. Core 0 supplies
the entry snapshot. Each esbuild OnLoad for a dependency parks the worker
with a request in its arena. Core 0 reads into the shared buffer and sends
WAKE. A mutex serializes loads until Go owns a copy of each source. A
module checkpoint observes cancellation, with no preemption guarantee
inside a single parse or link. After worker exit Core 0 stages the retained
JS slice and publishes it atomically before releasing the 40 MiB arena.

Use explicit .js, .jsx, .ts or .tsx paths relative to the importer or absolute
under /sd. The plugin leaves node: imports external. No npm discovery,
tsconfig search or type checking. Use a distinct output file including
FAT aliases. Each input is limited to 128 KiB and the single ES2022 module
to 1 MiB. Source files can change between separate reads.

The test checks 25 modules with the JS entry, then adds a typed wrapper
and runs the 26-module build. It verifies the previous output still serves
a Hono route after Ctrl+C and after a missing import. For the JS run on
QEMU (build 0b90d42561b93bc0), 71,609 bytes produced 60,628 bytes.
Image load and verification overlapped (2,060,723 µs combined), the
build including dependency reads took 302,729 µs and publication 23,206 µs.
Total 2,546,925 µs. The arena high-water offset was 24 MiB including
the 7,420,544-byte image. HeapAlloc at build completion was 3,043,752
bytes. This single emulator sample does not predict device throughput.

### Garbage collection

`tools/tamago.py` links every Go image with `gcstoptheworld=1`, so a
collection finishes in one pause. Nothing else runs on the worker core that
the pause could delay, except cancellation, which waits for its end.

The default collector marks concurrently and relies on the allocating
goroutine to help. With one P, no sysmon and a compiler that never blocks,
two cases leave the mark phase open while the heap keeps growing:

* The GC CPU limiter turns this help off and is not updated again. Go 1.28
  handles that for wasm only.
* One assist near the end of marking can earn credit for hundreds of MiB of
  allocations, and no further assist runs.

A 111 KB TypeScript file filled the 128 MiB arena in QEMU and on the device,
with at most 23 MiB of live data. A lower `GOGC` or memory limit did not help.

The setting is internal to the Go runtime. The build stops if the image does
not contain it. After a toolchain update, also run
`python3 tests/integration/tsgo_heap.py -B build/ox` on an `--oxide` build:
it compiles such a file three times. The same file also compiles on the device
(docs/HW_BRINGUP.md, 2027-01-02).

### Device comparison with Rollup

The benchmark build retains the editor, SKK, the regular TypeScript tool
and the SD read benchmark. Add `-D CZ_TYPESCRIPT -D CZ_ZCODE -D CZ_IME_SKK
-D CZ_SELFTEST_SDREAD` to the esbuild build command. The Go payload
replaces the G6 probe in this slot only. Copy `probe.bin` and
`esbuild.LICENSE.md` from `gen/lib_tamago` to `/sd/esjsx/`. Keep `/sd/esprobe/` intact for older firmware.

For a disposable fixture, stage the same Hono tree as in QEMU at
`/sd/honog7/` and the contents of the rollup.py output at
`/sd/honog7/tool/`. The test overwrites es.js and ru.js in that tree.
Run `python3 tests/integration/hono_bundlers.py --device`. Each pair
alternates the order and runs each output through the loopback test.

`bundlebench esbuild` and `bundlebench rollup` enclose the complete
nested shell command, including loading the tool, diagnostic output,
saving and teardown. The main heap peak above its value at command
entry includes concurrent OS activity and the full Go arena reservation.
It excludes the DMA pool. Go's arena high-water position and Rollup's
VM accounting have different scopes. Compare the OS measurements directly.
The inner build and save timers exclude startup, and the Go entry snapshot
is read separately before starting the worker.
