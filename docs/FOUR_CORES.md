# Four cores: the design (2026-12-29) and what came of it

The goal is to use all four cores, safely. Stages 0 to 3 are built (2026-12-30); how it works now is in
docs/modules/kernel.md, "Worker cores", and docs/modules/elf.md, "Cores". This file keeps the reasons.

| Law (below) | Proved in `formal/side` | Compared with the running code |
|---|---|---|
| 1, 2, 3 | `Trip` (`one_place`, `no_use_after_free`, `ends`), `Jobs` (`job_alive`) | no; tests only (`elf_attack_far`, `cores.`) |
| 4 | `Wait` (`limit_bound`), `Jobs` (`within_limit`) | `boot.selftest`, "queue" |
| 5 | `Wait` (`no_lost_core`), `Jobs` (`all_used`) | "queue"; the jobs of `cz_parallel_for()` are not |
| 6 | `Wait` (`compile_bound`, `worker_bound`, `evict_useful`) | "queue" |

## What stays
The kernel stays on core 0. About 150 places lock by masking its IRQs, and many more rely, unmarked, on no other thread running until the current one waits. A big
kernel lock would be the same rule under another name, and finer locks would need every one of these places found.

## Two levels
1. **Threads on core 0**: the scheduler of today with its specification (`formal/side/Sched.lean`), unchanged.
2. **A placer for cores**, the successor of the queue in `resident.c`: it gives cores to computations. Each has a *home thread* on core 0, which waits on a queue
   while the computation is away, as `webjs` does for the scripts of a page. So the first level only sees a thread that waits, and its proofs stay.

| Kind | Stops |
|---|---|
| items of `cz_parallel_for` | when done; short |
| residents (compiler, `Worker`s) | at their checkpoints |
| fibers (scripts, parsers) | anywhere, by the timer |
| *new:* one function, `cz_offload(fn, arg)`, whose caller waits | when done |
| *new:* an ELF app at EL0 | anywhere, by a message to its core; fills cores that nobody else wants |

A system call of an app that is away goes home. At home a call costs 0.7 us, and only the empty round of `cz_parallel_for` to three cores and back 2 us, so an app that calls often stays at
home, by the rule that scripts have (`LONG_US`, `SHORT_US` in `lib/web/beside.c`).

## Laws to prove
1. A computation is on one core at most, also when a call, a fault and an order to stop meet.
2. While it is away, its home thread waits, and for nothing else.
3. No address space, ASID or process is freed while something of it is away.
4. No more cores than the power manager allows, except for those that are about to stop, for a bounded time.
5. No core that is allowed stays idle while somebody *who may have it* waits.
6. Whoever waits for a core held by somebody who can be stopped gets it within a bound. (Not: everybody gets one. A `Worker` keeps its core until it ends.)

Kernel code on core 0 only is not for Lean. Instead of the call graph (function pointers hide too much of it) a kernel with `-D CZ_CORECHECK` panics when a worker masks IRQs to lock.

## Known traps
* `cz_user_run()` opens the interrupts on its way back (`uspace.c`); on a worker that would run the dispatcher of core 0. It needs a way in and out of its own.
* `asids` and the page tables have no lock. Free them only after the last core has left them.
* A sibling thread can change the memory of an app while core 0 checks the arguments of a call: read them once.
* `cz_arch_switch` saves d8-d15 only: whoever is stopped anywhere needs all registers.
* A worker that faults while it holds the lock of `resident.c` leaves core 0 spinning with its IRQs masked.
* Copies gain nothing from more cores, and three cores that use memory slow down core 0. Sound has to survive that.

## Stages
Each one behind a flag, measured on the device, and kept only if it pays.

0. The harness: the specification split into laws and policy, the real state compared, costs measured (done); the check of the call graph, traces of several cores in one order.
1. Core 0 gets rid of work: a queue instead of "busy: alone on core 0" for `cz_parallel_for`; `cz_offload`; memory for workers. First who computes most, see below.
2. The placer in Lean, then in C for what there is today, without a change of behaviour.
3. ELF apps on the other cores, one core per app.
4. Several threads of one app at once: a new ABI, only if stage 3 pays.

Built differently: the placer is not a new part. `resident.c` stayed and got more kinds of guests, and its model `Wait` was extended. Stage 4 is not begun: no app needs it yet.

What it brought on the device: the last redraw of a Wikipedia article after 11.8 instead of 13.1 s, of a GitHub page after 18.8 instead of 21.3 s; file copies beside an app that computes end
10-17 % sooner; a system call of an app costs 0.08 us more (docs/HW_BRINGUP.md, 2026-12-30).

## Who computed on core 0 before (device, 2026-12-29)
| Use | Threads of core 0 | Most of it |
|---|---|---|
| opening an article of ja.wikipedia.org, 15 s | 60 % | `web` (layout and drawing) 7.5 s, `webjs` 1.1 s |
| opening a repository on github.com, 21 s | 29 % | `webjs` 5.9 s (its scripts also had other cores for up to 7 s) |
| CHIMERA in front, 9 s | 8 % | its voice 0.5 s |
| V3D bench or the launcher in front | 0 % | |

So the renderer came first, not the apps.
