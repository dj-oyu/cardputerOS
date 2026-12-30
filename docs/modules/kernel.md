# kernel (kernel/**, drivers/pv/**)

Scheduler, IRQs, time and timers, heap, console, panic screen, HAL dispatch, PV core.
Contracts: `include/cz/kernel.h`, `mem.h`, `hal.h`, `pv_guest.h` (all changes additive).

## Files
| File | What |
|---|---|
| `kernel/arch/boot.S`, `vectors.S` | EL2/EL3 -> EL1, vectors, IRQ entry (GP+FP saved on SP_EL1), `cz_arch_switch` |
| `kernel/arch/mmu.c` | identity map (2 MiB blocks, page 0 unmapped; the kernel image in 4 KiB pages: code read-only and executable, constants read-only, everything else never executable; other memory may be made executable, see "Code outside the image"), `cz_mmu_apply_layout()`, cache maintenance |
| `kernel/arch/exceptions.c` | register dump + FP backtrace, panic "CPU exception ... NULL pointer access ..."; EL1 only: faults of ELF apps go to services/elf ([elf.md](elf.md)) |
| `kernel/arch/uspace.c` | user address spaces and EL0 (`include/cz/uspace.h`, see "EL0") |
| `kernel/core/sched.c` | cooperative scheduler, wait queues, mutex (priority inheritance), semaphore, join, stack canaries, stats, `cz_thread_set_prio` |
| `kernel/core/runq.h` | the part of it that decides: ready queues, wait queues, sleepers, mutexes and the priorities they lend, who is next. Nothing of the machine, so `tests/host/sched` runs it on a PC |
| `kernel/core/smp.c`, `kernel/arch/smp_entry.S` | cores 1-3 as compute workers (`include/cz/smp.h`, see "Worker cores"), shell command `cores` |
| `kernel/core/resident.c`, `smp_lend.h` | lends worker cores to long computations (`include/cz/resident.h`) |
| `kernel/core/away.c` | a thread whose computation goes to another core: `cz_away()`, and the EL0 part of ELF apps (`include/cz/away.h`, `uspace.h`) |
| `kernel/core/proc.c` | processes (`include/cz/proc.h`): PID table, life cycle, signals, handles, atexit, tracked memory; `sched_priv.h` is its private interface to the scheduler |
| `kernel/core/port.c` | message ports (`include/cz/port.h`): calls, one-way messages and published state between threads and processes, by name |
| `kernel/core/time.c` | generic timer (CNTV), exact tick<->us conversion, IRQ-safe software timers, wall clock (`cz_wallclock` seconds; `cz_wallclock_us` / `cz_wallclock_set_us` keep the sub-second part, for clocks that show seconds) |
| `kernel/core/irq.c` | BCM2835/2836 interrupt controller, per-IRQ counters |
| `kernel/core/console.c` | console UART (IRQ RX ring, buffered TX), PV console mirror, log ring, `cz_panic` |
| `kernel/core/panic.c` | panic screen with an original built-in 5x7 font |
| `kernel/core/platform.c` | platform detection + ARM RAM size (mailbox tags 0x00010002 / 0x00010005) |
| `kernel/core/dtb.c` | firmware DTB (x0) `/chosen` rng-seed + kaslr-seed -> `cz_random_add_entropy` (weak) |
| `kernel/core/main.c` | boot sequence, clearing `.bss`, init calls |
| `kernel/core/selftest.c` | `-D CZ_SELFTEST` (+ `_CANARY`, `_PANIC`, `_CONSOLE` variants) |
| `kernel/core/stallcheck.c` | `-D CZ_STALLCHECK`: FIQ watchdog for hangs that leave nothing behind (see "Stall check") |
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

## Changing the scheduler

`formal/side/Sched.lean` says what the deciding part (`runq.h`) has to do: with the same past, who is ready, who runs next, who gets a mutex and which priority everybody
has, when the timer rings. Two tests compare every step with it: `tests/host/sched/run.sh` (random calls, seconds; it also breaks `runq.h` in 32 ways that must be
noticed) and `boot.selftest` (what the real kernel did since the boot, the first 16384 steps). Without `lean` both only run (formal/side/README.md).

