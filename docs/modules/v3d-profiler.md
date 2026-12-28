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

### Clock-controlled captures

Build the matched experiment configuration with CZ_CLOCK_BENCH added.
Keep build/factors from the preceding procedure, including test.bin,
model.json and the replay and footprint CSVs. Use the same program
generators and inputs. The lab reuses those simulator predictions and
checks the avatar capture byte for byte before pairing new counters.

On an idle board, run the following once per mode. Keep transfers
outside the hold. The batch releases the hold before printing the log.
After any interruption issue benchclock dynamic. A one-shot timer also
requests release after 180 seconds. Verify the device build and port
before starting. Use czterm.py --port when multiple boards are attached.

```sh
set -e
for mode in 250 300 dynamic
do
    d=build/clocks/$mode
    python3 tools/czterm.py batch "benchclock $mode" --out "$d/request"
    python3 tools/czterm.py --timeout 100 batch -f tests/device/clock_lab.czb --out "$d" || {
        python3 tools/czterm.py run "benchclock dynamic"
        exit 1
    }
    for file in clock.txt qreplay.bin state.txt factor.txt vsweep.txt qtrain.txt qsweep.txt fxlab.txt
    do
        python3 tools/czterm.py --timeout 100 get "/tmp/$file" "$d/$file"
    done
    python3 tools/clock_lab.py "$d" build/factors
done
python3 tools/clock_scores.py build/clocks --frozen build/factors
```

qclocklog reserves 8,192 rows only while recording. Each captured CT1
draw has a start time, render duration in microseconds and two measured
V3D rates in Hz. The mailbox calls bracket the render counter window.
They can influence workload pacing and governor decisions. ARM and core
are sampled every 64 draws, with zeros elsewhere. Frequencies are
snapshots and cannot exclude an intervening transition. Standalone SRQ
jobs have no CT1 samples. The verifier requires all 6,890 rows with no
drops or errors and a ±2 MHz tolerance on every fixed V3D sample. The
dynamic run counts transitions larger than 4 MHz across a draw.
benchclock status prints target=0 for a read-only query. Consult the
request log for the requested rate and possible low ARM fallback.

frequencies.csv counts observations by phase. steady.csv sums CT1 time
for the same steady fullscreen draws as the WAPE comparison. It excludes
mesh draws and first frames. scores.csv compares every training and test
condition. frozen uses the preceding factor model. previous uses the
original three training families refitted per mode. refit, expanded and
split use all seven. pooled weights modes and families equally. No
avatar data trains these coefficients. See [results](../BENCHMARK.md).

### Testing cache hypotheses offline

Use the captures and per-clock fits above. Request a third output from
the replay program to collect alternate cache counters in one simulation.

```sh
set -e
d=build/cachefit
mkdir -p "$d"
cc -std=c11 -O3 -ffp-contract=off tools/qpu_replay.c -lm -o "$d/replay"
"$d/replay" build/lsweep/train.bin "$d/long-cells.csv" "$d/long-cache.csv" > "$d/long.csv"
"$d/replay" build/factors/qreplay.bin "$d/factor-cells.csv" "$d/factor-cache.csv" > "$d/factor.csv"
"$d/replay" build/factors/test.bin "$d/test-cells.csv" "$d/test-cache.csv" > "$d/test.csv"
python3 tools/cache_model.py build/clocks "$d"
```

The instruction model evaluates 1, 2, 4 and 8 ways with LRU replacement
at a fixed 64 lines of eight words per slice. Each four-group batch
shares one representative instruction stream. The texture model uses
all groups and approximates tiled addresses by interleaving the bits of
normalized grid coordinates. It tracks 16, 32, 64 or 128 cells per slice
with four ways. These are effective models. QRP1 lacks texture identity,
layout and dimensions. It cannot reconstruct the actual texture addresses.

Select parameters on 96×64 lab draws, minimizing absolute event error
per estimated SIMD group with equal family weights. Fit nonnegative
texture delay coefficients for exposed issue latency and cell fills.
Check events on 256×128 draws with the same program set in lab.csv.
Then fit fragment costs on all 6,364 lab draws for each clock mode.
The short FX approximations remain unchanged. Compare the existing
expanded and split fits with the new instruction-only and combined
models in scores.csv. events.csv reports steady GL event errors separately
because correlated coefficients can hide an inaccurate event predictor.
models.json stores all calibration results before avatar scoring.

