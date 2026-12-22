# TamaGo on CardputerOS (G1–G3.5)

This is a QEMU-only test of a single ARM64 Go runtime sharing the kernel's
address space. No Go toolchain is needed for normal builds. No upstream
runtime source is vendored. Use the official [TamaGo 1.27.5 release](https://github.com/usbarmory/tamago-go/releases/tag/tamago-go1.27.5)
for Linux amd64. Its archive SHA-256 is
`b00faf20f962e336f638afa0ceff488867462f9cc0b2058d7a74f34e2a554deb`.
The compiler must be explicitly installed and approved for host use.
The test runs the generated code only inside the CardputerOS emulator.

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
  The kernel stores only the expected digest, size and entry point.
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
* `goprobe cancel` sends cancellation after resume. `goprobe parked` sends
  cancellation while paused. Both require exit 130 before the full workload
  completes. The test then runs the normal path again and verifies the heap.
* Core 0 services random data requests and timer deadlines. Text is bounded
  and printed by the owner after exit. During computation a local mailbox IRQ
  increments a counter on the worker's exception stack. Normal checkpoints
  only inspect this counter. While parked the worker masks IRQs and checks
  state under the pool lock before WFI. A pending mailbox wakes it directly,
  so the IRQ count need not equal the number of signals.
* The pool admits one resident with at least two online workers. Core 0
  waits for sequence changes. Signals set durable state, so repeated pause
  and resume requests can merge. Wait for the paused acknowledgement before
  resuming if the intermediate state matters. The arena cannot be reclaimed
  until the worker publishes EXITED.

The gate supports this one trusted fixture. It provides no isolation,
relocation, VFS bindings for Go, extra Go OS threads or forced preemption.
A CPU-bound goroutine without explicit handoffs can starve the OS on core 0
or delay cancellation indefinitely in resident mode. A worker exception
still triggers the kernel's fatal fault path. The probe tests cancellation
through the resident API, without wiring shell kill to that API.
The tsgo parser and compiler have not been linked yet. For G4, measure
the longest interval without a handoff during parsing and GC, and peak
arena usage before selecting a scheduling or memory policy.
