# kernel (kernel/**, drivers/pv/**)

Scheduler, IRQs, time and timers, heap, console, panic screen, HAL dispatch, PV core.
Contracts: `include/cz/kernel.h`, `mem.h`, `hal.h`, `pv_guest.h` (all changes additive).

## Files
| File | What |
|---|---|
| `kernel/arch/boot.S`, `vectors.S` | EL2/EL3 -> EL1, vectors, IRQ entry (GP+FP saved on SP_EL1), `cz_arch_switch` |
| `kernel/arch/mmu.c` | identity map (2 MiB blocks, page 0 unmapped), `cz_mmu_apply_layout()`, cache maintenance |
| `kernel/arch/exceptions.c` | register dump + FP backtrace, panic "CPU exception ... NULL pointer access ..." |
| `kernel/core/sched.c` | cooperative scheduler, wait queues, mutex (priority inheritance), semaphore, join, stack canaries, stats, `cz_thread_set_prio` |
| `kernel/core/pool.c` | worker pool (`include/cz/pool.h`): jobs, ready queue, dependencies. No hardware access; `smp_priv.h` lists what it needs |
| `kernel/core/smp.c` | cores 1-3: start, sleep and wake-up, the pool lock, faults |
| `kernel/core/proc.c` | processes (`include/cz/proc.h`): PID table, life cycle, signals, handles, atexit, tracked memory; `sched_priv.h` is its private interface to the scheduler |
| `kernel/core/port.c` | message ports (`include/cz/port.h`): calls, one-way messages and published state between threads and processes, by name |
| `kernel/core/time.c` | generic timer (CNTV), exact tick<->us conversion, IRQ-safe software timers, wall clock (`cz_wallclock` seconds; `cz_wallclock_us` / `cz_wallclock_set_us` keep the sub-second part, for clocks that show seconds) |
| `kernel/core/irq.c` | BCM2835/2836 interrupt controller, per-IRQ counters |
| `kernel/core/console.c` | console UART (IRQ RX ring, buffered TX), PV console mirror, log ring, `cz_panic` |
| `kernel/core/panic.c` | panic screen with an original built-in 5x7 font |
| `kernel/core/platform.c` | platform detection + ARM RAM size (mailbox tags 0x00010002 / 0x00010005) |
| `kernel/core/dtb.c` | firmware DTB (x0) `/chosen` rng-seed + kaslr-seed -> `cz_random_add_entropy` (weak) |
| `kernel/core/main.c` | boot sequence, init calls |
| `kernel/core/selftest.c` | `-D CZ_SELFTEST` (+ `_CANARY`, `_PANIC`, `_CONSOLE`, `_POOL_FAULT=N` variants) |
| `kernel/mm/heap.c` | TLSF allocator (main heap with up to 3 pools + DMA pool), `cz_heap_check` |
| `kernel/hal/hal.c` | display/input/audio/blockdev/battery/RTC dispatch, panic flush |
| `drivers/pv/pv.c` | PV attach, 10 ms poll timer, pollers, idle_permille, SPSC byte rings |
| `tests/host/kernel/` | `run.sh` (all QEMU variants), `panic_screen.py`, `mkdtb.py` |

## Memory map (physical == virtual)
| Range | Hardware (`gpu_mem=64`: ARM RAM 448 MiB) | QEMU / emulator (ARM RAM 448 MiB) |
|---|---|---|
| `0x0000_0000-0x0000_1000` | unmapped (NULL / unresolved-symbol trap); holds the firmware armstub8, the spin tables of the parked cores 1-3 (0xd8-0xf0) and, without a DTB, ATAGs at 0x100 | same |
| `0x0000_1000-0x0008_0000` | unused (cacheable, nothing allocated here) | same |
| `0x0008_0000-__image_end` | kernel image, 4x64 KiB boot stacks (`+0` worker cores 1-3, 40 KiB each; `+0x20000` init thread, `+0x30000` exception stack), page tables | same |
| `__heap_start-0x1A00_0000` | main heap pool 1 (cacheable) | same |
| `0x1A00_0000-0x1B00_0000` | DMA pool 16 MiB (`cz_dma_alloc`, non-cacheable) | same |
| `0x1B00_0000-RAM end` | main heap pool 2 (cacheable; 16 MiB with gpu_mem=64) | `0x1B00_0000-0x1C00_0000` PV window (NC) |
| `RAM end-0x2000_0000` | VideoCore RAM: **unmapped** (never Normal memory) | VideoCore RAM (NC; soc self test only) |
| `0x2000_0000-0x3F00_0000` | unmapped (no RAM: stray pointers fault) | same |
| `0x3F00_0000-0x4000_0000` | SoC peripherals (Device-nGnRnE) | same |
| `0x4000_0000-0x4020_0000` | ARM local peripherals (Device) | same |