### Replay with texture descriptors

Use qreplay textures to opt into QRP2. qreplay start still writes QRP1.
Each record adds two little-endian u32 values per lookup after the user
uniforms. The first is the one-based index of the earliest lookup in
this pass using the same backing store. The second is TMU parameter 1,
including the dimensions and sampling mode. Parameter 0, bus addresses
and texels are excluded. As before, use only trusted local captures.

The fullscreen user path uses RGBA8888 level zero, clamp-to-edge on both
axes and matching nearest or linear min/mag filters. The PC reconstructs
LT or T microtile offsets using the driver's size thresholds and odd-row
ordering. Linear reads consider four taps, even at a zero interpolation
weight. Each 16-lane request visits each distinct 64-byte microtile once
and uses separate tags for distinct backing stores. Physical placement,
actual replacement and interleaving remain unknown. Sample values still
return transparent black. Dependent lookups may therefore follow a
different path from hardware.

Use an idle board, the preceding diagnostic build and the original
QRP1 reference files. Fetch each capture before starting the next one.

```sh
set -e
d=build/textrace
mkdir -p "$d"
cc -std=c11 -O3 -ffp-contract=off tools/qpu_replay.c -lm -o "$d/replay"
for n in long factor test
do
    python3 tools/czterm.py --timeout 120 batch -f "tests/device/texture_$n.czb" --out "$d/$n"
    python3 tools/czterm.py --timeout 90 get /tmp/qreplay.bin "$d/$n.bin"
    case "$n" in
        long) ref=build/lsweep/train.bin ;;
        factor) ref=build/factors/qreplay.bin ;;
        test) ref=build/factors/test.bin ;;
    esac
    python3 tools/qpu_trace.py "$d/$n.bin" "$ref" "$d/$n-samplers.csv"
    "$d/replay" "$d/$n.bin" "$d/$n-cells.csv" "$d/$n-cache.csv" > "$d/$n.csv"
done
python3 tools/qpu_compare.py "$d/test/log.txt" "$d/test.csv" --out "$d/validation"
python3 tools/cache_model.py build/clocks build/cachefit --fresh "$d"
python3 tools/cache_model.py build/clocks "$d" --fresh "$d"
```

Compare the both rows of scores.csv and the new_wape column of events.csv
between directories. The fresh run uses the dynamic fit without updating
coefficients from application data. Reusing new descriptors for earlier
runs assumes identical bindings. The QRP1 projection check validates
code, uniforms, order and geometry only.

### TMU line sweep

After generating the QRP2 captures above, rebuild the host replay and run

```sh
d=build/lines
mkdir -p "$d"
cc -std=c11 -O3 -ffp-contract=off tools/qpu_replay.c -lm -o "$d/replay"
for n in factor long test; do
    "$d/replay" "build/textrace/$n.bin" "$d/$n-cells.csv" "$d/$n-cache.csv" "$d/$n-lines.csv" > "$d/$n.csv"
done
python3 tools/line_model.py build/clocks "$d" --fresh build/textrace --normalized build/cachefit
```

The optional lines CSV requires QRP2. Each bBkK column counts fills for B bytes per line and K KiB per slice, four-way LRU. The 64 B / 8 KiB trace must reproduce t128 exactly. The four controls change layout, texture identity, dimensions or filtering individually. uv64 and uv128 reuse normalized traces with 64 or 128 cells. Texture base addresses use the same set offset, an assumption beyond what 4 KiB alignment guarantees for the largest cache.

Each clock mode selects the lowest family-balanced TMU wait MAE per group on textured 96-wide lab draws from the 16 grid entries. The validation column uses 256-wide draws for wait only. Cycle regression uses the full lab corpus for each candidate. scores.csv reports steady GL app errors after freezing the fits. A blank TMU WAPE means zero measured wait.

### Direct TMU miss calibration

Repeat the TMU line sweep with d=build/misses and the current replay binary.
Run the following in place of the last Python command.