* The same behaviour, written differently: change `runq.h`, run the host test. It names the first step that differs.
* Another choice of who is next: change the policy `today` in `SchedNow.lean` first. The laws (`SchedSafety`, `SchedLock`) hold for every policy that chooses a ready thread
  and chooses nobody only if none is ready, so they need no change. See the host test fail, then change `runq.h`.
* Another law: `Sched.lean`, and its proofs.
* The steps are what the code says about itself. So now and then (every 1024 steps in the kernel) the trace also has the real queues, priorities, deadlines and mutexes
  (`look_...` in `runq.h`), and they must be those of the specification.
* Speed: `sched bench` (at a fixed clock: `power policy performance`; numbers of the device in docs/HW_BRINGUP.md), and `tests/device/callbench.c` for apps at EL0.
* On the device: build with `-D CZ_SCHED_TRACE=2097152` (steps, 16 bytes each, from the boot on until the buffer is full), use it, then `schedtrace FILE`; put
  each step on a line of its own (`tr ';' '\n'`) and run `sh formal/side/check.sh sched FILE`. Last done 2026-12-29 (docs/HW_BRINGUP.md).
* Not compared: when `cz_thread_user_resched()`
  stops a thread, switching, stacks, the masking of IRQs, `cz_should_yield()` in the kernel (only on the host), speed.
* Priorities are passed on along 8 owners (`PI_CHAIN_MAX`); proved is that they are right while no chain has been longer.
* `cz_thread_abort()` does not end the wait for a mutex. It did, and if the owner unlocked before the thread was back in the queue, the thread waited
  for a mutex that nobody had. No caller got there: all of them allow it only around a wait on a queue (`cz_thread_set_intr()`).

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
* `cz_thread_create()` makes a thread of the kernel (PID 0) with the priority it asks for, also when a
  background job is the first to use a service. `cz_proc_thread_create()` makes a helper thread of the
  caller's process, which never gets a higher priority than its creator's base priority: MicroPython's
  NORMAL worker is a LOW one in a LOW background job.
* At a scheduling point the oldest ready queue head waiting at least 16 ms can run
  ahead of NORMAL or HIGH, but no hog (see the guard). REALTIME retains strict priority. Both `cz_should_yield()`
  and `cz_yield()` consider overdue work. This is cooperative, so a long operation
  without a yield can exceed 16 ms. With `-D CZ_OXIDE_METRICS`, `tcpretry` shows the longest ready waits.
* A hog inherits nothing: the other threads of its app wait for the mutex it holds at EL0 (`p->run`), and would lend it
  their priority over the rest of the system.

## Worker cores (`kernel/core/smp.c`)
The kernel locks by masking the IRQs of core 0, so all of it stays there, but for the heap, which has a lock of its own. Cores 1-3 compute. Which call for what:

| | For | Cores | Stops |
|---|---|---|---|
| `cz_parallel_for(n, fn, arg)` | something that can be cut into items; the thread takes items too | all that are free | after its item |
| `cz_offload(fn, arg)` | one function of up to 100 ms (a signature); the thread waits | 1 | when done |
| `cz_away(fn, arg, stack)` | a long computation (a picture) | 1, two for all such together | at each `cz_breathe()` |
| `cz_away_run()` | the same with calls to core 0 in between, and a stop anywhere (the renderer) | 1 | anywhere in its code |
| `cz_res_start_in()` | what has no thread to go home to, or waits for a core (`Worker`, the compiler) | 1 | at its checkpoints |

ELF apps go there by themselves ([elf.md](elf.md), "Cores").
* **Start.** At the first use, not at a fixed point of the boot: without a monitor at a fractional scale (whose first frame
  already uses them) a boot does not depend on them. Core 0 writes the entry into the firmware's
  spin table and sends an event; each core drops to EL1, takes over core 0's page tables and waits in WFI with all interrupts masked.
* **Hand-over.** Core 0 rings a worker's local mailbox, whose masked interrupt ends the WFI. Items are taken from an atomic
  counter. The last worker to finish rings core 0's mailbox (`CZ_IRQ_LOCAL_MBOX0`), which wakes the caller. No polling.
