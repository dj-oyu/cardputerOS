# V3D Lab exploration plan

The two independent tracks are [rendering](#first-wave--26-implemented-experiments-device-validation-pending)
and [standalone compute](#standalone-compute). Both use the same VideoCore IV.
The [hardware profiler](modules/v3d-profiler.md) can measure either lab.
For matched comparisons save the workload, start frame, sample count and
group. Use unprofiled runs for timing and profiled runs to explain differences.


[TinyGL API candidates](TINYGL_API_CANDIDATES.md) is a disposable list of
ideas to revisit during driver work. It does not define supported APIs.

## Design contract

An agent running on the device should be able to write a graphics program for
that same device using familiar OpenGL calls, without a hardware briefing.
Keep the shell experiments, shader IDs, bus addresses, QPU instructions and
tile layouts internal. The lab bypasses TinyGL to isolate hardware behaviour.
Its scene registry is private to the test module.

Keep the existing desktop OpenGL 1.x style for immediate mode. Preserve
glBegin/glEnd and matrix semantics. For programmable work use the OpenGL ES
2.0 and GLSL ES 1.00 vocabulary. Document these as separate subsets. Do not
mix immediate mode into the ES profile or claim conformance. No Python
binding or custom hardware-facing graphics language is planned.

A future on-device runner should supply context creation, viewport, the frame
loop, buffer swaps and cleanup. Give the generating agent a short supported
symbol list, dimensions, one runnable example and a way to see compiler and
GL errors. Test from a clean agent context with no driver headers. Ask for a
textured cube, a translucent overlay and an animated procedural shader.
Record first-run success, retries, unsupported calls, frame time and peak
memory. Require all three to run on the device without hardware-specific edits
before calling the profile ready. The current C lab does not implement this runner.

## First wave — 26 implemented experiments, device validation pending

| Owner and source | Experiments | Question |
|---|---|---|
| Geometry, [geometry.c](../apps/v3d_lab/geometry.c) | terrain, tunnel, ribbon | How do changing projected area, reciprocal W and self-occlusion affect the image? |
| Motion, [motion.c](../apps/v3d_lab/motion.c) | particles, cloth, city, torus, eclipse | How do small triangles, mesh edges, depth bias, rotation and layered discs behave? |
| Diagnostics, [probes.c](../apps/v3d_lab/probes.c) | tiles, depth, overdraw | Do partial tiles, Z interpolation and 1–16 layers behave as expected? |
| Precision, [precision.c](../apps/v3d_lab/precision.c) | subpixel, zfight, seams, perspective, clip | Where do coverage, depth and interpolation diverge from predictions? |
| Integration, [topology.c](../apps/v3d_lab/topology.c) | listquad, strip, fan, winding, reject | Do equivalent primitives match? What changes with culling and submission order? |
| QPU, [rings](modules/v3d-lab-shader.md) and [effects](modules/v3d-fx.md) | rings, plasma, checker, julia, lens | Can the fragment stage sustain periodic arithmetic, integer logic, predication, reciprocal and reciprocal square root? |

See [execution protocol](modules/v3d-lab.md). Each owner maintains one
source file, an expected result and a host test case. The integrator owns
registration, shared headers, driver changes and combined validation.
Use separate build directories, at most four build jobs per agent, and one
device operator. Reserve the hardware for one experiment at a time.

## Second wave — controlled comparisons

Start with the device baseline below. The rows are independently assignable
after their listed dependencies. Each row ends in a standard GL operation
that a future agent could request.

| Workstream | Controlled experiment and success criterion | Candidate OpenGL surface |
|---|---|---|
| Texture fetch | Start with a four-colour 2×2 image and exact quadrant checks. Sweep 16–256 texels, wrap modes, nearest and linear at fixed geometry. Check edges, channel order and perspective. | glTexImage2D, glTexParameteri, texture2D |
| Batching | After texture fetch, draw alternating solid and textured quads in one frame. Sweep 1, 4, 16, 64 draws while holding coverage constant. Check state isolation and ordering. | glBindTexture, glDrawArrays |
| Geometry reuse | Compare expanded and indexed grids, then CPU and QPU transforms with the same projection. Include triangles crossing the near plane. Count unique vertices and compare silhouettes. | glDrawElements, glVertexAttribPointer, glUniformMatrix4fv |
| Blending | Draw two known colours at alpha 0, 0.5 and 1 in both orders. Compare sampled pixels with RGB565 rounding accounted for. Then test additive particles. | glEnable(GL_BLEND), glBlendFunc |
| Offscreen passes | After texture fetch, render a test pattern and sample it on a second surface. Check orientation, cache visibility and edge pixels before blur or bloom. | glFramebufferTexture2D, glCheckFramebufferStatus |
| Coverage | Compare single-sample and 4× MSAA on the same subpixel sweep. Recompute tile dimensions and memory requirements first. Compare edge coverage and time. | GL_SAMPLES, GL_SAMPLE_BUFFERS |
| Shader scheduling | Pair independent ADD and MUL instructions in plasma. Sweep independent work between SFU or TMU issue and consumption. Require matching output before comparing instruction counts and timing. | Same GLSL ES source and uniforms |
| Power and throughput | Sweep viewport area at fixed primitive count, then triangle count at fixed coverage. Separate submission from display. Measure idle wakeups before and after the run. | glViewport, glDrawArrays |

## What to take from PyVideoCore

Use [Idein/py-videocore](https://github.com/Idein/py-videocore) as a source
of implementation and testing ideas. No upstream code is required to build or
run the lab.

* [SGEMM](https://github.com/Idein/py-videocore/blob/master/examples/sgemm.py)
  pairs independent additions and multiplies, stages TMU requests and fills
  delay slots. Compare those scheduling ideas on the same fragment workload.
  Its matrix throughput does not predict LCD frame rates.
* [The checker](https://github.com/Idein/py-videocore/blob/master/videocore/checker.py)
  suggests negative tests for r4 lifetime after SFU operations, register
  dependencies, overlapping writes and branch delay slots. Compare against
  the existing instruction simulator before accepting new shader templates.
* [The assembler](https://github.com/Idein/py-videocore/blob/master/videocore/assembler.py)
  separates instruction encoding from scheduling helpers. Keep this boundary
  inside the backend. Retain the fragment payload, scoreboard and tile-store
  rules specific to graphics. A standalone compute kernel has a different
  launch and completion protocol.

## Device baseline and promotion

1. Record build ID, V3D identification, power state and the existing triangle
   result. Keep raw logs and private screenshots under build/.
2. Run tiles, depth, listquad, strip and fan first. Compare matching pixels
   before trying longer runs. Stop on a timeout, new error bits or corruption.
3. For each experiment save frames 0, 45, 90 and 180 where relevant. Warm up
   once, repeat the same command five times, report median and range of the
   run means. Include the last vertex count, BFC, RFC and ERRSTAT.
4. Compare overdraw with reject at 0, 72, 144, 216 and 288 for 60 frames
   per command. The two series should agree visually. Record timing without
   assuming an early-Z speedup. Compare the shader programs on the same quad.
5. Advance an operation to TinyGL only with a reproducible visual check,
   bounded failure path, known memory cost, standard API mapping and a
   standalone example requiring no knowledge of V3D. Record device findings
   in HW_BRINGUP.md when hardware work is performed.

## Standalone compute

The first 30 programs use one 16-lane QPU. They generate standalone
instruction streams, with no render surface or fragment payload. See the
[runner and device checks](modules/qpu-lab.md). These are correctness
experiments. No device timing or speedup has been established.

| Owner | Implemented programs | Next controlled comparison |
|---|---|---|
| Dispatch and memory | vpmcopy, tmucopy, dual | Compare matched 64-byte DMA and TMU reads. Pair independent add and multiply versus sequential execution. |
| [Math](modules/qpu-math.md) | vadd, dot4, det3, relu, verlet, invlen, softsign, bezier | Compare FPU and SFU error, absolute and relative, including near-zero results. |
| [Images](modules/qpu-image.md) | sobel, median, sharpen, gauss, morph, variance, luma, yuvred | Expand from packed neighbourhoods to adjacent rows, halo handling and RGB565 output. Compare the existing NEON video path. |
| [DSP](modules/qpu-dsp.md) | fftpower, fir9, biquad, goertzel, cubic, haar, autocorr, deglitch | Preserve state across audio blocks, then compare timing and maximum sample error against CPU output. |
| Transforms | frustum, project, radius | Sweep the near plane and check the resulting bounds against CPU geometry. |

### Hardware milestones

1. On one device, confirm the firmware accepts EXECUTE_QPU. Begin with
   vpmcopy, inspect both output guards, then try vadd and tmucopy. Check
   recovery with a normal V3D triangle after successful completion. Stop on
   a timeout or damage to a guard. Record firmware version and build ID.
2. Repeat with larger contiguous batches, varying only bytes or arithmetic
   per request. Compare 1, 4, 16 and 64 vectors. Collect CPU setup, launch
   latency, transfer bandwidth, total elapsed time and output error. Use
   matching scalar and NEON implementations, identical memory layout and
   warmup. Report median and p95 over at least 30 trials.
3. Validate the [host stripe model](modules/qpu-lab.md#candidate-placement) against the firmware reservation. Give workers disjoint VPM regions and serialize access
   to shared DMA engines. Establish a single completion notification across
   all workers. Sweep 1, 2, 4, 8 and 12 QPUs with fixed total work. Check
   idle wakeups after each batch and energy per processed block on hardware.
4. Evaluate blocked matrix multiplication, a full FFT, video conversion
   and a multi-step particle update. Include packing, synchronization and
   fallback overhead when choosing where to use a result in the OS.
5. For future generated apps, use the OpenGL compute vocabulary for a
   separately documented compatibility subset. Map bounded buffer objects,
   GLSL storage blocks, glDispatchCompute and glMemoryBarrier to validated
   jobs. Compute is outside the ES 2.0 graphics profile. No public compute
   binding, arbitrary microcode loading or Python runtime is introduced here.

### Implementation references

* [PyVideoCore vector example](https://github.com/Idein/py-videocore/blob/master/examples/hello_world.py)
  and [driver](https://github.com/Idein/py-videocore/blob/master/videocore/driver.py)
  informed the VPM load/store sequence and the two-address control record.
* [PeterLemon V3D definitions](https://github.com/PeterLemon/RaspberryPi/blob/5783e31ba16353413a9248431da464e37a5619d1/LIB/V3D.INC)
  identify the user request registers SRQPC, SRQUA, SRQUL and SRQCS. TinyGL VADD now uses direct register dispatch on hardware. The lab still uses the firmware path. Never submit a
  second job after an ambiguous firmware timeout.
* [PiFox math](https://github.com/ICTeam28/PiFox/blob/4ae6f73c491347688dadf4bb823015a44d338be3/math.s)
  suggests realistic CPU workloads for the transform group. Its rendering
  path uses a software rasterizer.
* [Microsoft VC4 definitions](https://github.com/microsoft/graphics-driver-samples/blob/de4a2161991eda254013da6c18226f5ea06e4a9c/render-only-sample/roscommon/Vc4Qpu.h)
  provide an independent check on the TMU signal, lane index and A/B
  addressing for VPM DMA. The render sample's emitter and disassembler
  are useful references for future instruction diagnostics.

All references were consulted as text. The kernels are built from the
project's C instruction helpers. There is no new third-party dependency.

## CPU and QPU ping-pong pipeline

Use two independent, cache-line-aligned slots for streaming work. The CPU
prepares slot B while the QPU consumes slot A. After completion the CPU
consumes A and refills it while the QPU works on B. Prime and drain explicitly.
A single dependent query still pays both stages. Keep invariant inputs in
one shared read-only allocation across both slots. Account for both slots,
guards, padding and scratch space under the ELF 8 MiB GPU budget and the
3 MiB DMA-pool reserve on main. No new hardware-specific application API.

- Give each slot one owner. Clean CPU-written ranges and clean/invalidate
  the output before submission. Check the completion of the entire group,
  then invalidate output before CPU consumption. Quarantine all referenced
  allocations on ambiguous completion. Do not recycle a slot on a timer.
- Keep GL-visible ordering and barriers. The [GL compute path](modules/webgl.md)
  and benchmark now share the two-slot scheduler. A scaled sum uses NEON
  to produce the next operand during QPU execution. GL also retires the
  preceding output slice while the current ticket is outstanding. Compare
  end-to-end dispatch times at equal sizes and worker counts, including
  the final drain. Hardware timing is pending.
- Prefer PC-side layout conversion for static Maps data. The current CPU
  query composition and normalization are once per query. Avoid repeating
  the candidate transpose in vector_qpu.c for each search. Compare a
  prepacked index with row-major NEON including storage and load costs.
- Keep results in QPU registers when another operation consumes them
  immediately. CPU preprocessing is useful when it reduces work or bytes,
  or fits under the previous batch without extra DRAM passes.

### Placement hypotheses and tests

Only FP32 array addition has a measured CPU advantage here. In the
[hardware log](HW_BRINGUP.md), 65,536 elements took about 474 us on
resident NEON arrays and 2,899.5 us on the two-worker VADD driver in
separate runs. This includes driver overhead on the QPU path. It does
not measure instruction latency or concurrent throughput.

| Work | First implementation to compare | Reason |
|---|---|---|
| One-pass subtract, multiply, min/max, clamp, AND/OR/XOR | NEON | Little arithmetic per load/store, like VADD. Retest if fused into the QPU kernel. |
| Full-width integer product, integer widening and narrowing with saturation | NEON MUL, SMULL, SQXTN | VC4 mul24 does not cover arbitrary 32-bit operands. Check overflow semantics. |
| Short sums, min/max and filter masks | NEON ADDV, UMAXV, FADDP, comparisons | Horizontal reductions and host decisions can avoid a full readback. |
| Interleave, transpose and byte reorder | Avoid at runtime, then NEON ZIP, UZP, TRN, TBL | Fold into the producer when the consumer requires a different layout. |
| Branching, variable-length records and sparse candidate selection | Scalar CPU with NEON for dense spans | Reduce candidate count before dispatch. |
| Many independent dots, transforms or filter chains with reused inputs | QPU and NEON | Cross-over unknown. Compare whole fused chains and include memory traffic. |

Use [Arm Advanced SIMD](https://arm-software.github.io/acle/neon_intrinsics/advsimd.html)
and [VC4 AG100-R tables 12–13](https://docs.broadcom.com/doc/12358545#page=35)
for operation coverage. For each candidate compare CPU-only, QPU-only,
serial CPU then QPU, and two-slot overlap on identical data. Record
first-result latency, steady-state time per batch, final drain, p50/p95,
bytes copied and cache maintenance. Include a warm and cold run, tails
and alias tests. Compare against the fastest complete path. Treat a
difference within 5% as a provisional tie only if repeated runs are
stable. Record CPU cores, QPU workers, clocks and shared bandwidth effects.
Do not derive execution overlap from the number of queued jobs.

## Practical compute trials

Voice observations below come from the separate CardputerOS revision
`66359ef` (lib/nn/nn.c, lib/nn/tts.c, docs/modules/nn.md and
docs/HW_BRINGUP.md runs 84–85). This graphics branch has no NN binding.

* **Reading and speech.** Profile attention first. Both models call
  cz_nn_attend and share the 4×16 FP32 cz_nn_gemm result tile. For the
  score product use inner widths 48 (tts) and 64 (yomi). Map 16 output
  columns to lanes, reuse packed keys, and amortize launch across many
  tiles. Compare against four-core NEON including packing, dispatch and
  synchronization. Keep the CPU path for small inputs and exact checks.
  Separate QPU multiply and add may round differently from CPU fused
  operations. Compare kana, accents, phonemes and pitch before evaluating
  waveform differences. The prior run found attention dominant above
  about 60 characters in yomi. Profile the timbre stage before assuming
  the same bottleneck in tts.
* **First sound.** In run 85, codec startup took about 630 ms of 800 ms.
  Compare prestarting the codec during inference against the current path.
  Measure cancellation, energy and idle shutdown. This trial is independent
  of GPU acceleration.
* **Video preview.** Fuse I420 conversion, scaling and RGB565 packing for
  a 320×170 frame. Compare panel-ready time with services/video/csc_neon.c
  including chroma edges and stride handling. Keep the existing decoder.
* **Audio spectrogram.** Batch 256/512-point transforms from recorded audio
  and compare band energies with CPU results. Test live display only after
  measuring latency and audio underruns. A single fftpower butterfly does
  not establish full FFT performance.
* **Photo and document viewer.** Compare tiled thumbnail scaling, sharpening
  and edge enhancement with CPU output. Include tile halos and account for
  full-frame reads and writes in the energy measurement.

## Offline map trial with Cap LoRa-1262

The available accessory is M5Stack U214. This is a proposed workload.
No Cap driver is assumed. Use the [Cap pinout](https://docs.m5stack.com/ja/cap/Cap_LoRa-1262)
together with the [Zero connector table](https://docs.m5stack.com/ja/CardputerZero).
The GPIO numbers in the Cap page's Adv example belong to a different board.
Follow the manufacturer's instructions to power off before changing the
Cap and attach its LoRa antenna before connecting or powering it.

The [Maps app](https://github.com/dj-oyu/cardputer-maps/blob/main/docs/modules/maps.md) now provides a CPU reference for step 1.
It embeds the test town so the same replay works without SD map files.
The private SD image adds OSM streets and optional PLATEAU boxes.
A physical receiver and GPU benchmarks remain open.

For the first compute experiment, use the same local Tokyo data and replay
on each backend. The initial snapshot has 305 boxes (2,440 corners).
At the first fix, 131 footprints intersect the 320 by 106 viewport at
4 m/px before extrusion. Include a margin for raised roofs when culling.
Compare all corners with CPU-selected candidates at 1, 2, 4 and 8 m/px.
Transform local XYZ to screen space using one fixed camera matrix per frame,
then repeat while rotating the view. Compare scalar, NEON and QPU outputs
against a double-precision reference within one pixel. Keep drawing identical.
Measure preparation, cache maintenance, dispatch, completion, readback,
drawing and LCD transfer separately, plus total frame time and energy.
For static north-up panning, include cached geometry with translation only.
Maps now batches roads, polygons and footprints using CPU, NEON or multiple
QPUs. Per-vertex clipping runs with the transform. The CPU reduces clip
masks and extrudes roofs. Hardware measurements are pending.

1. **Replay first.** Feed synthetic NMEA RMC and GGA sentences through a
   portable parser. Test checksums, invalid fixes, loss of updates and
   recovery. Use invented roads and POIs on a small SD test map. Check
   north-up panning, zoom, track history, a stale-fix marker and return
   to a saved waypoint. Keep personal coordinates out of fixtures and logs.
2. **Live position.** The ATGM336H-6N uses UART at 115200 8N1 by default.
   Cap pin 14 feeds GPIO15 RX and pin 12 receives GPIO14 TX. The current
   [mini UART console](../kernel/core/console.c) owns both pins. Plan an
   explicit boot-time port selection so NMEA never enters the shell and
   debug output never reaches the GNSS receiver. Keep USB console access
   independent. Verify HAT power (M5IOE1 PYG13) and Grove routing before
   enabling reception. Start receive-only. Stop redrawing when stationary.
3. **Rendering experiment.** Keep position filtering, tile lookup, labels
   and nearby POI selection on the CPU. Preproject tile geometry locally,
   subtract a nearby origin before FP32 conversion, then compare batched
   QPU transforms with NEON at fixed coverage. Compare direct V3D road
   triangles against CPU drawing on the same 320×170 view. Measure movement
   and idle power separately. Try heading-up rotation and shaded relief
   only when the baseline is readable and responsive.
4. **Optional extensions.** Filter POIs by distance before ranking text
   embeddings. A physics demo can replay the synthetic road mesh. Peer
   locations require a second compatible radio and explicit sharing.
   Keep LoRa TX off for navigation. For later SX1262 work, validate SPI0
   arbitration with the LCD (CE0) and radio (CE1), GPIO26/23/22 for
   reset/IRQ/busy with PYG1 in GPIO mode, and the Cap antenna switch.
   Check local radio requirements before enabling transmission.

## Place search experiment

The [text search](https://github.com/dj-oyu/cardputer-maps/blob/main/docs/modules/maps-places.md) uses terms and distance. Keep
that baseline and compare it with a small synonym table before adding
semantic scoring. Use the same local extract and the same eligible places
for each run. Measure exact names, category synonyms and mixed intents
separately. Record the share of queries with a relevant result in the first
five, time to first page and energy per query.

The [offline prototype](https://github.com/dj-oyu/cardputer-maps/blob/main/docs/modules/maps.md#vector-search-and-benchmark) now runs
the same 64-component search on NEON or a standalone QPU kernel. Hardware
measurements are pending. The PC precomputes normalized vectors for facilities and
a short query vocabulary with the same encoder. Transfer both as
private SD data. Combine known query vectors on the device and renormalize,
falling back to literal search for unknown terms. This covers a controlled
vocabulary. Arbitrary text needs a compatible query encoder. Keep exact
name hits, enforce explicit constraints using verified attributes and use
walking distance to rerank a short list. Missing facility attributes stay
unknown. Never infer opening hours or accessibility from similarity.

At 1,238 rows and 64 components, an exhaustive scan takes 79,232 multiply
accumulates. Compare NEON with QPU using the same precision and include
packing, synchronization, DMA and result selection. Repeat with larger
synthetic tables to find the crossover. Use QEMU for correctness only,
since host-side DMA emulation affects I/O timing.
