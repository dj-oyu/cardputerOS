# A page's scripts on a core of their own: models and proofs

Lean 4 (4.37.1, no Mathlib). `sh formal/side/check.sh` checks all proofs; it needs `lean` (`LEAN=...`, `PATH`, or an unpacked
release in `tools/cache/lean-*`) and ends with 77 without one. No `sorry`. The comments in the Lean files are in Japanese.

| File | What |
|---|---|
| `Model`, `Safety`, `Results`, `Counter` | cores lent to groups with quotas (`kernel/core/resident.c`): one core one task, no group over its share, nothing freed that is in use |
| `Dom`, `DomSafety`, `DomCounter` | the protocol of the operations: each answer is the one that a single thread would have got |
| `Ring`, `Weak`, `Bell` | the queue on ARM's weak memory; clearing the bell, looking and WFI |
| `Join`, `JoinResults` | all of them together: no race, no lost answer, no deadlock, nothing freed too early |
| `Own`, `Shared`, `Dma`, `Icache`, `Time` | memory that is handed over, shared flags, DMA buffers, compiled code on another core, bounds of time |
| `Replay` | not a proof: replays what the C code did |

Each part also has designs with a fault (`bad_...`) for which the model finds the failure, so that it is not true of everything.

**The proofs are about the models; the tests tie the code to them.** Every step of a trace has to be one that the model allows from the state
before it, with the same values:

* `tests/host/side/run.sh`: `lib/web/side.c` itself, with threads as cores. Then `side.c` is broken in seven ways, and each has to be noticed.
* `boot.selftest`: the cores that the kernel's self test lends to groups.

What this does not cover: `lib/web/beside.c` and `js.c` around the queue, the fiber's assembly, and anything about real time. When `side.c` or the rules for groups
change, change the model first, see the proofs or the replay fail, then change the code.