* **Several at a time.** The jobs are in a queue; a worker that is free joins the one with the fewest cores. If there is no worker to be had, the caller does all of
  it, so none of the calls can fail. Rules and proofs: `formal/side/Jobs.lean` (nobody uses a job that is gone, no core that is allowed sleeps beside an open job).
* **Rules for items** (`include/cz/smp.h`): memory, arithmetic, `cz_malloc`/`cz_free`. `cz_yield`, everything that blocks and
  `cz_log` panic by name on a worker. In a kernel with `-D CZ_SELFTEST` or `-D CZ_CORECHECK` so does everything that masks IRQs to lock, which finds the
  rest: use one after a change to code that runs there. Scratch memory needs a copy per core.
* **Faults.** An exception or a panic on a worker is handed to core 0, which panics with it (`core 2: CPU exception ...`),
  so the screen, the record and the restart work as always. An item that runs for 10 s panics (`core 2 hung: item 5 of 0x...`;
  resolve the address with `tools/symbolize.py`).
* **Stacks**: 32 KiB for items and 8 KiB for exceptions per core, in the unused half of the boot stacks, with a canary.
* **Users**: the camera's ISP, the HDMI shrinker, the arithmetic of TLS handshakes (`cz_offload`), pictures of the music and file apps (`cz_away`), the Web app. Limits: [power.md](power.md).
* `cores` shows items, busy time and wakeups per core, and who waited for one; `cores bench` checks results and speed on 1-4 cores; `cores load
  CORES S` keeps them busy to measure the current; `cores test fault|memory|yield|hang` panics on purpose.
* Tests: `run_all.py -k cores`, `test_smp` in the self test. On the device (run 47): started in 113 us, a hand-over
  takes about 2 us, computing is 3.98 times faster on 4 cores. Copying memory is not faster at all: one core already fills
  the memory bus, so share arithmetic, not `memcpy`. A fault on a worker ended in the panic and the restart; a hang was only tried in QEMU.

### Lending a core (`kernel/core/resident.c`)
The TypeScript compiler (`lib/tamago`) runs for seconds and cannot be cut into items. `cz_res_start()` lends it a core until it
ends; `cz_parallel_for()` shares its items among the others meanwhile. `smp.c` has the hooks (`smp_lend.h`).
* Each of the cores 1-3 can be lent, to one resident each. A start with all cores in use, or while `power.cores` (or the power manager) allows no more, gets
  `-CZ_EBUSY`, unless its group has a queue. What runs counts as one of the cores. If the limit goes down below what is lent, those that can go on
  elsewhere are asked to leave as well (`cz_res_wanted()`), and are gone after their next look; `Worker`s and the compiler finish.
* The rules for items hold. It asks core 0 for something by `cz_res_park()`: its thread waits in `cz_res_wait()`. `cz_res_join()` waits for the end. Core 0 is woken when a resident waits,
  reports, goes on after a `WAKE` or ends, but not when it begins.
* `cz_res_signal(CANCEL)`, or a signal to the process that started it, is seen at the next `cz_res_checkpoint()`. The
  process ends only after `CZ_RES_EXITED`. Code that reaches no checkpoint cannot be stopped; the 10 s limit of items does not apply to it.
* **Groups** (`cz_group_t`, `cz_res_start_in()`): residents that belong together have at most `quota` cores at a time, so that a program with much to compute
  leaves some for others. `cz_group_room()` says how many more could start now. Model and proofs: `formal/side`; `boot.selftest` replays its steps on it.
* **Waiting for a core**: with `queue` in its group a start never fails for want of a core. The resident is `CZ_RES_QUEUED`, the earliest deadline (the
  call + `grace_ms`) first, until there is a core and room in the group. The queue is looked at when something changes: a start, a core that comes back (the worker itself takes
  the next one, also while core 0 is busy), a new limit, a cancellation. Nothing polls. With `urgent` the limit of the power manager does not hold after the deadline (one timer).

  | Group | Cores | Without one |
  |---|---|---|
  | `web_cores`: a page's scripts, those who parse for them, and the renderer | 2 | never wait: core 0 does it |
  | `cores` in `proc.c`: ELF apps | 2 | never wait |
  | `cz_away()`: all such computations | 2 | never wait |
  | `ow_group`: `Worker`s of all programs | 2 | wait, 100 ms |
  | `compiler`: TypeScript | 1 | waits, 200 ms, urgent |