RAM size comes from the firmware mailbox (tag 0x00010005) at boot; `cz_mem_layout()` returns the
result. The DMA pool is fixed at `CZ_DMA_BASE` (board.h), so the kernel panics early with a clear
message if ARM RAM ends below it (`gpu_mem` too large). On hardware the area above the DMA pool is
remapped cacheable and added to the heap (2 MiB granularity).

## Scheduler / sync (what changed and why)
* `cz_wait_event()` evaluates `cond` with IRQs masked and sleeps atomically: no lost wakeup when an
  IRQ handler sets the condition between check and sleep (the old macro had that race); us
  deadlines; timeout evaluated once. New `cz_waitq_wait_until(wq, deadline_us)`. Raw
  `cz_waitq_wait()` callers must mask IRQs around check+wait themselves (`cz_input_get`, sem,
  console and timers do).
* Mutex: FIFO hand-off on unlock (no barging/starvation); unlock by a non-owner panics.
* Priority inheritance (2026-12-21): a thread blocked in `cz_mutex_lock` raises the owner's
  effective priority to its own, following the chain of owners that are themselves blocked on a
  mutex (8 deep). Each thread keeps the list of mutexes it holds (`cz_mutex_t.owned_node`), so on
  unlock its priority drops to the highest waiter of the mutexes it still holds, or to its base
  priority; the new owner inherits the remaining waiters. Unlock still does not switch threads.
  Why: `vfs_lock` is one global mutex held across SD I/O, and LOW threads (settings, diag, and
  background jobs) take it; without inheritance a NORMAL thread that keeps the CPU blocks the HIGH
  player behind a LOW lock holder (the self test measures 400 ms without, 18 ms with).
  Semaphores and wait queues have no owner and no inheritance.
* `cz_thread_set_prio(t, p)` sets the base priority (a ready thread moves queue);
  `cz_thread_get_prio` returns the effective one; `cz_thread_info_t` has `base_prio` and `pid`.
* A thread created by a thread of a process never gets a higher priority than its creator's base
  priority: a command in a LOW background job that starts a NORMAL worker (MicroPython does) gets a
  LOW one. Threads of the kernel (PID 0) keep the priority they ask for.
* At a scheduling point the oldest ready queue head waiting at least 16 ms can run
  ahead of NORMAL or HIGH. REALTIME retains strict priority. Both `cz_should_yield()`
  and `cz_yield()` consider overdue work. This is cooperative, so a long operation
  without a yield can exceed 16 ms. `cores` shows maximum completed ready waits.
* With `CZ_POOL_RESIDENT` each resident keeps its stack on one worker until exit.
  Admission leaves at least one online worker for ordinary pool units. `cores`
  counts running time in busy and shows queued, waiting and paused time separately.
  INT, TERM and KILL cancel all residents of the target process. Queued work exits
  immediately. Running work checks the mailbox at safe points. Owners must still
  wait for EXITED before freeing memory, even after a signal or timeout. Process
  teardown drains any remaining workers before releasing tracked memory. The G4
  build adds a safe point every 256 parser nextToken calls in a private source copy.
  The fixed-address Go image remains single-instance.
