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
