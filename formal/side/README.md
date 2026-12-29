# A page's scripts on a core of their own, and the scheduler: models and proofs

Lean 4 (4.37.1, no Mathlib). `sh formal/side/check.sh` checks all proofs; it needs `lean` (`LEAN=...`, `PATH`, or an unpacked
release in `tools/cache/lean-*`) and ends with 77 without one, but fails if `LEAN` names a wrong one. CI sets it (`.github/workflows/formal.yml`, `ci.yml`). No `sorry`, and no axioms but Lean's own three: the script looks for both.
From nothing it takes about half a minute on four cores, and a second if nothing changed: a file is proved again only when it or
one that it imports, directly or not, has changed (`build/formal-side`; CI caches it). A file starts as soon as its imports are
proved, the longest chain first; `LEAN_JOBS` limits how many run at a time and `LEAN_TIMES=1` prints when each starts and ends.
New files are found by themselves. What several steps of a proof need belongs in a lemma of its own (`step_same`, `inv_wait`):
proved once, and Lean checks lemmas in parallel, but the cases of one theorem one after the other. The comments in the Lean files are in Japanese.

| File | What |
|---|---|
| `Model`, `Safety`, `Results`, `Counter` | cores lent to groups with quotas (`kernel/core/resident.c`): one core one task, no group over its share, nothing freed that is in use |
| `Dom`, `DomSafety`, `DomCounter` | the protocol of the operations: each answer is the one that a single thread would have got |
| `Ring`, `Weak`, `Bell` | the queue on ARM's weak memory; clearing the bell, looking and WFI |
| `Join`, `JoinResults` | all of them together: no race, no lost answer, no deadlock, nothing freed too early |
| `Own`, `Shared`, `Dma`, `Icache`, `Time` | memory that is handed over, shared flags, DMA buffers, compiled code on another core, bounds of time |
| `Wait`, `WaitResults`, `WaitCounter` | starts that wait for a core, with deadlines. `fill()` and `cz_res_wanted()` in `resident.c` |
| `Jobs` | the queue of `cz_parallel_for()` and `cz_offload()` (`smp.c`): no job is gone while a core is in it, no core that is allowed sleeps beside an open job |
| `Trip` | a computation of a thread that goes to another core and comes back (`away.c`): never in two places, no memory freed under it, an order to stop is never lost |
| `Sched`, `SchedSafety`, `SchedLock`, `SchedNow` | the scheduler of core 0 (`kernel/core/runq.h`): what it has to do, to change it safely (docs/modules/kernel.md, "Changing the scheduler") |
| `Replay` | not a proof: replays what the C code did |

Each part also has designs with a fault (`bad_...`) for which the model finds the failure, so that it is not true of everything.

**The proofs are about the models; the tests tie the code to them.** Every step of a trace has to be one that the model allows from the state
before it, with the same values:

* `tests/host/side/run.sh`: `lib/web/side.c` itself, with threads as cores. Then `side.c` is broken in seven ways, and each has to be noticed.
* `boot.selftest`: the cores that the kernel's self test lends to groups.
* The same test for the starts that wait (`queue`). Traces with a
  mistake are replayed along with it and have to be found out.

* `tests/host/sched/run.sh` and `boot.selftest` again: every step of the scheduler. Then `runq.h` is broken in 32 ways.

What this does not cover: `Jobs` and `Trip` are models only, no trace is compared with them; `lib/web/beside.c` and `js.c` around the queue, the fiber's assembly, and anything about real time. When `side.c` or the rules for groups
change, change the model first, see the proofs or the replay fail, then change the code.

## The scheduler (`Sched`)

A step is one call with IRQs masked. It is a specification to compare the code with; proved is that it makes sense:

* a thread is in exactly one place and the queues agree with it (`inv_step`); nobody runs only if nobody is ready (`pick_idle`);
* who is chosen is of the highest priority there is, or has waited for 16 ms or more, and never before realtime (`pick_who`);
* if the first of a lower queue has waited that long, nobody who became ready after it is chosen (`pick_fair`). So it gets its turn, unless
  realtime threads never stop. Threads that did not give the CPU away by themselves (hogs) have no such right;
* who waits for a mutex always waits for somebody else who has it (`no_orphan`), and an unlock gives it to the first (`unlock_hands`);
* after every step everybody's priority is their own or that of the highest who waits for a mutex of theirs (`reach_right`), as long as no chain of
  owners was longer than 8. Two threads that wait for each other are allowed: that is the callers' affair;
* everybody whose time has come is woken and nobody else (`late_all`), and nothing else can happen before they are in a queue (`owed`).

The laws (`Sched`, `SchedSafety`, `SchedLock`) hold for any `Policy`: a choice of a ready thread, nobody only if there is none. `pick_who` and `pick_fair` belong to the
policy of today, `SchedNow`. The trace also has the state itself now and then (`is`, `queue`, `place`, ...), which must be that of the model.

The timer is not proved but asked for: nobody is chosen while it is set to anything but the first sleeper's time.

## Waiting for a core (`Wait`)

`Worker` and the compiler wait in a queue, earliest deadline (time of the request + a grace) first. Page scripts and parsing never queue: without a
core they go on at core 0. A core that comes free looks at the queue itself; a page's script or parser gives its core back at a checkpoint
if somebody with room in their group is past the deadline.

* Proved: no core stays free while a job that may use it waits; nobody cuts in; a script that gives its core back always lets a waiting
  job start (unless the power manager's limit was exceeded); a cancelled job never starts.
* If the power manager's limit goes below what is in use, a page's script, renderer or an ELF app is gone within `P` (`limit_bound`); `Worker`s and compiles finish.
* The bound: a compile starts by *max(its deadline, the end of the compile before it) + max(P, L)*, also when the power manager allows no
  worker at all. A `Worker` too, while the limit is all three cores and it has room in its group.
* Assumed: a script reaches a checkpoint within `P` and a parser within `L`. Measured on the device: both are 5 ms, also inside long built-in
  functions (an interrupt looks, `cz_fiber_watch()`) (docs/HW_BRINGUP.md). The delay of timers, of the switch and of `cz_parallel_for` comes on top. One lock covers each step.
* Needed: `Worker`s and compiles together may hold no more than the three cores (2 + 1); `bad_workers` shows why.
