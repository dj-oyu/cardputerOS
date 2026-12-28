# VideoCore IV hardware profiler

The two labs share 16 hardware counter slots. Run `v3d events` to see all
30 numeric event IDs, their groups and the exact output keys. This command
also works on QEMU and leaves the GPU untouched. Plain lab commands skip
all counter register access. Profiling adds no background timer.

## Reproducible experiments

~~~sh
v3dlab profile core plasma 0 60
v3dlab profile core julia 0 60
v3dlab profile raster overdraw 288 60
v3dlab profile raster reject 288 60
qpulab profile core vpmcopy
qpulab profile core tmucopy
qpulab profile core all
~~~

Compare plasma and julia at equal coverage using qpu_valid_cycles and
icache_misses. For the overdraw pair, look at tlb_z_stencil_fail_quads,
tlb_color_quads and qpu_fragment_cycles together. Depth rejection can
happen after shading. The copy probes each request 64 input bytes and
write 64 bytes. Check the QPU wait counters as well as launch time.
Direct TMU reads need not have the same accounting as texture samples.

The optional prefix is `profile core` or `profile raster` before the job
name. Frame indexing and count limits follow [V3D Lab](v3d-lab.md).
[QPU Lab](qpu-lab.md) checks output before printing a report. With
`all` each successful job has its own report. A failed job stops the run.
Use the serial console and keep other GPU workloads stopped.

| Group | Source IDs | Interpretation |
|---|---|---|
| raster | 0–3 | Front-end primitives and quads |
| raster | 4–9 | Tile-buffer tests, coverage and colour writes |
| raster | 10–12 | Off-screen, clipped and reversed primitives |
| both | 13, 15 | Aggregate QPU idle and fragment cycles |
| raster | 14 | Vertex and coordinate shader cycles |
| core | 16–19 | Valid instruction cycles and TMU, scoreboard and varying stalls |
| core | 20–23 | Instruction and uniform cache hits and misses |
| core | 24–25 | TMU texture quads and misses |
| core | 26–27 | VDW and VCD stalls while waiting for VPM |
| core | 28–29 | L2 hits and misses |

## Interpretation

The header gives the group and number of samples. Event values are 64-bit
totals across those samples. Divide by samples for per-frame values. For
each of the three caches with matching hit and miss events the report gives
100 × hits / (hits + misses), rounded to one decimal, or n/a for no accesses.
TMU quads and misses have different units. No hit ratio is inferred for them.
A zero-only report prints a warning. A raster run for a standalone job may
legitimately show little activity. QPU cycle counts sum over processors.
They cannot be substituted directly for elapsed time or utilization.

Graphics counting starts after list construction, before cache flush and
binning. It stops when rendering completes, before CPU readback and LCD
presentation. Compute counting encloses the firmware mailbox call. This
includes waiting for firmware, which can affect idle cycles. Ordinary wall
timings can include profiler overhead. Use a separate unprofiled run to
measure speed. Per-sample counters are 32-bit and can wrap inside a long
job. Reading after every submission limits exposure but cannot recover
an in-job wrap. Running both groups requires two separate submissions.

## Register handling and evidence