```sh
python3 tools/miss_model.py build/clocks build/misses --fresh build/textrace
```

geometry.csv compares event 25 directly to simulated fills without scaling.
The w suffix gives associativity (default 4). Selection uses family-balanced
absolute errors per group on textured 96-wide lab draws only. The 256-wide
draws validate geometry and wait. Cycle regression still uses all lab sizes.
The model assumes three independent caches starting cold per pass.

In miss-scores.csv, wait uses the prior four-way wait-based selection and
miss uses the selected geometry. Both use simulated fills exclusively at
prediction time. The diagnostic row uses actual misses during fitting and
evaluation and must stay out of deployment. residual_per_miss is measured
wait minus the diagnostic issue term, summed and divided by measured misses.
It is a signed model residual and includes issue-model error. Zero denominators
give empty cells. miss-models.json contains all three fits per clock mode.

### Dynamic issue diagnostics

After direct miss calibration, rebuild the host replay and run

```sh
mkdir -p build/ipc
for n in long factor test; do
    build/misses/replay "build/textrace/$n.bin" --issue "build/ipc/$n-issue.csv" > "build/ipc/$n.csv"
    cmp "build/ipc/$n.csv" "build/misses/$n.csv"
done
python3 tools/issue_model.py build/clocks build/misses build/ipc --fresh build/textrace
```