* Processes (`kernel/core/proc.c`, design in docs/MULTITASKING.md): a thread created by a thread of
  a process belongs to that process; `cz_proc_spawn` starts one with its own main thread. When main
  returns, the others get CZ_SIGKILL and are waited for, then atexit functions, handles and tracked
  memory (`cz_proc_malloc`, 48-byte header) are released on the main thread. Signals are flags plus
  a wake (`cz_proc_sleep_ms`, notify semaphore); nothing is destroyed by force: a process that
  ignores KILL for 5 s is shown as unresponsive. Zombies are kept until `cz_proc_wait` (16 at most;
  `CZ_PROC_F_AUTOREAP` keeps none). 32 processes, 64 handles each.
  `cz_sem_wait`: one masked loop, re-checks the count after a timeout, us precision.
* Exit/join: exited threads' stacks are freed by the next thread that runs; their TCBs stay in a
  32-entry graveyard so a late `cz_thread_join(t)` cannot match a new thread reusing the allocation
  (TLSF reuses LIFO; the old code could hang there). `join(self)` warns instead of deadlocking.
* Stack canaries: 64 bytes at the bottom of every stack (threads, init thread, exception stack),
  checked at every switch-out and every `cz_yield()`; `cz_stack_check()` checks all threads.
  Panic: `stack overflow in thread '<name>' (stack N bytes at P)`.
* `cz_yield()` fast path: no switch if nothing of equal/higher priority is ready.
* Blocking from IRQ context panics with a clear message; sleep deadlines saturate.
* Stats: `cz_sched_stats()` (uptime, idle, ctx switches, IRQs, timer wakeups, load, threads,
  console drops), `cz_cpu_load()` (busy permille over the last >=1 s window), `cz_irq_count()`,
  `cz_irq_total()`, `cz_ctx_switches()`. `cz_thread_list()` scans stacks with IRQs enabled.

## Message ports
A resident service creates a port; clients in any process need only its name (`include/cz/port.h`).

* **Call**: `cz_port_call()` sends a request and sleeps until `cz_port_reply()`. The service may answer
  later and in any order. **Send** is one-way. **Publish / watch** share a state: a watcher sleeps until the
  state differs from the one it saw, and skips what it missed.
* **Copied, not shared.** Memory of a process is freed when it ends, so pointers do not go through a port
  (64 KiB per message at most). Hand over large data with an agreement of your own.
* **Nobody waits for ever for a dead partner.** A port is a handle of its process; when that ends, calls and
  watches return `-CZ_ECLOSED`. A killed or timed-out caller takes its request back. `cz_proc_kill()` wakes a
  thread that waits on a port (`cz__port_signal()`), so such a service needs no polling to be stoppable.
* **Limits.** No priority inheritance: a HIGH caller waits as long as a LOW service needs. A thread that
  calls its own port waits until the timeout. One thread waits on one port at a time, so an app's event loop
  needs a helper thread to watch a port (or `timeout_ms` 0 on a tick). No access control: any process may
  call any port. Pool units may not use ports.
* **Cost on the device**: 3.2 us for a call and its answer with 16 bytes, 7.2 us with 4 KiB each way; a waiting
  service has no timer wake-ups.

`port demo &` is a small service to try it with; `port` lists the ports. Tests: self test `test_port` (60
services killed under callers and watchers), `-k port`, `tests/device/port.czb`.

## Worker pool (cores 1-3)
The kernel is written for one core: "no preemption" and "IRQs masked" are its locks. So the other
cores do not run threads. They run **units**, pure functions, for a thread that waits in
`cz_pool_run()`; the contract is in `include/cz/pool.h`.

* **Scheduling.** One queue of ready units per job. Each free core takes the next unit; the calling
  thread takes units on core 0 as well and yields after each. Between jobs, the workers take the
  highest caller priority first and alternate between equals. `cores` limits a job. Nothing is
  preempted, so a more urgent job waits for the end of the current units.
* **Why one shared queue.** For uneven or dependent units a fixed split per core is much worse
  (`heavy`: x1.13 instead of x3.88 at best for `wave` on 4 cores), and at 0.2-5 ms per unit one
  lock is not a bottleneck.