* **Giving way**: nobody is moved by force. A resident that can go on elsewhere asks `cz_res_wanted()` at its checkpoints: true if somebody who may have its core waits
  past the deadline, and then to one resident only for each who waits. The scripts of a page and their parsers do; `Worker`s and the compiler keep their core until they end, also while a `Worker` waits for a message.
* The rules and what follows from them (no core stays free while somebody may have it, nobody is overtaken, how long a compile waits at most) are proved in `formal/side`, `Wait`. `boot.selftest`
  replays its log there; `run_all.py -k cores.` has a page, two `Worker`s and a compile at once.
* `cores` shows how long starts have waited, how far past the deadline, and how long a page kept a core without a look at who waits; `cores reset` clears it.
  On the device (2026-12-29, docs/HW_BRINGUP.md): a page of plain script looks every 0.4 ms and makes room within 0.3 ms of the deadline; inside a
  sort of 2 s, where only the interrupt looks, within 4 ms. The parsers of a page's scripts are stopped the same way (`cores.parse`).
* The compiler needs 128 MB at a fixed address (`cz_alloc_at()`, `RamStart` in `lib/tamago/goos/cz.go`). They are near the upper end of the heap, which fills from below, so a page or program has to
  use about 250 MB before they collide. Then `node` says `fixed address unavailable` until the page is closed. Test: `cores.memory`.
* **Fibers** (`include/cz/fiber.h`): a computation with a stack of its own that can pause anywhere and go on on another core, or on a thread of core 0. The Web app's scripts are one, and each parser.
  `cz_fiber_watch()` stops one that does not ask, between any two instructions of a range of code: an interrupt asks (on a worker its own timer every 5 ms, on core 0 whichever comes), puts all
  registers on the fiber's stack and sends it to a function that pauses or yields. Elsewhere (`memcpy`, the kernel) it tries again after 50 µs. These are the only interrupts a worker takes.
  If somebody better is ready before the fiber starts on core 0, no interrupt would come to say so: `cz_fiber_run()` sets the timer.
  Eight watched fibers at most. `cz_group_wait()` waits on core 0 until a group has room again. Test: `boot.selftest` ("deaf fiber").
* `cz_res_busy_us()` counts as load for the CPU governor (docs/modules/power.md).
* The CPU time that a computation takes on a worker counts for the thread that waits for it: `ps` and `top` show it there. `cores` has the busy time of each core.
* A deadline is kept also when the timer is late (it counts milliseconds): whoever changes something first gives a core to those whose time has come (`clock()`).
* Faults and panics take the way of the other workers. The stack is checked when it ends.
* Tests: `tests/integration/tamago.py --resident` (`schedprobe`, `goprobe`). Not run on the device in this form.

### Where the time goes (`-D CZ_SAMPLE`)
`sample start`, use the device, `sample FILE`; `tools/sample.py KERNEL.elf FILE` counts where core 0 was, by thread and function, once a millisecond.

## Code outside the image
Nothing outside the kernel's code is executable, except ranges given to `cz_exec_add()` (`include/cz/mem.h`), which stay
writable: the TinyGL JIT, the Go image of the compiler and compiled JavaScript. `cz_exec_remove()` takes the
permission back. For this, `SCTLR_EL1.WXN` is off; the kernel's own code is read-only all the same.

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
  call any port. Items of `cz_parallel_for()` may not use ports.
* **Cost on the device**: 3.2 us for a call and its answer with 16 bytes, 7.2 us with 4 KiB each way; a waiting
  service has no timer wake-ups.

`port demo &` is a small service to try it with; `port` lists the ports. Tests: self test `test_port` (60
services killed under callers and watchers), `-k port`, `tests/device/port.czb`.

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
unresolved symbol").

Then (`kernel/core/panicrec.c`) the system restarts by itself after `kernel.panic_reboot_s`
seconds (default 10, 1–15, 0 = stay on the panic screen, which then shows "restart in N s"):
* Before the screen is drawn, a record (message, thread, uptime, build, wall clock, the tail of
  the kernel log) goes to `.noinit`, which a reset neither loads nor clears, with a checksum.
