# TamaGo on CardputerOS (G1–G6)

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
for all modes, leaving the previous payload available for rollback. QEMU always uses `/sd/probe.bin`.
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
* G2 asks the OS heap for a 32 MiB test arena at 64 MiB. If the allocator
  returns any other address, the probe releases it and fails. There is no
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

## G3.5 resident pool job

To also test worker execution, enable the optional mailbox IRQ and resident
API. The same SD payload runs on either the calling thread or one worker.

```sh
python3 tools/build.py -B build/go-all -j4 --strict -D CZ_SELFTEST_TAMAGO -D CZ_POOL_RESIDENT
python3 tests/integration/tamago.py -B build/go-all --resident
python3 tests/integration/run_all.py -B build/go-all -k heavy.multicore,heavy.quiet,heavy.kill,proc.jobs
```

* `goprobe worker` pauses at a cooperative checkpoint, runs a quiet
  computation on the remaining workers, resumes, submits another computation
  and completes the Go channel, GC and timer checks.
  Run `tests/device/tamago.czb` with czterm to check two consecutive launches.
  Times use the OS monotonic clock in microseconds. `Probe_us ready` includes
  allocation, file operations, SHA updates, arena clearing, yields and cache
  maintenance. `read` and `sha` sum just the read calls and digest updates.
  `Worker_us init` measures Go entry to the first main hook, including RNG
  waits. `Go_us work` includes automatic GC and checkpoint waits.
  `pause_total` overlaps work and forced GC. `Go_bytes` samples runtime
  counters after explicit collection except for the initial heap size.
  Probe total ends after heap verification, before the final summary lines.
* `goprobe cancel` sends cancellation after resume. `goprobe parked` sends
  cancellation while paused. Both require exit 130 before the full workload
  completes. The test then runs the normal path again and verifies the heap.
* Core 0 services random data requests and timer deadlines. Text is bounded
  and printed by the owner after exit. During computation a local mailbox IRQ
  increments a counter on the worker's exception stack. Normal checkpoints
  only inspect this counter. While parked the worker masks IRQs and checks
  state under the pool lock before WFI. A pending mailbox wakes it directly,
  so the IRQ count need not equal the number of signals.
* The pool reserves one online worker for compute and admits up to two
  residents. Only one probe can hold the fixed Go arena. Core 0
  waits for sequence changes. Signals set durable state, so repeated pause
  and resume requests can merge. Wait for the paused acknowledgement before
  resuming if the intermediate state matters. The arena cannot be reclaimed
  until the worker publishes EXITED.

The gate supports this one trusted fixture. It provides no isolation,
relocation, VFS bindings for Go, extra Go OS threads or forced preemption.
A CPU-bound goroutine without explicit handoffs can starve the OS on core 0
or delay cancellation indefinitely in resident mode. A worker exception
still triggers the kernel's fatal fault path. The probe polls for foreground Ctrl+C. Process stop signals cancel
owned residents and process teardown waits for their exit.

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