* **Start.** At the first job that wants more than one core. `cz_mmu_release_cores()` maps page 0
  for the write to the firmware's spin table and unmaps it again; `cz_secondary_start` (boot.S) goes
  to EL1 and uses core 0's page tables. If a core does not answer within 100 ms, the pool logs a
  warning and works without it.
* **Sleep.** WFI, no timer. Wake-up is mailbox 0 of the core (BCM2836 local peripherals), which
  ends WFI although the workers keep IRQs masked. Core 0 gets it as interrupt 100
  (`CZ_IRQ_LOCAL_MBOX0`), only when a waiting caller has something to do.
* **Misuse and faults panic**, reported by core 0 with the worker's registers and backtrace:
  exceptions; a kernel call from a unit (`cz_irq_save()` executes BRK on any core but 0; LR is the
  caller); a unit that overflows its stack (canary, checked after each unit). A unit that never
  returns blocks its caller for ever, and nothing else.
* **Units over 5 ms** (`CZ_POOL_UNIT_US`) are counted; `cores` shows the count and the longest unit. When
  such a job ends, core 0 logs a warning with the unit function's address (`tools/symbolize.py`), at
  most one line per 10 s. Nothing interrupts the unit, and one that never returns is not reported.
* **CPU clock.** The governor looks at core 0's idle time only. The caller works too, so the clock
  goes up as for any load; during long stretches where only one unit is ready, core 0 may look idle.
* **Cancellation.** When the caller detects cancellation after a unit, it reacquires the pool
  lock without yielding first. Once the stop flag is set, no further units can start. Workers
  finish any units they already took before the caller returns.
* **Quiet jobs** (`spec.quiet`) are for background work nobody waits for. The caller sleeps instead of
  running units, up to 3 workers do the work (`cores`; 0 = 3), and workers prefer the units of any other
  job. Core 0 stays idle, so the governor leaves the clock at 600 MHz. Measured (HW_BRINGUP run 31):
  core 0 busy 0.1 %, foreground compute unchanged, and a normal job on 4 cores next to a quiet one on 3
  workers still gets x3.98. What a quiet job cannot hide is memory traffic: next to a quiet `mem`, a
  foreground `mem` takes 1.9 times as long, `compile` 1.05 times: use `cores = 1` for such work.
  On battery (run 32) a quiet pass costs 76 mJ on top of idling, 85 mJ at full speed on 4 cores and 86 mJ
  on core 0 alone. Idling costs 583 mW (WiFi on, display off), so over a longer time the total differs by
  a few per cent only: choose quiet for a cool device and a free core 0, not for battery life. Started
  cores add nothing measurable to the idle current.
  Make it one job with many units: between jobs the caller needs core 0, and a low-priority thread does
  not get it while the foreground is busy. `cancelled` is asked every 250 ms.
* **Memory-bound work does not get faster.** On the device one core already uses all the DRAM bandwidth
  that `heavy mem` can get (about 1.8 GB/s): x1.07 on 2 cores, x1.01 on 4, with four times the CPU
  time. Pass a small `cores` for copies and fills; work that stays in the caches gets x3.9-4.0.
* A unit that needs scratch memory takes it per core: `cz_pool_core()` is 0-3 and stays the same until
  the unit returns.
* `top`, `ps` and `cz_cpu_load()` show core 0 only; `cz_pool_stats()` / `cores` show the workers.

## Time
* tick->us uses a 64.64 multiplier rounded up and us->ticks rounds up, so a CNTV interrupt always
  finds its deadline expired. The old 32-bit fraction drifted ~36 us/hour relative to the exact
  inverse, producing growing re-arm IRQ storms at every wakeup.
* Software timers: IRQ-safe start/stop, us deadlines, callbacks run in the "timer" thread (HIGH)
  with IRQs enabled; fn/arg are copied before the call (callbacks may free/restart their timer).

## Console
* QEMU/emulator: PL011 (115200 8N1, FIFO); hardware: mini UART, divisor from the measured core
  clock (mailbox). IRQ 57 resp. AUX 29 (handler checks `AUX_IRQ` bit 0).