* On the device the PM watchdog is armed for the delay first, so the reset also comes if the
  wait itself hangs; the wait polls the counter with IRQs masked (the boot is over: nothing to
  save power for). In the emulator `cz_watchdog_reboot` resets.
* Boot loops: a panic within 120 s of a boot counts as quick; after 3 quick panics in a row the
  system stays on the panic screen.
* The next boot logs the record as `crash:` lines (so `/sd/system/logs/boot.log` has it; not
  `panic:`, which log watchers such as the test harness take for a panic of the running boot), the UI
  posts a "System error" notification, and `panic` in the shell shows it again. `panic reboot S`
  sets the delay, `panic test [MSG]` panics on purpose.

## Guard (`kernel/core/guard.c`)

What happens to code that never gives the CPU away. The physical timer (CNTP; the scheduler uses CNTV)
raises a FIQ when the CPU has neither idled nor passed `cz_yield()` or the scheduler for 100 ms. The scheduler
switches the timer off before every WFI, so it never wakes an idle system. `cz_irq_save()` masks IRQs only:
the FIQ also arrives in masked sections, where its handler just counts.

* **ELF apps** run at EL0 (next section). The FIQ, like any interrupt, brings the CPU back into the thread's loop
  in the kernel, which calls `cz_thread_user_resched()`: threads of a higher priority run first, and an app that
  has not waited for 100 ms goes on in 10 ms slices at `CZ_PRIO_LOW` until it waits by itself.
* **Ending an app.** `cz_thread_abort(t, hogs_only)` marks the thread: `cz_thread_user_resched()` then returns
  false, and a wait inside `cz_thread_set_intr(true)` … `(false)` ends as if it had timed out. Kernel code is
  never cut short anywhere else, so locks and kernel data stay whole.
* **Kernel code**, built-in apps and system calls included: 10 s without progress panics with `thread '...' hung: no yield for
  10 s at PC=...`, and the system restarts as after any panic. The time is counted in timer checks, so a suspended
  emulator is not a hang.

`-D CZ_STALLCHECK` builds give the timer to the stall check and have no guard. Tests: `run_all.py -k elf_misbehave`
and `-k elf_noquit`. The hang restart was checked on the device in run 43 (docs/HW_BRINGUP.md).

## EL0 (`kernel/arch/uspace.c`, `include/cz/uspace.h`)

A user address space (`cz_uspace_t`) is a translation table with its own ASID. It shares the kernel's identity map,
which EL0 can neither read, write nor execute, and maps pages from `CZ_USER_BASE` (4 GiB) to `CZ_USER_END` (5 GiB)
for EL0. Nothing is mapped writable and executable, and the kernel never executes a user page (PXN). The kernel's own
table does not have the user range, so an unchecked pointer from an app faults in the kernel instead of being followed.
Memory of `cz_dma_alloc()` that an app shares with a device is mapped with `CZ_PROT_NC`, uncached like the kernel's own
mapping of it: two mappings of a page must agree on that.

`cz_user_run(ctx)` loads the thread's EL0 registers (FP included) and its table, enters EL0, and returns like a
function at the next exception, on the thread's own kernel stack, with the kernel's table back. An interrupt is handled
before it returns. So a thread at EL0 is, for the scheduler, a thread inside a function call. EL0 has the FP unit,
the virtual counter, `DC ZVA` and nothing else: no cache maintenance, no WFI, no interrupt masks.


## Stall check (`-D CZ_STALLCHECK`, debugging only)
For hangs that leave nothing behind: an IRQ storm, a spin with IRQs masked, or a lost wakeup in a
loop. Build with `-D CZ_STALLCHECK` in its own build directory and install the build with
`czterm.py update`. Release builds do not contain it: its FIQ wakes the CPU every second.

* The non-secure physical timer (CNTP; the kernel runs on CNTV) raises a **FIQ every second**, from
  10 s after boot. It is routed by `LOCAL_TIMER_CTL0` bit 5. In these builds `cz_irq_save()` masks
  IRQs only, so the FIQ arrives inside critical sections and between the handlers of an IRQ storm.
  It does not arrive inside an IRQ handler.
