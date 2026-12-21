# services/heavy: heavy CPU workloads

Work to develop and check the worker pool with (`cz_pool_run()`, [kernel.md](kernel.md)): something
to speed up, and something that notices when the pool breaks.

## Files

| File | Role |
|---|---|
| `include/cz/heavy.h` | API and the contract that makes a unit safe on any core |
| `heavy.c` | the units, their dependencies, the schedule bounds. No kernel calls |
| `compile.c`, `compile.h` | the `compile` workload: source generator, compiler, linker, VM |
| `cmd_heavy.c` | the `heavy` and `cores` shell commands |
| `cmd_power.c` | the `poolpower` command: battery current of each way to use the pool |

## Workloads

Each workload is a list of units. Each kind stresses something different:

| Kind | Units (scale 1) | What it shows |
|---|---|---|
| `mandel` | 1360 tiles, double precision | Uneven cost: a fixed split between cores leaves some idle. Also catches lost FP registers |
| `hash` | 512 x 64 KiB SHA-256 | Even cost, almost no memory traffic: should get close to N times faster |
| `mem` | 512 x 512 KiB reads over 8 MiB | Limited by the DRAM, which the cores share: more cores help little. A caller should ask for fewer cores |
| `wave` | 24 x 24 tiles of an edit distance | Dependencies: tile (r,c) needs (r-1,c) and (r,c-1). Catches wrong order and missing barriers |
| `compile` | 256 source files, 16 packages, 1 program | Shaped like `make -j`: branches, pointers and unequal units; joins with 16 dependencies |

`-s N` multiplies the number of units (1-8). `cz_heavy_digest()` combines the results in index
order, so it does not depend on the order in which the units ran. At scale 1 it is compared with a
golden value; at other scales, the passes of one run are compared with each other. A unit that runs
twice changes the digest.

### `compile`: a compiler on the pool

A pool unit may not call `malloc`, read files or keep global state, which is what compilers normally
do. This workload shows a form that works:

* The sources (2.7 MB at scale 1, 2-25 KB per file) are in memory before the job starts. The
  generator writes them in `cz_heavy_init()`.
* A **file** unit lexes, parses, folds constants and writes register code, a symbol table and
  relocations into its own object slot. All other memory comes from the arena of the core it runs on
  (1 MiB, `cz_pool_core()`), which every unit resets when it starts.
* A **package** unit links its 16 objects and runs the result in a small VM. The **program** unit
  combines the packages.

It takes about 21 MB at scale 1 and 140 MB at scale 8. The language is a subset of C, so the host test
compiles the same sources with the host's C compiler and compares what the programs return.

This is not a compiler for real programs, and MicroPython cannot be run this way: its state is global.

## Command

`heavy [-q] [-j cores] [-s scale] [-t seconds] [all|mandel|hash|mem|wave|compile]`

* `-j N` runs one pass on one core, then on N cores, and prints
  `N cores measured: <time per pass> (x<speed-up>), <passes>, unit time x<slowdown>, units per core a/b/c/d`.
  `unit time` compares the sum of all unit times with the pass on one core: above 1 means the cores
  slow each other down (shared L2 and DRAM) or that core 0 had other work.

* `-q` runs quiet jobs: only on workers (`-j` = how many, 1-3, default 3), and without the pass on one core first. It prints
  how busy core 0 was. Use one long pass (`-s 8`) as a background load for measurements.
* `-t` repeats (with `-j`: the passes on N cores) until the time is up. With `&` this is a background load (`heavy -t 60 mandel &`).
* The pool yields after every unit on core 0. The longest unit is printed (`unit min/avg/max`) and should stay
  below 5 ms.
* Exit status: 0, 1 for a wrong result or no memory, 2 for bad usage, 130 if interrupted.
* The `N cores at best` lines take the measured time of every unit and compute what N cores would
  need, once with a shared FIFO of ready units and once with a contiguous range of units per core.
  They ignore the cost of handing units out and **any slowdown from shared memory**, so the numbers
  for `mem` are far too good. They are what a real scheduler is compared with, not a prediction.
* On the device, the first units may run before the CPU governor has raised the clock from 600 to
  1000 MHz. Use `power policy 2`, or `-t`, before comparing times.

`cores` lists each core: `kernel` (core 0), `worker` or `off`, the units it ran, the time inside
them, and how often it was woken for work; then the longest unit since boot and how many took more
than 5 ms.

`poolpower [-f] [seconds]` measures the battery current of idling, quiet and full-speed jobs. Start it with
`poolpower > /sd/system/logs/poolpower.txt &`, then unplug USB: it begins when the battery takes over (it
waits up to 30 minutes), takes about 7 minutes with the display off, and turns the display on at the end; the
normal timeouts turn it off again after a minute. Plugging the cable in earlier stops it. `-f` runs it without a battery
(emulator), where the current reads 0. Results: HW_BRINGUP run 32.

## Using it from a scheduler

```c
cz_heavy_init(&h, CZ_HEAVY_WAVE, 1, mem);
/* every i with cz_heavy_ndeps(&h, i) == 0 is ready */
/* any core: */ cz_heavy_unit(&h, i, core);   /* core: selects scratch memory */
/* then, for each successor from cz_heavy_succs(): one dependency fewer; ready at 0 */
/* all done: cz_heavy_digest(&h) == cz_heavy_golden(CZ_HEAVY_WAVE) */
```

`tests/host/heavy/test_heavy.c` contains a small pthread version of this loop.

## Tests

* `sh tests/host/heavy/run.sh`: golden digests, random legal orders, four threads, the edit
  distance against a plain implementation, the schedule bounds, and `compile` against the host's C
  compiler (128 packages). Runs under ASan/UBSan and
  again under ThreadSanitizer.
* `tests/integration/test_heavy.py` (`-k heavy`): digests on the target on 1-4 cores, jobs that
  compete for the cores, no worker activity without work, killing jobs that use all cores, and the
  shell's response while a workload runs in the background.
* `tests/device/quiet.czb`: quiet against normal jobs on the device: clock, core 0, foreground.
* `tests/device/cores.czb`: the same digests on the device (`czterm.py batch`).

Measured on the device at 1000 MHz (HW_BRINGUP run 30):

| Kind | 1 core | 2 cores | 4 cores |
|---|---|---|---|
| `mandel` | 1210 ms | x2.00 | x4.0 |
| `hash` | 890 ms | x2.00 | x3.99 |
| `mem` | 149 ms | x1.07 | x1.01 |
| `wave` | 456 ms | x1.99 | x3.91 |
| `compile` | 169 ms | x1.99 | x3.90 |

A printed speed-up above the number of cores means that the pass on one core ran partly at 600 MHz.
The longest unit was 2.9 ms. QEMU times are not A53 times: do not tune with them.