* RX: IRQ-driven (RX + RX-timeout interrupts) into a 4 KiB ring. The PL011 interrupt is
  acknowledged *before* the FIFO is drained (QEMU raises RX only on the empty->non-empty edge;
  ack-after-drain lost interrupts and stalled input after 16 bytes) and readers poll the FIFO once
  before sleeping as a safety net. `cz_console_read(buf, n, timeout_ms)` -> bytes (>0),
  0 = timeout, <0 error; `cz_console_getc()`, `cz_console_rx_avail()`.
* TX: 16 KiB ring drained by the TX interrupt. `cz_console_write/putc` (and libc printf) block
  (yield) only when the ring is full and the caller is a thread with IRQs enabled; otherwise they
  poll. `cz_log` never blocks: when the ring is full the console copy is dropped (dmesg keeps it)
  and `[console: N bytes dropped]` is printed later. `cz_printk` polls. `cz_console_flush(ms)`.
* Emulator: if the host advertises `CZPV_F_CONSOLE`, all output is mirrored into the PV `g2h`
  ring (dropped when full) and `h2g` bytes are polled every 10 ms into the RX ring. The guest sets
  both ring `size` fields to `CZPV_CON_RING_BYTES` if they are 0.
* Hardware note: the mini UART RX FIFO holds 8 bytes (~0.7 ms at 115200). Code that keeps IRQs
  masked longer than that (busy polling inside `cz_irq_save`) loses console input.