* Progress means the scheduler was entered (`cz__sched_entries`) or the CPU idled. With **neither for
  4 s**, the FIQ handler writes a record to `.noinit` and resets through the PM watchdog. The record
  holds:
  * the build id, the thread, PC, LR, FP, SP, SPSR and a frame-pointer backtrace;
  * the IRQs of the last second, by line;
  * the state of both I2C controllers (`cz__stall_dump_i2c`).

  In QEMU it panics with the same message instead of resetting.
* **The next boot logs the record** as `E stall:` lines (`dmesg`). Resolve the addresses with
  `tools/symbolize.py <kernel8.elf of that build>`. If the hang happened during a trial boot, slot A
  boots next and the record is lost unless slot A also has the stall check: let the trial commit first.
* On hardware the FIQ also re-arms the PM watchdog (15 s), so a hang inside an IRQ handler resets the
  device too, but without a record.
* Shell (`services/diag`): `stallcheck` (armed or not), `stallcheck spin S` (spin S seconds with IRQs
  masked, which must end in a reset and a record), and `stallcheck i2c S` (both I2C buses at once,
  every answer checked; open the Camera app first).
* Its first catch was the Camera app freeze (HW_BRINGUP run 26): 930,000 IRQ 53 a second, BSC1
  with a full FIFO and nothing left to read. See docs/modules/soc.md, I2C.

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
* Cores 1-3 stay in the firmware's WFE stub until the first `cz_parallel_for()`, and in WFI between computations
  (`cores` counts their wakeups: 0 while idle).
* Wakeup precision: 0-22 us late when the CPU is busy; 0.1-2.6 ms (rarely ~10 ms) when idle under
  QEMU on macOS - QEMU waking a halted vCPU with host timer slack, not the kernel.

## Early boot
`_start` does not clear `.bss`: `cz_kernel_main()` does, right after `cz_mmu_init()`, because several MiB
of stores with the caches off are slow. **Nothing that runs before it may use `.bss`**: `cz_mmu_init()` keeps
its tables in `.pagetables` and clears them itself. The zeros are written back and the lines dropped, so
a driver that only invalidates a buffer after DMA finds no dirty line in it.