The optional issue trace records nonsequential PCs, SFU writes, first r4 reads three words later, register-file reads two words after a write and accumulator reads one word later. These are encoded dependencies regardless of predicate outcomes. See the [historical pipeline notes](https://github.com/hermanhermitage/videocoreiv-qpu#instruction-and-register-pipeline) for the distinction between register files and accumulators.

The serial column models each group's line accesses in sequence through one four-way instruction cache per slice. The divergent column counts line transitions differing from the first group's line at the same ordinal, up to 4096 transitions per group. It ignores missing tails on shorter followers. Neither counter models real arbitration. Only serial enters the fetch fit. The operands fit uses jumps, sfu, raw2 and acc1. Both fits zero-fill unavailable features for short lab draws. Effective IPC is event 16 divided by four times event 15. The script requires the original baseline coefficients to reproduce exactly.

### Matched issue sweep

Use the clock lab build. For each of 250, 300 and dynamic, set benchclock
to the requested mode, run tests/device/qissue.czb with czterm batch and
retrieve /tmp/issue.txt, /tmp/clock.txt and /tmp/qreplay.bin with czterm get
under build/issuehw/<mode>. Release with benchclock dynamic on interruption.
After direct miss calibration and dynamic issue diagnostics, run

```sh
d=build/issuehw
build/misses/replay "$d/250/qreplay.bin" --issue "$d/issue-issue.csv" > "$d/issue.csv"
build/misses/replay "$d/250/qreplay.bin" "$d/issue-cells.csv" "$d/issue-cache.csv" > "$d/check.csv"
cmp "$d/issue.csv" "$d/check.csv"
python3 tools/issue_model.py build/clocks build/misses build/ipc --fresh build/textrace --sweep "$d"
```

Each axis holds issued words fixed across six levels. The path mask tests
pixel X bits on equal-length arms. It changes the mix of taken branches
and fetch locations as well as the simulated path overlap. The target
axis moves a 32-word block within a fixed 128-word interval. The register
axis replaces a fraction of scratch accumulator destinations with ra3 at
a fixed two-word producer-consumer distance. The SFU axis consumes r4 at
distances 3 through 15. Compare combined against matched to isolate training
coverage, then matched against paths to add early r4 and divergent counts.
The extra model uses the original miss model features with the new draws.

### Branching shader alignment

In the clock lab build, qalign 0..7 sets a diagnostic prefix on subsequent
user shader selections containing branches with enough space. The DMA base
remains 64-byte aligned. Relative targets shift with the whole program.
Each NOP is executed, so measured changes include the extra issue cost.
Both direct and GL submissions use the setting. Reset with qalign 0.
For each n in 0 4 2 6 1 5 3 7 0 use a new directory p<n> (r0 for the repeat).

```sh
python3 tools/czterm.py batch "benchclock 300" "qalign $n" --out "$d/request"
python3 tools/czterm.py --timeout 60 batch -f tests/device/qalign.czb --out "$d"
python3 tools/czterm.py get /tmp/clock.txt "$d/clock.txt"
python3 tools/czterm.py get /tmp/qreplay.bin "$d/qreplay.bin"
```

On interruption restore qalign 0 and benchclock dynamic. Run
`python3 tools/qpu_align.py build/alignhw` after all nine batches.
The report covers steady GL fullscreen draws only, with render times from
the clock log. It checks the full QRP2 inputs and code against p0 except
for the expected prefix, plus direct versus GL pixel checks and clocks.

### Shared instruction fetch replay

After direct TMU miss calibration and the matched issue sweep, use

```sh
d=build/fetch
mkdir -p "$d"
cc -std=c11 -O3 -ffp-contract=off tools/qpu_replay.c -lm -o "$d/replay"
for n in long factor issue test; do
    input=build/textrace/$n.bin
    if [ "$n" = issue ]; then input=build/issuehw/250/qreplay.bin; fi
    "$d/replay" "$input" --issue "$d/$n-issue.csv" "$d/$n-fetch.csv" > "$d/$n.csv"
done
python3 tools/fetch_model.py build/clocks build/misses "$d" build/issuehw --fresh build/textrace
```

Within a batch of four adjacent groups the simulator orders line transitions
by issue word plus accumulated fetch stalls. Each of three slices keeps its
own 64-line four-way LRU. A miss allocates immediately, matching outstanding
requests join the fill, and requests blocked by a full queue retry at the
next completion. Models 0 through 2 allow one, two or four outstanding fills.
Model 3 uses two with consecutive starts four words apart. A fill takes five
word times by assumption. Per-group delays add up in QPU cycles. Each batch
starts together except for the explicit stagger. There is no cross-batch
overlap, TMU feedback or arbitration between slices. The trace rejects more
than 4096 line transitions per group.

The cost fit replaces the representative miss feature with aggregate wait
divided by 80 cycles (four consumers times 20 cycles), retaining raw fill
counts for event 21. Only width 96 of qissue enters the fit. Blend interpolates
single and pair predictions using relative least squares after removing
their respective means within the width-96 path sweep. validation.csv reports
width-256 medians. scores.csv uses frozen models on steady GL app captures.

### Instruction fetch and TMU overlap

Use the clock lab configuration. Repeat the qissue capture procedure with
tests/device/qoverlap.czb, retrieving overlap.txt, clock.txt and qreplay.bin
under build/overlap2/<mode>. Rebuild the replay tool and regenerate the four
shared-fetch traces above in build/overlap2/fetch. The concurrent columns
count simulated fetch stall cycles while at least one TMU result remains
unconsumed. They include requests whose data may already be available.

```sh
d=build/overlap2
r="$d/fetch/replay"
"$r" "$d/250/qreplay.bin" --issue "$d/overlap-issue.csv" "$d/overlap-fetch.csv" > "$d/overlap.csv"
"$r" "$d/250/qreplay.bin" "$d/overlap-cells.csv" "$d/overlap-cache.csv" "$d/overlap-lines.csv" > "$d/check.csv"
cmp "$d/overlap.csv" "$d/check.csv"
python3 tools/overlap_model.py build/clocks build/misses "$d/fetch" build/issuehw "$d"
```

Use --fresh with a separate texture_test.czb capture prepared as for the
texture replay. The analysis checks all eight signal distances per draw,
program order, identical captures across modes and clock records. Each slot
has 48 words. Shift only the load signal to change the gap. Padding after
the eight slots changes total program length. All draws sample the same
128-square texture and ignore the result. The stride changes spatial reuse.

The base fit repeats the staggered model. Augmented adds only 96-wide
overlap trials. Split assigns separate costs to concurrent and other fetch
waits. Traffic uses the product of predicted instruction and TMU fills
divided by their sum as a shared traffic estimate. Both includes both
features. No measured misses or app results enter the features.

### Shared L2 replay

After the overlap sweep, run the following with QRP2 inputs.

```sh
d=build/l2
mkdir -p "$d"
cc -std=c11 -Wall -Wextra -Werror -O3 -ffp-contract=off tools/qpu_replay.c -lm -o "$d/replay"
for n in long factor issue overlap test; do
    input=build/textrace/$n.bin
    case "$n" in
        issue) input=build/issuehw/250/qreplay.bin ;;
        overlap) input=build/overlap2/250/qreplay.bin ;;
    esac
    "$d/replay" "$input" --l2 "$d/$n-l2.csv" > "$d/$n.csv"
done
python3 tools/overlap_model.py build/clocks build/misses build/overlap2/fetch build/issuehw build/overlap2 --fresh build/overlap2/fresh --l2 "$d"
```

The L2 trace uses the representative instruction stream from each quartet
and all TMU requests in replay order. It checks the incoming L1 fills
against i4 and b32k4w8. Each modeled 64-byte L2 cache starts cold per
draw. LRU evictions count the type of victim separately for instruction
and texture fills. The sweep crosses 8 through 64 KiB with one through
eight ways and adds a half-page code offset for the four-way candidates.
QRP2 omits physical addresses. Uniform traffic, concurrent slice ordering,
prefetch and external invalidations are absent from this approximation.

geometry.csv selects by event 29 WAPE using width 96 only. The l2 and
evictions fits replace the earlier shared traffic estimate with simulated
fills and optionally cross-type evictions. accounting.csv independently
checks observed event totals for the overlap and fullscreen render logs.
Hardware counts are excluded from runtime features.

### Instruction-only L2 sweep

Use the clock lab build. Follow the qissue procedure with tests/device/qfetch.czb
and save fetch.txt, clock.txt and qreplay.bin under build/fetchhw/<mode>.
The 36 programs cover 12 lengths and three paths. Fixed and alternating
branches use equal-sized arms, controlled by a zero mask or bit 2 of X.
The straight path executes the entire program. No texture requests are issued.

```sh
d=build/fetchhw
mkdir -p "$d"
cc -std=c11 -Wall -Wextra -Werror -O3 -ffp-contract=off tools/qpu_replay.c -lm -o "$d/replay"
"$d/replay" "$d/250/qreplay.bin" --l2 "$d/fetch-l2.csv" > "$d/fetch.csv"
"$d/replay" "$d/250/qreplay.bin" --ilines "$d/fetch-paths.csv" > "$d/fetch-check.csv"
cmp "$d/fetch.csv" "$d/fetch-check.csv"
"$d/replay" build/overlap2/fresh/qreplay.bin --ilines "$d/test-paths.csv" > "$d/test-check.csv"
cmp "$d/test-check.csv" build/misses/test.csv
python3 tools/fetch_sweep.py "$d" --build build
```

Omit --build to evaluate only the sweep without the previous app and cost
model artifacts. geometry.csv reports the former serial L2 model and
paths.csv compares associativity at 16 KiB. Each batch merges up to twelve
executed paths in order of line transitions, four groups per slice. Slice
misses enter a shared LRU cache. The 4096-transition limit is checked.
This is an ordering hypothesis without arbitration, timing or uniform fills.
Select by event 29 WAPE at width 96 and report width 256 separately.
Application scores keep the earlier cycle coefficients fixed and change
only the L2 estimate for passes without texture lookups.

The final peak_lines column of --ilines is the maximum number of distinct
64-byte instruction lines touched by any one batch of up to twelve paths
in a draw. Divide by 16 to obtain KiB. This union includes lines evicted
before the batch ends. It is neither a measurement of concurrent residency
nor an estimate of the texture or uniform footprint.

Use tests/device/jit16.czb on the clock lab build for a 250 MHz run with
the embedded pack disabled. Record log.txt and retrieve /tmp/clock.txt
and /tmp/qreplay.bin after each run. The batch leaves the pack disabled.
Use shcache pack-on to restore it and benchclock dynamic if interrupted.
Compare frame zero separately because it includes lazy compilation.

### PC reference for fullscreen fragment shaders

From the repository root on Linux, use separate directories for each run.
Freeze the first directory before changing the compiler. Use repository
sources only. Never install the output as a device shader cache.

```sh
python3 -B tools/jit_search.py build/bank-reference -j4
# After a compiler change
python3 -B tools/jit_search.py build/bank-current --jit-only -j4
python3 -B tools/jit_gap.py build/bank-reference build/bank-current build/bank-gap.csv
```

Each case has input.glsl, jit.hex and best.hex (one 64-bit QPU word per
line), sampled RGBA and depth in pixels.bin, and a search.csv trace.
Pattern 0 uses the JIT itself. Patterns 1–256 encode an eight-bit mask
(pattern minus one, low bit first, set means prefer B) for ties only.
--quick tries eight alternatives for smoke testing. --jit-only skips the
search, so only jit.hex is meaningful for comparison. The gap tool needs a
complete reference and checks input and pixel identity across runs.

The grid varies register preferences, keeping instruction selection and
scheduler rules fixed. The PC reference minimizes issued words over
36 simulated groups of 16 lanes, subject to no increase in static length
or peak_lines relative to the original JIT. Break ties by peak lines,
then static length. The new JIT can exceed those budgets. Inspect those
columns alongside gap (new minus reference issued words). L2 fills model
instruction fetches only. Three uniform sets, synthetic TMU values and
sampled coordinates are probes for equivalence, not a proof or a timing
oracle. This uses base fullscreen programs, not all specialized variants
or the hardware capture inputs. No search runs in production.

### Schedule, constants, rematerialization and loop search

Use --loops on both runs to add eight recurrence shaders. --axes runs the
4×4×4×4 product with the production bank policy. --joint also runs the
original 256 bank masks, for 512 candidates including the shared baseline.
It does not multiply the two grids. Keep the reference directory unchanged.

```sh
python3 -B tools/jit_search.py build/full-reference --loops --joint -j4
python3 -B tools/jit_search.py build/new-jit --loops --jit-only -j4
python3 -B tools/jit_gap.py build/full-reference build/new-jit build/jit-delta.csv
```

IDs 257–511 encode the four policy indices in pattern minus 256, two bits
per index in table order, least significant first. Zero on an axis keeps
the normal compiler behavior. Each search.csv also lists decoded indices.

| Index | 1 | 2 | 3 |
|---|---|---|---|
| schedule | prefer ADD | reverse critical path ties | favor constrained ports |
| constants | swap weighted-use cutoffs 1 and 2 | require >4 | cap at eight registers |
| remat | gap ≥8 | gap ≥32 | gap ≥128 |
| unroll | zero optional budget | 80 | 320 |

Schedule alternatives add a candidate on blocks of at least three ops.
Rematerialization copies an eligible single-definition arithmetic expression
before a distant last use in the same block. Gaps count intervening IR ops.
It is confined to host search. Mandatory expansion and hard limits still
apply to loops. Compare best.hex (no growth) with roomy.hex (permit growth
up to 320 words and 40 lines for small programs). Both minimize issued
words on the sampled paths. jit_gap.py also compares cycles.hex for scored runs.
The reference must have no rejected candidates. Check rejected.txt for
validation, simulation, pixel/depth, accounting or compile errors (1–5).

### Cycle ranking and replay

jit_search.py keeps a second winner, cycles.hex, under the same static word
and peak line limits as best.hex. Minimize predicted_cycles, breaking ties
by issued words, peak lines, static words and pattern. Keep model.sha256
with each run. jit_gap.py checks the scoring sources match before comparing.
The 36 sampled groups use synthetic texture descriptors. This ranks paths
on the PC and does not run a simulator during device compilation.

tools/jit_cycles.h estimates aggregate fragment QPU cycles (event 15).
It traces executed paths, models staggered fetch across four streams per
slice, accounts for mixed instruction and texture L2 evictions, and weights
exposed and overlapping fetch stalls, TMU and scoreboard waits with frozen
250 MHz fits. These components are estimates. They cannot be added to CPU
time to predict elapsed draw time.

For a captured QRP2 stream run:

    cc -std=c11 -O3 -Wall -Wextra -Werror -ffp-contract=off tools/qpu_replay.c -lm -o build/replay
    build/replay qreplay.bin --cycles >cycles.csv

Match by draw index. Texture contents are absent and replay returns transparent
black. Texture-dependent branches and subsequent lookups can therefore differ
from the hardware paths.
