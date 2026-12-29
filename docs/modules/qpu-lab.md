# QPU Lab

The shell command lists 30 trusted programs. Use the following sequence on
a device with the graphics benchmarks stopped.

~~~sh
qpulab list
qpulab vpmcopy
qpulab vadd
qpulab tmucopy
qpulab all
~~~

The last command runs each program once, stops on failure and checks Ctrl+C
between jobs. An individual command uses a deterministic input. PASS means
the two adjacent guard rows survived and each of the 16 results matched
the scalar reference. The printed instruction count includes setup and
termination. launch_us includes the mailbox round trip, cache flush request,
DMA and kernel execution. It excludes program generation and verification.
The fixed small batch measures bring-up latency, not sustained throughput.

## Parameter sweep

With `-D CZ_LAB_SWEEP`, run `qpulab sweep` on idle hardware. Each of the
30 jobs runs four times. Pattern 0 uses the original deterministic
pseudorandom input and pattern 2 repeats −1, 0, 1. Each input runs with
the original code and with a 32-word prefix. The prefix loads 0.5 into
r1 and alternates 16 additions and 15 multiplications reading r1 and
writing temporary accumulators. It adds no memory requests. The original
program still produces the result and the usual lane and DMA guard checks
run on every submission.

The sweep uses the direct scheduler queue (SRQ) with two uniform words
and enables the core counter group. The normal command retains its
firmware mailbox path. Each verified job prints
one `qsweep` line. The key `rows` counts 64-byte input vectors, including
one vector for the direct TMU copy. The key `words` includes the prefix
length `pad`. The counters `valid`, `tmu`, `ic`, `vdw` and `vcd` are valid
instruction cycles, TMU wait cycles, instruction cache misses, VDW wait
cycles and VCD wait cycles (events 16, 17, 21, 26 and 27). Compare
padded and unpadded cases within a job and pattern. Keep standalone
SRQ timing separate from fragment rendering. Only a complete run
prints `qsweep done=120`.

## Job layout

The internal registry in apps/qpu_lab/program.c supplies emitters and
independent C references. The CPU reserves nine rows of 16 FP32 inputs (576 bytes).
Each VPM job loads only its declared prefix of one through nine rows.
Each lane reads one column into consecutive registers starting at ra0. The kernel leaves its result in r0. A VPM
write followed by DMA stores one 64-byte row. The store wait precedes
the host interrupt, program end and two delay slots. tmucopy instead
fetches one word at input_bus + 4 * lane through TMU0 and consumes r4.
Both copy probes request 64 input bytes and store 64 output bytes.
Their launch times still include setup and firmware overhead.

| Probe | Expected result |
|---|---|
| vpmcopy, tmucopy | Each lane returns the first input row unchanged. |
| dual | One paired ADD/MUL instruction computes a sum and product. Subtract the product from the sum. |
| frustum | Signed homogeneous margin w - max(abs(x), abs(y), abs(z)). |
| project | Screen X = 160 * (1 + x / (2 + y)). The denominator stays positive. |
| radius | Squared length after a two-dimensional matrix transform. |

See [math](qpu-math.md), [images](qpu-image.md) and [DSP](qpu-dsp.md)
for the other 24 jobs. These are single-window calculations. fftpower
checks one butterfly output and yuvred computes one colour channel.

## Dispatch and failures

The driver serializes standalone and render submissions on the cooperative
core. A DMA allocation contains code, inputs, guards, output, two uniforms
and the firmware control record. Firmware tag 0x00030011 receives one
worker, the control record bus address, a cache-flush policy of zero and
a 250 ms job timeout. The mailbox transport has its own one-second bound.
The command never accepts caller-provided code or bus addresses.

An unsupported tag returns an error. If firmware completion is uncertain,
the runner retains the DMA allocation and the driver blocks both kinds of
submission until reboot. A damaged guard also stops the lab until reboot.
Only successful jobs or known non-launches permit normal reuse. On QEMU
only listing and command validation work.

## Verification

Run sh tests/host/v3d/run.sh. It decodes the assembled programs, models
VPM setup, synthetic bus addresses, TMU reads, ALU/SFU operations and
termination for 64 input patterns including zeros and repeated values.
The 30 programs produce 30,720 scalar comparisons. Tolerance is
0.00002 * (1 + abs(reference)), relaxed to 0.002 times that same factor
for invlen, softsign and project. Nonfinite outputs always fail.
The mailbox mock checks rejection, request fields, successful completion
and isolation after a timeout. The integration test shell.qpulab exercises
the catalogue and no-device paths. Physical VPM timing, cache coherence,
firmware support, SFU precision and throughput await hardware validation.

## Offline measurements and multi-QPU feasibility

Reference: [Broadcom VideoCore IV guide](https://docs.broadcom.com/doc/12358545),
pages 53, 57–59, 92 and 97. The device log reports IDENT1 0xc1102431.
Its high nibble encodes **12 KiB total VPM**. The general-purpose address
window covers at most 64 horizontal FP32 vectors, each 64 bytes. The
following placement model assumes 4 KiB reserved for compute. The actual
firmware reservation is unknown. Read it before attempting parallel
launches. The VPMBASE reservation is quantized in 256-byte units and
subject to idle and initialization restrictions. The lab leaves it alone.

### Static instruction and input counts

Run `sh tests/host/v3d/run.sh -v` and inspect the job and layout lines.
The baseline loaded nine rows on each VPM job and used serial ADD/MUL
for the dot product. The new scheduler overlaps the third and fourth
products with the preceding sums, retaining the original addition order.
The host decoder checks both simultaneous operations. Totals count one
invocation of every program, including load, store and termination.

| Workload | Input bytes before → after | 64-bit instruction words before → after |
|---|---:|---:|
| vpmcopy | 576 → 64 | 27 → 19 |
| tmucopy | 64 → 64 | 17 → 17 |
| vadd | 576 → 128 | 28 → 21 |
| dot4 | 576 → 512 | 37 → 34 |
| relu | 576 → 576 | 39 → 37 |
| All 30 | 16,768 → 11,008 | 1,285 → 1,191 |

These are requested data sizes and static program lengths. The CPU still
generates the same inputs. Each result remains one 64-byte row. No physical
bus traffic, elapsed time or energy saving is inferred.

### Candidate placement

Reserve consecutive stripes per worker. For K workers, limit each stripe
to floor(64/K) rows. Drain one chunk into private register files before
overwriting that stripe. Reuse the first row of each stripe for output.
For 12 workers, a nine-row input splits into five rows and then four.
The first chunk occupies 60 rows (3,840 bytes). Four rows remain free.

| Workers | Maximum rows per worker | Jobs fitting one chunk | Jobs needing two |
|---:|---:|---:|---:|
| 1 | 64 | 30 | 0 |
| 2 | 32 | 30 | 0 |
| 4 | 16 | 30 | 0 |
| 8 | 8 | 20 | 10 |
| 12 | 5 | 14 | 16 |

The host test stages distinct inputs for every worker, drains in reverse
order, checks the reconstructed windows, runs the existing single-worker
instruction streams and checks all result rows against CPU references.
Across 150 layouts this covers 12,960 additional lane outputs. It also
rejects the 26 oversized layouts. This is a data-placement model only.
It does not emit parallel dispatches or test hardware synchronization.
The lab catalogue remains single-QPU. [Maps](https://github.com/dj-oyu/cardputer-maps/blob/main/docs/modules/maps-qpu.md) now exercises
the separate multi-worker driver path, with per-worker VPM stripes and a
single host notification. Physical validation remains pending.

See the [V3D hardware profiler](v3d-profiler.md) for counter groups and measurement boundaries.