`dmesg | grep "early boot"` (also in `boot.log`; debug level, so not on the UART) shows where the time before the init
calls goes: the counter at `_start` (the firmware's stub before us), then the MMU setup, `.bss`, platform
(mailbox), console (the banner is sent polled at 115200 baud) and core (heap, IRQ, scheduler, timers).
The init calls log their own times (`init: NAME ok (N us)`).

`_start` turns the instruction cache on at once (that needs no MMU). `cz_mmu_init()` still runs with the data cache off, so it writes
each table entry once and reads none back.

On the device (4.4 MiB of `.bss`, medians of six boots, 2026-12-30; details in HW_BRINGUP.md):

| | `_start` to the end of the clear | of it, the MMU setup | `boot complete` |
|---|---:|---:|---:|
| `.bss` cleared in `_start` | 69.3 ms | not separate | 207.8 ms |
| cleared with the caches on | 12.9 ms | 8.3 ms | 151.5 ms |
| and the instruction cache on early, table entries written once | 4.9 ms | 0.26 ms | 143.5 ms |

The first row is of an older main (9b07dd3). The banner takes 6.5 ms.

QEMU's RAM starts as zeros, which hides a use of `.bss` before the clear. Fill it first, with a file of 0xFF bytes
as long as `.bss`: `--qemu-arg=-device --qemu-arg=loader,file=ff.bin,addr=<__bss_start>,force-raw=on`.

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
`tests/integration/test_boot.py` `boot.panic-restart`: `panic reboot 2`, `panic test` → countdown,
restart, the record in the next boot's log and in `panic`; with `panic reboot 0` the next panic stays.
Note: `tools/build.py` only rebuilds on mtime, so use one build directory per `-D` set.

## Hardware-only / untested
Worker cores: speed, current and a fault were checked on the device (HW_BRINGUP run 47). Open: the limits by
temperature and battery, and a hang on a worker.
Mini UART IRQ path (AUX IER bits, TX interrupt), core-clock baud computation, heap pool 2 above
the DMA pool and its cacheable remap, the RAM-size sanity panic, `flush_polled` on the ST7789
(display agent), DTB entropy with the real firmware (since checked: run 38 in docs/HW_BRINGUP.md).

## Known limitations / TODO
* Cooperative by design. Only the code of ELF apps is preempted (see "Guard"); a built-in app or driver
  that never yields still stops everything, for 10 s, then the system restarts. Built-in apps
  and Python run in the kernel, without memory protection; ELF apps have processes of their own at EL0.
* FPCR/FPSR are not part of the thread context (only d8-d15); do not change rounding modes.
* The records of the first 96 threads (`cz_thread_t`, 440 bytes) are in a static array. In the heap, those kept in the graveyard stayed wherever there was room when their
  thread was made: a large web page left some in the middle of the free memory, and the JavaScript compiler found the address it needs taken.
* Graveyard depth 32: joining a thread that exited more than 32 thread exits ago is undefined.
* The panic screen is drawn only if the display backend provides `flush_polled` (hardware) or
  in the emulator. A hang inside an IRQ handler is not caught (FIQs are masked there; see the stall
  check for debugging).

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
* DMA cache coherency (drivers/soc `soc_is_cacheable`): on hardware heap pool 2 (0x1B000000-0x1C000000)
  is cacheable and TLSF serves large blocks from it first, but SPI DMA and `cz_dma_memcpy` treated
  every address >= 0x1A000000 as uncached and skipped the clean/invalidate (LCD garbage / corrupted
  copies on hardware only). Now only the DMA pool counts as uncached.
* MMU: break-before-make when `cz_mmu_apply_layout()` changes a live block's memory type; VideoCore
  RAM above the ARM split is unmapped on hardware; DMA pool / PV / VC blocks are execute-never; the
  page tables (written with the MMU off) are invalidated by VA before the cacheable walker uses them.
* Early mailbox: waits on the ARM->VC mailbox status (`MAIL1_STA`, 0xB8B8) instead of mailbox 0's;
  the early buffers own a full 64-byte cache line.
* When a linked Maps module supplies the weak receiver hook
  `cz_map_cap_rx_byte`, the mini UART reserves GPIO15 for GNSS input
  throughout the boot. GPIO14 stays an input. The hook discards bytes
  outside a reception session and the shell never parses receiver data.
  Use USB for the console on these builds. Builds without the hook retain
  the serial console.
* Console: GPIO15 (mini UART RX) gets a pull-up (reset default is pull-down: an unconnected console
  pad would read as a permanent break -> junk bytes and an RX interrupt storm that keeps the CPU out
  of WFI). `cz_time_init()` now runs before `cz_console_init()` so the GPPUD delays work.

**Verified, no change needed**
* Entry: firmware armstub8 enters `_start` at EL2 on core 0 with x0 = DTB pointer (0 without a DTB),
  CNTFRQ = 19.2 MHz, local timer prescaler 1:1, SMPEN set, cores 1-3 in WFE on the spin table.
  EL2->EL1: HCR_EL2.RW, CNTHCTL_EL2 EL1PCTEN/EL1PCEN, CNTVOFF_EL2 = 0, CPTR_EL2.TFP = 0, SCTLR_EL1
  RES1 only, CPACR_EL1.FPEN before any C code, VBAR_EL1 2 KiB aligned.
* Nothing is placed below 0x80000: heap from `__heap_start`, stacks/page tables inside the image.
  Page 0 is mapped once more, for the spin table (`cz_mmu_release_cores`). A SEV before that only makes cores 1-3
  re-read a zero spin entry.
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
2. `hwinfo`: board `Pi CM0 (type 0x1b)`, `memory ARM 0x00000000-0x1c000000`, `core 250.0 MHz`.
   A different core clock means the console baud is still right (computed at boot) but SPI/I2C
   rates shift; fix config.txt.
3. `dmesg | grep "boot entropy"`: only appears if a DTB is ever added (none is shipped).
4. `power` / `uptime`: idle should be > 95 % with nothing running (an RX interrupt storm or a
   stuck level IRQ shows up as low idle and a high IRQ count in `ps`/`top`).
5. Watchdog `reboot` returns to the banner; `poweroff` halts (firmware halt partition 63).

