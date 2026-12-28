# WebGL C profile

Use [cz/webgl.h](../../include/cz/webgl.h) for the programmable C API.
Keep the main branch's recorder API (cz/gl.h) in separate translation units.
The profiles share some OpenGL spellings but have different context and object
lifetimes. Source aliases keep their linker symbols separate.

## Shader path

The stage entry point in [lib/tgl](../../lib/tgl/shader_stage.h) uses the same
parser and intermediate representation as the fullscreen shader compiler.
The graphics linker matches varying names and types across stages even when
their declaration orders differ. The CPU evaluator runs vertex programs before
rasterization and evaluates fragment programs with perspective-correct inputs.
A discarded fragment cannot update color, depth or stencil.

This is a subset of GLSL ES. Use scalar or vector varyings, mat3 or mat4
matrix uniforms and up to two 2D samplers at level zero. Interface arrays
and general GLSL ES conformance remain open. Browser JavaScript
bindings and a canvas context are outside this C profile.

## Native linked programs

On hardware, linking also builds [coordinate and vertex programs](vsnative.md)
and a fragment program using the fullscreen compiler's register allocator
and emitter. Generated code belongs to the linked executable. Link failure
in the optional backend leaves the CPU implementation available. Applications
cannot pass in machine code through the GL API.

A full-viewport triangle draw on a solid default RGB565 target can take this
path. It requires normal depth range, no scissor, culling, offset, MSAA,
blend or stencil, and all RGB channels enabled. Depth testing needs fresh
depth, writes enabled and LESS or LEQUAL. Draws with queued geometry or
too many vertices use the existing path. The hardware record consumes eight
FP32 slots per vertex. A matching interleaved VBO is read in place from
shared DRAM. Other layouts and indexed draws use the existing vertex queue.
The driver cleans the code and vertex ranges and fills the CS, VS and FS
uniform streams in its GL arena. An optional RGBA atlas uses the existing
TMU layout. Early depth rejection is disabled for conditional discard.
The depth plane occupies complete cache lines and receives Z/S tile stores
before the color store. Bits 31 through 8 contain the 24-bit depth,
which is normalized in place.

Limits include eight scalar attributes, eight scalar interpolants, one
sampler with equal minification and magnification filters, 512 instructions
and 128 uniform words per stage. Unsupported programs (including fragment
coordinate reads) and unsupported state use the CPU stage evaluator. On
hardware the reference path still uses V3D for coverage.

## Validation

Run `sh tests/host/webgl_stage/run.sh` for compiler, evaluation and triangle
coverage tests. Run `sh tests/host/vsnative/run.sh` and
`sh tests/host/webgl_fragment/run.sh` to compare generated code with the
scalar evaluation in a 16-lane model. The V3D host suite checks the command
lists, Z24 conversion and uniform records. Run the integration suite with `-k webgl` on a strict build.
The emulator uses single-sample software coverage. Hardware uses the V3D path.
Emulator timings do not measure GPU performance.

* `webgltest` checks a textured draw, varying order, discard and a link error.
* `webgltest native` compares four 128 × 96 draws. Each pair uses the
  same program, matrix, geometry and VBO. After one warmup pair the timer
  reports median microseconds for nine draws per path, from clear through
  completion. It excludes linking, comparisons and console output.
  `diff` counts changed pixels over all ten pairs. Only gradients allow
  one RGB565 step per component. `bad` counts differences beyond that
  tolerance and `zbad` counts depth errors in texture and discard cases.
  On hardware every optimized draw must submit all three generated stages
  and read the original interleaved VBO. QEMU exercises the reference only.
* `webgltest cube` warms up for 17 frames to fill the scheduler's bounded thread graveyard and draws 50 offscreen frames. Each frame
  creates and destroys its context. The test checks texture colors, a changing
  image checksum, heap integrity and heap/DMA usage. The raw heap delta
  includes padding in retained thread records. The test subtracts the
  measured change in those records and independently checks outstanding
  allocations in both pools. No byte tolerance is applied.
* `v3d gltest pipeline` exercises drawing and compute in one context.
* Build with `-D CZ_GL_HW_PROBE` for `glcheck all 1`. Multisampling requires
  hardware. For normal device builds run
  `python tools/czterm.py batch -f tests/device/webgl.czb`. Repeat the
  sequence to exercise both textured and untextured draws after compute.
  See the [device log](../HW_BRINGUP.md) for before and after results.