## Panic
`cz_panic()`: IRQs masked, console switched to polled mode (pending TX flushed first), message +
thread + uptime on serial and in dmesg, PV `guest_state = CZPV_STATE_PANIC`, panic screen (red
header, uptime, wrapped message, thread, dmesg tail) via `cz_display_ops_t.flush_polled` (new
optional op) or, in the emulator, the PV flush. Nested panics print the raw format and halt.
CPU exceptions panic with type, PC and FAR ("NULL pointer access", "call through NULL /
unresolved symbol"). The system then halts in WFI.

## Heap (TLSF)
O(1) malloc/free/memalign, 22x32 size classes, immediate coalescing, 32-byte alignment and header,
memalign without waste (the leading gap becomes a free block), in-place realloc growth into a free
neighbour. Checks: double free, foreign pointer and clobbered next header (overrun) panic with the
address; `cz_heap_check()` validates headers, physical chain, coalescing, free lists, bitmaps and
the used counter (debug tool: walks every block with IRQs masked). Operations mask IRQs briefly.
New: `cz_dma_stats`, `cz_malloc_usable_size`, `cz_mem_layout`.
Benchmark (QEMU TCG, 40000 random ops): TLSF ~250 ns/op vs old first-fit ~160 ns/op average; the
difference is the IRQ mask/restore pair, which costs ~85 ns under TCG only (a few cycles on the
A53). QEMU timing jitter dominates worst-case numbers, so the O(1) bound is not demonstrable there.

## Battery / idle
* No periodic tick: with nothing scheduled the CNTV timer is switched off and core 0 sits in WFI.
  Measured (plain QEMU, kernel-only build): 1 timer wakeup and 1 IRQ during a 1 s sleep, 99.9 %
  idle, 0 context switches. In the emulator the PV poll adds 100 wakeups/s (99.4 % idle).
* Cores 1-3 are not released before the first pool job, and sleep in WFI between jobs. Before: QMP `info registers -a` shows them at PC 0x310 in EL2 (spin-table
  WFE stub) while core 0 is at the instruction after `wfi` in `idle_wait`.
* Wakeup precision: 0-22 us late when the CPU is busy; 0.1-2.6 ms (rarely ~10 ms) when idle under
  QEMU on macOS - QEMU waking a halted vCPU with host timer slack, not the kernel.

## Testing
```
tests/host/kernel/run.sh                 # variants full, min, console, canary, panic, fault1-4
python3 tools/build.py -B build/kernel -j4 -D CZ_SELFTEST
python3 tools/emu/czrun.py -k build/kernel/kernel8.img --expect "SELFTEST PASSED"
python3 tests/host/kernel/mkdtb.py build/kernel/test.dtb      # DTB entropy path
python3 tools/emu/czrun.py -k build/kernel/plain/kernel8.img --expect "boot entropy" \
        --qemu-arg=-dtb --qemu-arg=build/kernel/test.dtb
```
The self test covers: sleep/waitq/sem/periodic timer, wakeup precision, 123x thread
create/exit/join (+ batch, late join after reuse, leak check), 4-thread mutex contention with
yields inside the critical section, recursion/trylock, sem timeouts/counts, `cz_wait_event`,
64 timers (cancel, re-arm, lateness), 200 system-timer IRQ -> semaphore wakeups, 30000-op heap
stress (malloc/memalign/realloc/free with pattern checks + `cz_heap_check`), DMA pool, allocator
benchmark, statistics/layout, 1 s idle measurement, priority inheritance (LOW holder + NORMAL
spinner + HIGH waiter: HIGH must get the mutex in < 100 ms; a 3-thread chain must boost the LOW
holder to HIGH; set/get prio), processes (240 spawn/kill/wait with a helper thread, 2 handles,
atexit and leaked tracked memory: all released, heap unchanged over the last 200; mem_limit;
`cz_proc_exit` from a second thread; zombie cap; AUTOREAP). Variants: canary trip (`stack overflow in
thread 'canary'` + panic screen PNG), deliberate panic (PV state PANIC + PNG), console (22 KB TX
burst with an emulated 8-byte FIFO: TX-IRQ drain + blocked writer, all 400 lines in order; RX via
czrun `serial`). The isolated variants `--skip` all non-kernel modules so other agents' work in
progress cannot break them. Also verified manually: shell over serial (`free`, `ps`, `dmesg`),
30 back-to-back serial lines, a 66-char line right after boot with the SD card attached.
Note: `tools/build.py` only rebuilds on mtime, so use one build directory per `-D` set.

Worker pool: `sh tests/host/pool/run.sh` runs `pool.c` with pthreads as cores under
ThreadSanitizer and ASan/UBSan (random job shapes from six threads, cancel, dependency cycle, a
missing core). The self test runs two jobs at once on the real `smp.c`; the variants `fault1`-`fault4`
check that each kind of fault on a worker panics. `-k heavy` tests it with real work.

## Hardware-only / untested
Worker cores: run on the device (`tests/device/cores.czb`, HW_BRINGUP run 30): start, digests, job
limits, competing jobs, kill, sleep. Open: the current draw of four busy cores, long full load, and
panics from a worker on the device.
Mini UART IRQ path (AUX IER bits, TX interrupt), core-clock baud computation, heap pool 2 above
the DMA pool and its cacheable remap, the RAM-size sanity panic, `flush_polled` on the ST7789
(display agent), DTB entropy with the real firmware.

## Known limitations / TODO
* Cooperative only: a thread that never blocks/yields starves everything (by design).
* FPCR/FPSR are not part of the thread context (only d8-d15); do not change rounding modes.
* Graveyard depth 32: joining a thread that exited more than 32 thread exits ago is undefined.
* The panic screen is drawn only if the display backend provides `flush_polled` (hardware) or
  in the emulator. After a panic the system halts (no automatic reboot/watchdog).

## Hardware bring-up checklist (review 2026-12-19)
Checked against raspberrypi/documentation (config_txt, legacy_config_txt, revision-codes, UART
configuration), raspberrypi/tools armstub8.S, bcm2837.dtsi / bcm283x.dtsi, the BCM2835 ARM
Peripherals + errata, the Cortex-A53 TRM and the ARM ARM.

**Fixed in this review**
* `config/config.txt`: now selects the full VPU firmware explicitly (`start_x=1`, `gpu_mem=64` -
  H.264 and the VCHIQ transport need it, see docs/modules/vc.md). It never uses
  `start_file=start_cd.elf` / `fixup_file=fixup_cd.dat`: the firmware docs state that selecting the
  cut-down firmware that way makes the board fail to boot. `kernel_address=0x80000` is documented as
  required (the firmware default for 64-bit kernels is 0x200000; our image is position dependent).
* DMA cache coherency (drivers/soc `soc_is_cacheable`): on hardware heap pool 2 (0x1B000000-0x1F000000)
  is cacheable and TLSF serves large blocks from it first, but SPI DMA and `cz_dma_memcpy` treated
  every address >= 0x1A000000 as uncached and skipped the clean/invalidate (LCD garbage / corrupted
  copies on hardware only). Now only the DMA pool counts as uncached.
* MMU: break-before-make when `cz_mmu_apply_layout()` changes a live block's memory type; VideoCore
  RAM above the ARM split is unmapped on hardware; DMA pool / PV / VC blocks are execute-never; the
  page tables (written with the MMU off) are invalidated by VA before the cacheable walker uses them.
* Early mailbox: waits on the ARM->VC mailbox status (`MAIL1_STA`, 0xB8B8) instead of mailbox 0's;
  the early buffers own a full 64-byte cache line.
* Console: GPIO15 (mini UART RX) gets a pull-up (reset default is pull-down: an unconnected console
  pad would read as a permanent break -> junk bytes and an RX interrupt storm that keeps the CPU out
  of WFI). `cz_time_init()` now runs before `cz_console_init()` so the GPPUD delays work.

**Verified, no change needed**
* Entry: firmware armstub8 enters `_start` at EL2 on core 0 with x0 = DTB pointer (0 without a DTB),
  CNTFRQ = 19.2 MHz, local timer prescaler 1:1, SMPEN set, cores 1-3 in WFE on the spin table.
  EL2->EL1: HCR_EL2.RW, CNTHCTL_EL2 EL1PCTEN/EL1PCEN, CNTVOFF_EL2 = 0, CPTR_EL2.TFP = 0, SCTLR_EL1
  RES1 only, CPACR_EL1.FPEN before any C code, VBAR_EL1 2 KiB aligned.
* Nothing is placed below 0x80000: heap from `__heap_start`, stacks/page tables inside the image.
  Page 0 is needed again only for the spin table (`cz_mmu_release_cores()`). A SEV only makes cores 1-3 re-read a zero spin entry.
* Timer IRQ: CNTV -> core 0 via 0x40000040 bit 3, source 0x40000060 bit 3; GPU IRQs routed to core 0
  (0x4000000C = 0), GPU pending via source bit 8. FIQ unused and masked.
* RAM: with `gpu_mem=64` a 512 MB part reports ARM 0x0-0x1C000000; the DMA pool (0x1A000000) and
  heap pool 2 fit; a smaller split panics early with a clear message.
* QEMU detection is an exact-match allow-list (0x9020e0 / 0xa02082 / 0xa22082). A CM0 reports type
  0x1b (e.g. 0x9021b0); a failed mailbox (rev 0) also means hardware.

**Open (outside this scope, see docs/requests/review-core.md)**
* tools/build.py does not pass `-mfix-cortex-a53-843419` (link-time veneer for A53 erratum 843419,
  always on in Linux arm64); the compiler default does not reach `ld`. QEMU cannot show it.

**Check first on the real board**
1. Serial console on GPIO14/15 at 115200: the banner must say `platform: Cardputer Zero (hardware)`
   and `RAM 448 MiB, heap ~429 MiB, DMA pool 16 MiB` (pool 1 ~413 + pool 2 16). No output at all: check
   the SD card has `start_x.elf` + `fixup_x.dat`, and that `config.txt` has `kernel_address=0x80000`
   and `start_x=1`.
2. `hwinfo`: board `Pi CM0 (type 0x1b)`, `memory ARM 0x00000000-0x1f000000`, `core 250.0 MHz`.
   A different core clock means the console baud is still right (computed at boot) but SPI/I2C
   rates shift; fix config.txt.
3. `dmesg | grep "boot entropy"`: only appears if a DTB is ever added (none is shipped).
4. `power` / `uptime`: idle should be > 95 % with nothing running (an RX interrupt storm or a
   stuck level IRQ shows up as low idle and a high IRQ count in `ps`/`top`).
5. Watchdog `reboot` returns to the banner; `poweroff` halts (firmware halt partition 63).