The event definitions and register layouts follow the [Broadcom architecture
guide](https://docs.broadcom.com/doc/12358545#page=97), tables 82–86.
Table 84 marks the upper bits reserved. The VC4 implementation uses bit 31
as the master enable, following the [VC4 register definitions](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/vc4/vc4_regs.h)
and [performance monitor](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/vc4/vc4_perfmon.c).
Only register information and operating behaviour were consulted.

Inside the existing GPU submission guard, an enabled counter bank returns
-CZ_EBUSY. Otherwise the driver saves disabled counts and mappings, selects
the group, clears the 16 slots, then enables them. On success it stops the
counters, adds the readings and restores the saved state. Timeouts and
failed launches restore state without adding a sample. An uncertain firmware
completion retains the existing QPU quarantine until reboot.

Run `sh tests/host/v3d/run.sh` to check event selection, mock counts,
64-bit accumulation, refusal to take over active counters, restoration,
timeouts and formatting. The integration filters `-k v3dlab,qpulab` check
discovery, syntax and the unavailable path. Real counter increments, firmware
preservation of the registers and measurement overhead await hardware tests.

## Avatar pass counters

Build with `-D CZ_V3D_STALL_BENCH -D CZ_AVATAR_CAT_BENCH -D CZ_FOX_BENCH -D CZ_SHADER_PACK`.
On hardware with the ZClaw assets installed, run both orders and analyze locally.

```sh
python tools/czterm.py --timeout 180 batch -f tests/device/stalls.czb --out build/stalls/forward
python tools/czterm.py --timeout 180 batch -f tests/device/stalls_reverse.czb --out build/stalls/second
python tools/v3d_stalls.py build/stalls/forward/log.txt build/stalls/second/log.txt --out build/stalls/analysis
python tests/host/v3d_stalls/test_stalls.py
```

Only the scoped caller and the cat's lazily created lighting worker are counted.
Each submission saves the disabled bank, reads sources 14 through 29 separately
for binning and rendering, and restores the bank. An active bank blocks capture.
A scoped submission supersedes the automatic render report enabled by the
sketch VM. The timers include instrumentation overhead around the lists.
Printing happens after replay. For timing comparisons rerun without `stalls`.

The parser checks phase pairs and submission counts, matches fox pass IDs
and checks the fox pixel hashes. For the cat, the first submit is the mesh,
the last is the room and any intermediate submits are feedback steps.
Inspect the scene diff separately. The CSVs retain raw counts, aggregate
per pass, role and workload, and compute ratios from sums. Cold means frame
zero of a replay, even if the shader pack is warm. The three wait indicators
use valid instruction cycles as denominator. They cannot be added to infer
elapsed time. Cache misses alone do not measure exposed latency.

Compare runs using the same log order for each invocation of `v3d_stalls.py`.

```sh
python tools/v3d_wait_compare.py build/before build/after --out build/after/waits.csv
```

Each directory must contain `analysis/raw.csv`. The comparator pairs submissions
by run number, backend, frame, pass, phase and shader identity fields. It rejects
duplicates and missing matches. It reports totals, changes by run, paired median
changes and unscaled median absolute deviations by start, role and workload.
Check hashes and timings separately with `tools/foxbench.py`. The static spacing
columns in [shcache](shcache.md) help interpret the hardware counters.

## Fullscreen performance replay

Build a diagnostic kernel with CZ_QPU_REPLAY, CZ_AVATAR_CAT_BENCH,
CZ_FOX_BENCH, CZ_V3D_STALL_BENCH and CZ_SHADER_PACK. This reserves a 1 MiB
capture buffer plus a directory of at most 64 programs. Use only in an
isolated benchmark. Capture is global until dump, overflow or restart.
It records successful user passes after submission, including the actual
selected variant and the user uniform stream. There are no texture data
or TMU descriptors. Treat the code and inputs as private. Recording adds
host-side work outside the CT1 counters. Do not compare CPU times here.

Run in a fresh local directory. Use the same verified port throughout.
Retrieve each successful dump before starting the next batch.

```sh
mkdir -p build/perf
python3 tools/czterm.py batch -f tests/device/qreplay.czb --out build/perf/train
python3 tools/czterm.py get /tmp/qreplay.bin build/perf/train.bin
python3 tools/czterm.py batch -f tests/device/qreplay_reverse.czb --out build/perf/check
python3 tools/czterm.py get /tmp/qreplay.bin build/perf/check.bin
cc -std=c11 -O3 -ffp-contract=off tools/qpu_replay.c -lm -o build/perf/replay
build/perf/replay build/perf/train.bin > build/perf/train.csv
build/perf/replay build/perf/check.bin > build/perf/check.csv
python3 tools/qpu_compare.py build/perf/train/log.txt build/perf/train.csv --fit --out build/perf/base
python3 tools/qpu_compare.py build/perf/check/log.txt build/perf/check.csv --model build/perf/base/model.json --out build/perf/test
```

Use trusted local captures on a little-endian host. QRP1 starts with four
magic bytes and three u32s (total bytes, passes, distinct programs).
Each pass has eight u32s (width, height, tiled flag, vertex count, program
index, new code length, input count, lookup count), then that many new
u64 words and u32 inputs, without padding. Zero code length reuses an
earlier index. Each batch has its own indices. Pairing follows the fixed
benchmark execution order, checks the count and target kind, and excludes
the cat mesh and all binning. Do not mix logs and captures.

The interpreter follows branches, delay slots, dual issue and TMU0 FIFO
order. It uses transparent black samples and host float arithmetic.
The replay approximates 64×64 tiles, 4×4 pixel groups and three slices
with four QPUs each. It staggers starts by 16 cycles, orders tile writes
within each slice and charges four cycles per vector instruction. A
direct-mapped 64-line cache uses eight words per line. One representative
of each four groups contributes line fills. TMU latency is an effective
84 cycles. Each vector texture sample counts as 16 units of event 24
for these workloads. These assumptions were developed on the forward
capture. Texture-dependent control flow, other clients and memory
contention can invalidate them.

The baseline fragment estimate adds valid cycles, simulated waits,
64 cycles per fill and 64 per group. Calibration uses only direct frame
zero, rescales event totals and fits nonnegative extra costs on raw
features by relative least squares. Coefficients are empirical, not
physical latencies. No hardware events are inputs to replay or inference.
The summary uses per-pass absolute errors divided by total measured
cycles or events (WAPE in percent, blank for a zero denominator).
The adjusted summary uses the saved model. The withheld summary refits
without each tested role's programs, using the forward capture only.
All summaries exclude frame zero. This is an offline tool and does not
run in the JIT.

### Learning effective cycle costs

After the two replay runs above, use the unadjusted CSVs.

```sh
python3 tools/qpu_learn.py build/perf/base/passes.csv build/perf/test/passes.csv --out build/perf/learn
```

The baseline is the original nonnegative fit. Ridge penalizes deviations
from the initial costs after scaling each feature to cycle units. The
conditional model adds texture requests and an extra fill cost for
programs with lookups. Both use a fixed penalty of 0.01. The selected
model chooses between both families at five penalty levels by leaving
out each training program in turn and averaging relative absolute error
equally across programs. It repeats selection inside every outer split.
Only direct frame zero trains coefficients. Steady reverse GL passes
measure WAPE. Role and app splits each hold out all programs of the
tested group. The application split has only two applications.

Read summary.csv by split, model and application. errors.csv contains
individual predictions. spread.csv groups steady GL rows with identical
code IDs and predictors to show remaining variation. costs.json is a
full training fit for inspection, separate from the held-out estimates.
These are effective coefficients. Correlated inputs and partial latency
overlap prevent interpreting them as physical latencies.

### Calibration from lab workloads

Build the replay configuration above with CZ_LAB_SWEEP, CZ_V3D_STALL_BENCH,
CZ_QPU_REPLAY, CZ_SHADER_PACK, CZ_AVATAR_CAT_BENCH and CZ_FOX_BENCH.
Use an idle device and a fresh local directory. Stop on a failed batch.
Save the training capture before starting another replay.

```sh
d=build/lsweep
mkdir -p "$d"
python3 tools/czterm.py --timeout 120 batch -f tests/device/lab_sweep.czb --out "$d/lab_sweep"
python3 tools/czterm.py --timeout 90 get /tmp/qreplay.bin "$d/train.bin"
python3 tools/czterm.py --timeout 120 batch -f tests/device/fx_sweep.czb --out "$d/fx_sweep"
python3 tools/czterm.py --timeout 90 get /tmp/fxlab.txt "$d/fx_sweep/data.txt"
python3 tools/czterm.py --timeout 180 batch -f tests/device/qreplay_reverse.czb --out "$d/qreplay_reverse"
python3 tools/czterm.py --timeout 90 get /tmp/qreplay.bin "$d/test.bin"
cc -std=c11 -O3 -ffp-contract=off tools/qpu_replay.c -lm -o "$d/replay"
"$d/replay" "$d/train.bin" > "$d/predicted.csv"
"$d/replay" "$d/test.bin" > "$d/test.csv"
python3 tools/qpu_compare.py "$d/qreplay_reverse/log.txt" "$d/test.csv" --out "$d/validation"
python3 tools/lab_model.py "$d"
```

The 120 single-worker jobs check event 16 against issued words and the
paired 32-word delta. Launch time includes queue and completion overhead.
Keep all 104 scene draws in v3d.csv. Only the 20 fullscreen draws have
known coverage for this model. The remaining 84 need a raster coverage
model for clipping, depth rejection and overdraw.

The FX generator shares keys and uniforms with the host oracle. The device
draws interpolated vertices and a fixed texture, so the host's per-lane
colour checks are separate. Redirect the complete output to RAM before
USB transfer. The 120 qtrain draws vary four effects, ten padding lengths,
six TMU schedules and two target sizes. Their pixels are incidental.
The 60 code streams exercise the instruction cache beyond the short FX cases.

Fit nonnegative ridge regression to relative event 15 residuals with
equal total weight per family (fullscreen, random, extended). Short
straight-line shaders use estimated coverage, cold fetch counts, last
texture gap and a proxy for scoreboard occupancy from the shader tail.
Extended and application programs use simulated events. The original
simulator assumptions, including TMU latency and quad order, predate
this experiment and were informed by the avatars. No avatar counters
enter the new coefficient fit. scores.csv gives steady per-pass WAPE
and signed bias in percent. Neither measures frame time. The offline
model.json is experimental and does not change JIT decisions.

[Mesa's VC4 trace testing notes](https://docs.mesa3d.org/drivers/vc4.html#trace-testing)
explain why a shader-only corpus misses state-dependent code. Keep the
FX state and real draw traces alongside the synthetic length sweep.
The shape and dispatch examples in the 2019 IIJ seminar on VideoCore
(pp. 23–25) also motivate testing target sizes and separating dispatch
overhead from shader costs.

### Matched experiments and model comparison

First finish the lab calibration above and retain its files locally.
Use the same flags and an idle device. Save the factor capture before
running the avatar batch. The new and original avatar captures must
contain the same programs, uniforms and pass order for this comparison.

```sh
base=build/lsweep
d=build/factors
mkdir -p "$d"
python3 tools/czterm.py --timeout 60 batch -f tests/device/factors.czb --out "$d/factors"
for f in state.txt factor.txt qreplay.bin
do
    python3 tools/czterm.py --timeout 60 get "/tmp/$f" "$d/$f" || exit 1
done
python3 tools/czterm.py --timeout 180 batch -f tests/device/qreplay_reverse.czb --out "$d/qreplay_reverse"
python3 tools/czterm.py --timeout 60 get /tmp/qreplay.bin "$d/test.bin"
cmp "$base/test.bin" "$d/test.bin" || exit 1
cc -std=c11 -O3 -ffp-contract=off tools/qpu_replay.c -lm -o "$d/replay"
"$d/replay" "$base/train.bin" "$d/long-cells.csv" > "$d/long.csv"
"$d/replay" "$d/qreplay.bin" "$d/factor-cells.csv" > "$d/factor.csv"
"$d/replay" "$d/test.bin" "$d/test-cells.csv" > "$d/test.csv"
python3 tools/qpu_compare.py "$d/qreplay_reverse/log.txt" "$d/test.csv" --out "$d/validation"
python3 tools/factor_model.py "$d" "$base"
```

* statesweep runs the 32 combinations of source-over blending, linear
  fog, alpha test, red mask and depth writes in both directions. Each
  state effect averages over the other four bits. The alpha test passes.
* qfactor measures 20 programs at two resolutions in four alternating
  sweeps. Each experiment changes one factor within its own family.
  Locality changes only the diagonal texture stride (0, 1, 4 or 16
  texels) over eight filtered reads. Branch levels 0 through 3 mean no
  branches, 32 never taken, 16 of 32 taken and 32 of 32 taken. Static
  length stays fixed. Taken branches skip eight words each. Placement
  changes the stride between four 80-word blocks with a fixed epilogue,
  four taken jumps and 326 executed words. This probes conflicts without
  assuming physical associativity.
* effects.csv averages each counter per estimated SIMD group, weighting
  draws equally. The optional replay CSV counts distinct normalized
  32-by-32 grid cells per group. No texture identities, dimensions or
  sampler wrap modes are available. Coordinates clamp to the grid.
  Textured random FX rows use a proxy of one cell per group.
* previous uses the saved calibration. refit adds the four new families
  with the same predictors. All seven families have equal total weight
  and the combined weight remains three. expanded adds branches, cells
  and textured instruction fills. The exploratory split model assigns a
  separate fill cost when the code exceeds the 512-word simulated cache
  but mean execution fits and covers less than half the program length.
  This criterion was introduced after reviewing the placement residuals.
  No application counters enter regression. Both validation runs use
  the same shaders, so they measure repeatability on these workloads.
* prior-scores.csv and fresh-scores.csv compare the models on the old
  and new counters. raw_wape refers to the original uncalibrated
  simulator. learned_wape refers to the model named on that row.
  See [hardware results](../BENCHMARK.md) for limitations.