The [API checklist](../TINYGL_API_CANDIDATES.md) tracks experiments and gaps.

## Web workloads

The [Web requirements](../TINYGL_API_CANDIDATES.md#requirement-checklist)
are frontend experiments. They do not enable a WebGL context in the browser.

* Use `cz_gl_set_limits(ctx, bytes, objects)` before the first upload.
  Dynamic GL payloads have an 8 MiB ceiling per context. Replacement storage
  must fit while the original is still live. Fixed context storage, display,
  vertex queue, worker stacks and shared driver scratch are separate.
  The object budget counts buffers, textures, shaders, programs, FBOs and
  renderbuffers. A page can hold eight 320×1024 RGB565 tiles (5 MiB).
  Update exposed strips with unpack row length/skips and subimages.
  A8 uses one byte per texel. Feedback from the active attachment is rejected.
* For Web callers select `cz_gl_buffers_only(ctx)` before drawing. This
  rejects CPU addresses for vertex arrays and element indices. Native upload
  and readback pointers must still be validated by the caller. Check
  `cz_gl_context_lost` after a driver fault, then destroy the context.
  Hardware hangs can still affect other users of the same GPU.
* Acquire with `cz_gl_begin_frame_wait(ctx, timeout_ms)`. Zero tries once,
  -1 waits indefinitely for GL owners. A busy external V3D client returns
  `-CZ_EBUSY` immediately. End normally or call `cz_gl_submit(ctx)` and
  save its nonzero fence. A zero result leaves the frame with the caller.
  `cz_gl_fence_wait(f, timeout_ms)` returns zero, a wait timeout or a
  rendering error. A newer submit supersedes the old fence. The worker
  drains before reuse, readback or destruction. The caller sleeps on a
  wait queue. The underlying CT0/CT1 checks remain bounded and cooperative.
  Keep FLDONE/FRDONE interrupts disabled. The driver on main records
  firmware mailbox timeouts after several hundred IRQ-driven frames.
* `glMaxShaderCompilerThreadsKHR(1)` opts into one shared compiler worker.
  Query `GL_COMPLETION_STATUS_KHR` without blocking. Linking waits for
  compilation. Linked programs use the shared stage compiler described above.
* The TMU batch accepts a single atlas, no depth or stencil, full RGB mask,
  optional scissor and straight or premultiplied source-over. A8 requires
  fixed-function modulation. The tiled RGBA cache holds 256 KiB. Changing
  the atlas requires conversion. Retained even-width single-sample targets
  reload colour tiles. Enable `GL_MULTISAMPLE` for four samples on direct
  or fully cleared atlas draws. Hybrid draws and FBOs remain single-sample.
* The hardware stencil pass needs a uniform initial stencil, equal front
  and back operations, ALWAYS, full stencil masks, disabled colour writes,
  no depth, scissor or MSAA and the default target. It returns stencil
  bytes for later tests. Other cases use the hybrid path.
* `v3d gltest web` draws 400 clipped 8×12 glyph quads offscreen. On hardware expect
  2400 vertices and zero mismatched pixels. Upload measures the GL upload,
  frame includes the first tiled conversion, drawing and fence wait, and
  CPU measures an independent RGB565 reference. LCD transfer is excluded.
  The host tests inspect command lists, inject individual covered samples,
  simulate delayed workers and repeat context creation and destruction
  50 times. They do not execute the TMU, stencil or MSAA hardware. Device
  pixel comparisons, timing and Web page integration are still pending.

## Shared-memory compute

The same two-slot scheduler runs behind `glDispatchCompute` and in the
[benchmark](#ping-pong-benchmark). Example compute shader:

```glsl
#version 310 es
layout(local_size_x=16) in;
layout(std430,binding=0) readonly buffer A { float a[]; };
layout(std430,binding=1) readonly buffer B { float b[]; };
layout(std430,binding=2) writeonly buffer C { float c[]; };
void main() {
    uint i = gl_GlobalInvocationID.x;
    c[i] = a[i] * 0.25 + b[i];
}
```

With the program linked and current, bind three existing buffers of at
least 65,536 floats. No application-side worker selection is needed.

```c
glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, left);
glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, right);
glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, output);
glDispatchCompute(4096, 1, 1);
glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(float) * 65536, result);
```

For a scaled sum, NEON writes the scaled operand into alternating
cache-line-aligned slots. The QPU reads the other SSBO directly. Plain
binary expressions consume both original arrays directly. In either case
the CPU cleans the next input range and fills the alternate uniform stream
while the preceding group owns the queue. No payload repacking occurs.
The default is two workers when available, one otherwise. Each worker
uses two VPM stripes of up to eight rows. A batch contains at most 4,096
elements. A single batch needs no CPU/QPU overlap. The CPU handles the
last incomplete worker group, jobs under 256 elements and unavailable
acceleration. All work drains before the GL call returns.

Smaller reservations halve the stripe until both inputs fit. The first
scheduler sleep depends on the total uniform word count. Shared jobs get
two short additional completion windows before the 60 µs, 300 µs and
25 ms grace periods. Both SRQ counters must advance by the group size.

The private `v3d gltest parallel` diagnostic submits groups of 1, 2 and 4
programs if the reservation permits. Each worker has its own VPM rows,
uniform stream and output range. A hardware mutex serializes DMA setup
through completion. In overlap mode the next A load starts after both
current stripes reach registers. Arithmetic writes into stripe B while
A refills. Both DMA directions drain before B is reused (AG100-R p. 56).
All outputs are compared with the CPU outside the timed interval. Timings
include host preparation, scheduler sleeps and driver validation. They
cannot establish physical QPU occupancy. Code and uniforms live in the
non-cacheable DMA pool.

The output has cache-line guards and remains private until completion. The
driver cleans and invalidates each output slice before submitting it.
With group N outstanding, the CPU invalidates and checks the completed
output of N-1 (one sample per 16 lanes), then prepares N+1. The slices
share no cache lines. The CPU checks the last slice and both guards after
the last completion. A failed sample stops further launches and drains
the outstanding ticket before cleanup. A full SSBO write replaces its backing storage,
including when the destination aliases an input. The final CPU tail is
evaluated before releasing either input. A shorter write copies the changed
prefix to preserve the suffix. An ambiguous timeout retains the job and
all DMA-visible allocations until reboot. No GL buffer mapping or new
application-facing entry point is required.

### Ping-pong benchmark

Run `v3d gltest pingpong [workers [n]]` on the experimental kernel.
Defaults are two workers and 65,536 elements. Valid worker counts are
1, 2 and 4, subject to the VPM reservation. Sizes are 1 through 65,536.
For repeated sweeps over the USB console use
`python tools/v3d_pingpong.py --workers 2 --n 65536 --runs 20`.
The runner reports median and nearest-rank p95 in microseconds.
It neither installs a kernel nor modifies the SD card.

The producer converts two signed 16-bit sample streams directly to scaled
FP32 into alternating, cache-line-aligned slots. A batch holds at most
4,096 elements. Each path processes the same zero-padded final group
(workers × VPM rows per input × 16, normally 128 elements per worker).
For a meaningful overlap measurement use multiple complete batches.
The kernels are add, subtract, multiply, min, max and bitwise AND, OR,
XOR on the FP32 representations. Inputs are finite binary fractions.
All paths compare every output with an independent scalar computation,
including padding. Logical comparisons use raw bits. The reported checked
count excludes padding.

| Field | Timed work |
|---|---|
| neon_us | CPU conversion and NEON operation |
| serial_us | CPU conversion, cache maintenance, uniforms, QPU submission and completion for each batch before preparing the next |
| ping_us | Same work, preparing the next slot after submission and before completion, including initial fill and final drain |
| prep_us | Subset of ping_us spent preparing inputs and uniforms |
| wait_us | Subset of ping_us spent finishing tickets, including any remaining sleeps |

Both QPU paths use the same worker programs and VPM prefetch. One group
owns the queue. The driver uses the completion counter and elapsed time
since submission to avoid sleeping again for time spent preparing inputs.
Each batch writes directly into a distinct slice of a guarded result.
On ambiguous completion the GPU remains reserved and all referenced buffers
stay allocated. The benchmark uses synthetic packed inputs. GL supplies real SSBOs.

Allocation, program generation, reference generation, output poisoning,
verification and console I/O are outside the timer. These are end-to-end
batch comparisons, not hardware counters. The preprocessed workload differs
from the older resident FP32 addition test. QEMU runs a NEON correctness
check and reports absent V3D. The host mock delays consuming descriptors
until completion to test reuse, tails, and failure handling. Actual VC4
results and the speedup of overlap await hardware verification.
