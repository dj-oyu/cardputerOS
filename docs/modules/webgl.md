# WebGL C profile

Include [cz/gl.h](../../include/cz/gl.h) for fixed-function drawing, recording,
shaders and compute. The old `cz/webgl.h` forwards to it. Kernel and ELF code can use
both paths in one translation unit. The calling thread's binding selects the
target for each GL call. Use `cz_gl_create` for a regular context and
`cz_gl_create_recorder` for an object-space draw list. Switch with `cz_gl_bind`
or `cz_gl_begin_frame`. End a recorded frame before switching recording off
with `cz_gl_set_recording(ctx, false)`. Regular buffer objects survive the switch.
Recorder contexts support the classic drawing subset. ELF apps require `CZ_PERM_GPU` for a regular context. See the
[ELF execution paths](elf.md) and run `-k elfgl` for a standalone app. Run `glcompat` to check both destruction orders and
reuse of a buffer after recording.

## Canvas size and output

Programmable targets are 1–512 pixels on each axis. Between frames,
`cz_gl_resize(ctx, w, h)` changes the bound, drained context's default
surface, preserving objects, viewport and scissor. Set the new viewport
explicitly. A failed allocation leaves the old picture intact. For linked kernel draws, private
planes round the raster pitch up to eight pixels and copy back visible
columns only. The public image stays tightly packed. The earlier
150×110 test on hardware wrote as many bytes as 152×110 into oversized
diagnostic buffers. The excess was 440 bytes for RGB565 and 880 bytes
for each RGBA8 or Z/S plane. A 16-byte-aligned base alone is insufficient.
Use `webgltest stride` for repeated create/draw/destroy cycles with heap
checks on the safe 150×110 path and a native 152×110 control.

For transparent canvases use `cz_gl_create_rgba(w, h)`. The application
supplies premultiplied values, e.g. (0.5, 0, 0, 0.5) for half-opacity red.
`cz_gl_output_rgba(ctx)` returns the top-down RGBA8 surface after the
frame without conversion. Readback uses GL's bottom-left coordinates.
The RGB565 accessor and swap operation return NULL for RGBA contexts.
Classic recording and multisampling require the RGB565 format. Supplying
a destination to `cz_gl_end_frame` explicitly requests a RGB565 export.

## Shader path

The stage entry point in [lib/tgl](../../lib/tgl/shader_stage.h) uses the same
parser and intermediate representation as the fullscreen shader compiler.
The graphics linker matches varying names and types across stages even when
their declaration orders differ. The CPU evaluator runs vertex programs before
rasterization and evaluates fragment programs with perspective-correct inputs.
A discarded fragment cannot update color, depth or stencil.

Shader source may span 4,096 strings and total up to 65,536 bytes.
Token, instruction and run-time cost checks still apply.
This is a subset of GLSL ES. Scalar and vector varyings and numeric uniforms
can be fixed-size arrays. The linker matches their element type, array shape
and length across stages. Query a uniform array by base name or element name
and use a counted setter to update consecutive elements. Matrix uniforms
support mat2, mat3 and mat4. Integer uniform setters preserve the original
integer for readback. Signed integer arithmetic uses the numeric FP32 representation
and can round integers beyond the exact range of that format. Attribute arrays
remain unsupported. Vertex uniforms can use 512 scalar words (128 vec4),
fragment uniforms 64 (16 vec4). Kernel vertex programs can select from all 512
words. The native FIFO receives only live components (128 input tokens
including driver parameters). For large arrays, up to eight recognized
component selections indexed by a uniform are resolved when filling the
FIFO. For a per-vertex selector the QPU can also read a bounded
component directly through TMU0 from the existing uniform allocation. The
driver validates the entire range and cleans the array before submission.
Only recognized selection chains in large arrays qualify. ELF submissions
retain the 64-word ceiling. Use glUniform1iv for sampler2D arrays
indexed by constants or statically unrolled loop counters. Array elements
and single samplers share the same eight slots.

The fragment evaluator implements dFdx, dFdy and fwidth on floats and
vectors. It evaluates the two axis neighbours in the same 2×2 GL quad,
including extrapolated samples beyond triangle edges. Gradients use
perspective-correct interpolation and a bottom-left GL origin. Helpers
follow the covered sample's control flow. Avoid derivatives in divergent
branches and higher-order derivatives. Programs without derivatives use
one lane. The linked fragment backend uses element numbers and
predicated register rotations for neighbour exchange. Odd target heights
use a spare top row for derivatives to align the two quad origins.
Use up to eight fragment samplers. Each `sampler2D` lookup
can compute its own UVs. The sketch profile retains its four channels.
For `GL_POINTS` the vertex shader can write `gl_PointSize` (default 1,
clamped to 1–64 pixels). Query `GL_ALIASED_POINT_SIZE_RANGE` for these limits.
Fragment `gl_PointCoord` starts at the upper left and increases downwards.
Eligible sprites and multi-sampler draws use the native path below.
Cube maps share the eight units. Scalar 2D and cube sampling defaults to the base level.
A cube and a 2D sampler cannot reference the same unit during a draw.
Scalar bool uniforms accept float or integer setters and read back as 0 or 1.

The [ThreeRT material examples](https://github.com/meshy-dev/ThreeRT/blob/main/console/vc4/materials.ts)
inspired `webgltest materials`. This independent offscreen probe checks
distance-scaled round sprites, reflected UVs, all eight texture bindings
and feedback rejection on the last sampler. Run `webgltest arrays` for
linking, reflection, partial updates and an offscreen pixel comparison.
General GLSL ES conformance remains open. Browser JavaScript
bindings and a canvas context are outside this C profile.

## Native linked programs

On hardware, linking also builds [coordinate and vertex programs](vsnative.md)
and a fragment program using the fullscreen compiler's register allocator
and emitter. Generated code belongs to the linked executable. Link failure
in the optional backend leaves the CPU implementation available. Applications
cannot pass in machine code through the GL API.

Line pairs, strips and loops use vertex array primitive mode 1 and packet
99 for widths from 1 through 64 pixels. Strips and loops gather shared
endpoints in the existing vertex queue. The exact coverage check in
`webgltest lines` uses horizontal and vertical edges with even widths.
Triangles, strips, fans, quads and points can use a full or contained viewport on the RGB565
or RGBA8 default target or an RGBA texture framebuffer. Each dimension is at most 512. The texture path
uses a temporary aligned RGBA surface and flips rows on import and export.
The driver honours triangle face culling. Consecutive draws can reload
colour and Z/S together. Source-over blending uses a QPU tile colour read
for straight or premultiplied input and preserves conditional writes.
The path requires normal depth range, no polygon offset and writes to all
active colour channels. On VC4, linear RGBA8 uses format
1 in tile rendering mode configuration and format 0 in a general tile load
(AG100-R, pp. 67 and 71). The device test draws two triangles in separate
calls and checks both premultiplied colours and the transparent background. The Z/S path supports all depth
comparisons and can retain packed depth/stencil between calls. Stencil
state must be representable in the tile setup. A matrix or another
draw-constant attribute can move to uniforms. A wider per-vertex
layout can use a second VPM read setup (32 scalar slots total).
A matching interleaved VBO is read in place from
shared DRAM. Other layouts and indexed draws use the existing vertex queue.
The driver cleans the code and vertex ranges and fills the CS, VS and FS
uniform streams in its GL arena. Early depth rejection is disabled for conditional discard.
The depth plane occupies complete cache lines and receives Z/S tile stores
before the color store. Bits 31 through 8 contain the 24-bit depth,
which is normalized in place on software access. Two general loads need
tile coordinates and a no-op store with all clears disabled between them.

### ES 3 shader and object subset

Use `<cz/gl.h>` for the ES entry points. Matrix attributes occupy consecutive
locations by column. The software path accepts mat2 through mat4 even if
their columns exceed the native record. GLSL ES 300 supports in/out,
explicit locations, texture(), unsigned uniform setters and std140 blocks
(up to eight blocks sharing the stage limits, column-major, no structs
or block arrays). The software evaluator preserves all 32 bits for uint and
uvec arithmetic, shifts, bitwise operators, division, remainder and bit
casts. Signed int arithmetic still uses float and can round above 2^24.
The linked QPU backends accept word addition,
subtraction, bitwise logic, shifts and bit casts. Straight-line programs
can also use 32-bit products built from 16-bit partial products, unsigned
comparisons, min/max and division or remainder. Constant divisors use
shifts or reciprocal multiplication. Variable divisors use 32 restoring
steps per lane. A quotient and remainder on the same operands share one
division. Kernel stages support up to 4096 instructions, and unsigned
casts use native lowering. The ELF submission limit remains 512.
Query std140 names, indices, offsets and strides with glGetUniformIndices,
glGetActiveUniformsiv, glGetActiveUniformBlockiv and glGetActiveUniformBlockName.

An FBO has up to four colour attachments. Use glDrawBuffers with matching
output locations or GL_NONE, and glReadBuffer to choose the source for
readback and blits. On VC4 a draw to multiple RGBA8 texture
targets can issue one pass per enabled output. Additional programs are
compiled lazily by changing the final RGBA operands on a private copy.
This path requires triangles without samplers or stencil tests.
It accepts supported source-over modes and writable LESS/LEQUAL depth.
All passes start with the same depth contents. Non-final passes use a
single temporary depth plane within the context budget and only the last
pass publishes depth. Full RGBA8 clears initialize the texture and its
readback planes directly. NEON writes eight pixels per iteration when
reversing rows and splitting the result into RGB565, low bits and alpha.
Other draws use software with shared depth and stencil tests. Run `webgltest mrt`, `uint` and `es` for these cases.
Immutable 2D, cube, 3D and array storage supports R8, RG8, RGB8, RGBA8,
RGB565 and the R, RG, RGB and RGBA variants of 16F and 32F.
The scalar fragment backend accepts `textureLod` on these targets.
For a constant or uniform slice, native draws can bind the selected RGBA8
plane directly as a 2D texture. Each slice has a separate cache identity.
Use matching nearest filters for volumes and matching nearest or linear
filters for arrays. Direct TMU loads also handle per-fragment Z, selected explicit
LOD and adjacent mip interpolation. Implicit gradients for this path
are limited to recognized coordinate expressions. Array layer selection is discrete. Volume filtering interpolates
between slices before blending the two mip levels. Sampler objects override
filter, wrap and LOD clamps. Texture base and max levels limit the available
chain. Compare mode and function are queryable state, without shadow samplers.
`webgltest formats` exercises a clamped R8 volume and a layered RG16F mip.

Transform feedback
captures float/vector outputs including arrays from non-indexed points,
lines or triangles, with optional rasterizer discard. Pausing preserves
the object's write position while another object is bound. On hardware,
the kernel can run the vertex expression as 16-lane SRQ jobs, then pack
the valid results in submission order. The regular draw still executes
the VS for rasterization. If job setup fails, the frontend restores the
write cursors before retrying. Dynamic uniform gathers during capture
and excess VPM requirements can force scalar execution. The browser
bindings are tested separately from the GL library. These subsets do not establish
WebGL 2 conformance.

`GL_FLOAT`, `GL_HALF_FLOAT_OES` and `GL_HALF_FLOAT` uploads preserve the
component layout and precision in memory. Use matching transfer widths
for subimages and sized formats. Software sampling converts half values
to float before interpolation. RGB and RGBA work on all texture targets.
2D and cube textures also support floating-point alpha, luminance and
luminance-alpha. Mipmap generation averages in float. Scalar GLSL preserves
values outside [0,1] through shader arithmetic.
For nearest 2D and cube sampling, the driver can compact storage in
place when every decoded component round-trips bit-for-bit via RGBA8
and each input pixel occupies at least four bytes. The first use scans
the image. Partial updates restore the original format first.
The direct TMU path reads half and single precision data with
nearest or linear filtering, including non-power-of-two images and
multiple samplers. It preserves values outside [0,1]. Dynamic per-lane
mip selection, mixed cube and direct loads, and descriptor exhaustion
can still require software sampling.
These extensions cover sampling only. Floating-point framebuffer attachments
and framebuffer copies into floating-point storage are unavailable.
`webgltest float` checks filtered negative, greater-than-one and sub-byte
values and rejects incompatible subimage uploads.

The kernel linked path accepts RGBA8888 2D images and square cube faces up to
1024 pixels per side. The TMU supports all six minification filters independently
of the two magnification filters. A mip filter requires matching levels down
to 1×1 or the last immutable level (at most 11 levels including the base).
Cube maps need all six faces. The shader divides the direction by its largest
absolute component, then issues R, T and S writes. A cube lookup consumes
three uniform words and a 2D lookup consumes two. Array and volume samplers
stay on the scalar path.

A single tiled atlas shared by the driver grows from 256 KiB up to 12 MiB
on demand. The frontend still charges source images to the context quota.
The base of each face starts at a 4 KiB boundary, with smaller levels stored
before it in reverse order and padded to power-of-two dimensions (AG100-R,
pp. 40–45). A 512×512 RGBA cube with all levels takes slightly more than
8 MiB after alignment. Repeated bindings with the same layout share pages.
Each face and level has its own cached revision. The driver can patch dirty
2D base-level microtiles. Missing levels, excessive padded size or allocation
failure leave the scalar evaluator available. `webgltest texnative` checks
a 320×240 base, differently coloured mips, all six min filters and cube faces.
On hardware it requires six native draws. QEMU checks level zero only.

The linked kernel path has eight scalar interpolants, 4096 instructions
and 128 uniform words per stage. Window coordinates use XY_PIXEL_COORD,
24-bit Z and the reciprocal of the hardware perspective correction.
Unsupported programs and state use the CPU stage evaluator. On
hardware the reference path still uses V3D for coverage.

Point draws reserve two attribute and two varying scalars for corners.
The first eligible draw compiles the sprite variant. Six records per point
are gathered into the existing queue. The QPU computes size, clip offsets
and sprite UVs. The hardware materials probe requires a native submission.
The hardware probe checks two sizes and eight independent texture bindings.

## Additional WebGL 1 operations

* One depth/stencil renderbuffer owns separate depth and stencil storage.
  Framebuffer copies read directly into the destination image.
* VAOs retain attribute state, divisors and the element buffer. Instanced
  draws repeat primitive assembly per instance without a new expanded VBO.
* When coverage masks are active, the default multisample surface retains
  four samples per pixel until multisampling is disabled. Eligible draws
  use one QPU pass per active sample and a CPU RGB565 resolve. Single
  sample FBOs remain unaffected. The extra storage counts against the context.
* State and object queries read the frontend tables. No compressed image
  formats are advertised. Compressed uploads return `GL_INVALID_ENUM`.
* `v3d waits` reports the latest bin and render attempt including checks,
  sleep requests and elapsed microseconds. This does not enable V3D IRQs.

## Draw optimizations

* An unmasked full default RGB565 color clear without depth, stencil or
  sample planes uses a vector fill. It remains visible immediately.
* A linked pass-through xy vertex shader and constant or uniform RGB
  output can use the same CPU fill for a pair of triangles that exactly
  cover an integer-aligned rectangle. The check requires a shared diagonal,
  no culling, depth, discard, textures or blending and a full viewport.
* Adjacent direct 32-byte VBO triangle ranges on the default RGB565
  surface can share a submission. The queue holds a range, never client
  pointers. Compatible depth and texture state can also be batched. Buffer edits,
  readback and frame submission drain it. Logical draw counts are distinct
  from physical submissions.
* Small level-zero RGBA8 edits retain a bounding box and the previous
  revision. A matching tiled cache slot only needs the edited pixels
  copied and the touched microtiles cleaned. A stale revision, changed
  layout or area above one quarter of the image triggers a full conversion.
* Straight-line fragment arithmetic uses the QPU dual-issue scheduler
  at link time if it shortens the program. Control flow, discard and TMU
  instructions stay on the original path.

## Animated mesh comparison

The optional ZClaw build flag `-D CZ_AVATAR_CAT_GL` selects a linked GL
shader for the cat mesh on hardware. The default remains direct V3D. Both
paths share animation, silhouette tests, lighting and steam. A single
interleaved VBO holds XYZ and RGB in six floats (24 bytes). The native
vertex shader reads just those six words. The cat invalidates GL_DEPTH
after drawing so the pending draw can skip the depth store and conversion. Workers write disjoint ranges
between `glMapBufferRange` and `glUnmapBuffer` calls. Write-only mappings
accept INVALIDATE_RANGE, INVALIDATE_BUFFER and UNSYNCHRONIZED hints.
The direct mapping preserves pending store lifetime barriers and needs
no staging copy. FLUSH_EXPLICIT requires write access. Flush offsets are
relative to the mapping. The GPU submission cleans the fetched span once.
The mapping state, flags, offset and length are queryable. Idle kernel
STREAM_DRAW vertex stores are cache-line aligned and may be reused on
same-size replacement. Do not draw, call buffer subdata or dispatch
compute on mapped buffers. Reallocation invalidates the mapping. Direct
triangle VBOs can submit up to 65535 vertices without expanding the CPU
queue. Gathered streams retain the original queue limit.

For a diagnostic kernel add `-D CZ_AVATAR_CAT_BENCH` and use
`tests/device/catbench.czb` with the five cat meshes in `/sd/layers` and
the two ZClaw shaders in `/sd/zclaw`. Run with the chat closed. The first
test compares just the face and wires. The scene and reverse variants
restart feedback for each renderer and include lighting and steam for
skin 2. All captures are 304 by 108 RGB565 little-endian in RAM.
`/tmp/cat-pair.565` holds the direct and GL faces consecutively.
`/tmp/cat-direct.565` and `/tmp/cat-gl.565` hold the composite frames.

## Native triangle link cache

Before caching, the compiler schedules the coordinate and vertex programs
separately in scratch space sized for the full scheduler output. Only
shorter results replace the original code. The original program remains
usable if scratch allocation or scheduling fails. The 16-lane simulation
in tests/host/vsnative uses the real scheduler for both programs.

The kernel caches up to 16 successful coordinate, vertex and fragment
program sets in 512 KiB. Both stage sources and the varying map must
match. Replaced but uncompiled sources bypass this cache. Each live
context pays for its own copy under its existing payload budget. The
shared copy has no owner pointer and may outlive the context. Point
sprites and fullscreen QPU specializations use separate paths.
See [shader cache inspection](shcache.md) for export and comparison.

## Spring River comparison

The WebGL 1 module in `examples/zclaw/avatar/sketch/spring_webgl.js` takes
the text of spring.c and a dedicated context. Call `createSpring(gl, source,
{seed:314159, start:1240})`, draw with elapsed seconds and dispose when done.
See `tools/fox_webgl_test.py` for the standalone browser harness.

On hardware, `-D CZ_FOX_GL` opts the chat backdrop into GL. The original
VM drives the timeline. The private fullscreen path compiles fragment
programs for the QPU and keeps intermediate render targets tiled.
The diagnostic kernel uses `-D CZ_FOX_BENCH` and the existing
`/sd/zclaw/spring.c`. With chat closed, run tests/device/foxbench.czb and
foxbench_reverse.czb via czterm batch with separate --out directories.
Run `python tools/foxbench.py first/log.txt second/log.txt --out report`
to validate the paired frames and produce frame, pass, scene and stage CSVs.
Frame zero includes lazy compilation. Bin and render times are included in
the pass time. The last frame at 1240 seconds (or the requested single
start) is saved as /tmp/fox-ref.565 and /tmp/fox-gl.565, 304 by 108 RGB565.
These measurements exclude browser and JS overhead.

## Validation

Run `sh tests/host/webgl_stage/run.sh` for compiler, evaluation and triangle
coverage tests. Run `sh tests/host/vsnative/run.sh` and
`sh tests/host/webgl_fragment/run.sh` to compare generated code with the
scalar evaluation in a 16-lane model. The V3D host suite checks the command
lists, Z24 conversion and uniform records. Run the integration suite with `-k webgl` on a strict build.
The emulator uses single-sample software coverage. Hardware uses the V3D path.
Emulator timings do not measure GPU performance.

* `webgltest` checks a textured draw, varying order, discard and a link error.
* `webgltest fast` measures normal routing for 14 solid rectangles,
  modifies and restores texels across a microtile boundary, and changes
  VBO contents between two draws to check ordering. Run with
  `tests/device/webgl_fast.czb`. The native series of the separate
  sweep forces QPU rendering even for solid rectangles.
* `webgltest sweep` varies covered area, target size, vertex count, draw
  calls, dependent fragment arithmetic and texture reuse on RGB565 targets.
  It rotates the order of CPU, CPU shaders with hardware coverage, native
  shaders and (single solid rectangles only) direct CPU fill. Each path
  gets one warm-up and nine timed trials. The draw timer includes frame
  completion. Total also includes the color clear. Both exclude setup,
  texture uploads, validation and LCD transfer. Each result is checked
  against the CPU image (one RGB565 step per channel allowed for arithmetic
  and textures), with native draw counts and heap integrity checked too.
  QEMU exercises reference paths only. On hardware run
  `python tools/czterm.py --timeout 180 batch -f tests/device/webgl_sweep.czb --out build/s1`
  with a new directory per set, then
  `python tools/webgl_sweep.py build/s1/log.txt build/s2/log.txt --out build/report`
  for two sets. The CSVs contain paired timings and the median and range
  of set medians plus pooled p10/p90.
* On an idle physical board run
  `python tools/czterm.py run 'app list'` and `python tools/czterm.py run 'np'`
  first. Then run `python tests/device/webgl_routes.py --artifacts build/routes`.
  This uses czterm for all 29 probes. It checks automatic scalar draws on
  instrumented contexts, two feedback jobs, shader comparisons, pitch and
  heap checks. Stage 90 indicates an unexpected scalar draw. The native
  draw total includes only explicitly counted draws and excludes the
  separate solid rectangle optimization. Append `--sweep` to also
  verify all 36 forced-path comparisons. This adds forced native draws
  to the aggregate count. A pass covers the listed inputs
  and states, including forced references where appropriate.
* `webgltest native` compares 24 128 × 96 cases. Each pair uses the
  same program, uniforms, geometry and VBO. The reference disables the
  native shader path but still permits hardware coverage. The extended
  cases exercise screen gradients, lossless half and float sampling on a
  2×2 checker, changing uint words, HDR, constant and variable division, alternating uniform
  indices, per-vertex selection and alternating volume and array slices.
  First-use texture compaction falls in the warmup. After one warmup pair the timer
  reports median microseconds for nine draws per path, from clear through
  completion. It excludes linking, comparisons and console output.
  `diff` counts changed pixels over all ten pairs. Gradient, coordinate, filtered HDR and trilinear cases allow
  one RGB565 step per component. `bad` counts differences beyond that
  tolerance and `zbad` counts depth errors in every depth-enabled case.
  On hardware every optimized draw must submit all three generated stages
  and read the original interleaved VBO. QEMU exercises the reference only.
* `webgltest mrt` compares four 64 × 64 RGBA targets after each pair of
  draws and checks sparse clears and blits. The medians include clear and
  completion but exclude readback. Hardware runs require 40 submissions
  for ten accelerated draws in each of two cases, plain colour and
  source-over with shared depth. Repeating the draw after clearing only
  colour verifies rejection at equal depth on all four attachments.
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
  Dynamic GL payloads default to 8 MiB. ELF contexts keep that ceiling.
  Kernel callers can request up to 64 MiB via cz_gl_set_limits. Reservations
  beyond 8 MiB share a 56 MiB pool across live contexts. Replacement storage
  must fit while the original is still live. Fixed context storage, display,
  vertex queue, worker stacks and shared driver scratch are separate.
  The object budget counts buffers, VAOs, textures, shaders, programs, FBOs and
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
  the atlas requires conversion. Retained eight-pixel-aligned single-sample targets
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

### ELF full-surface clear

The programmable ELF path can defer a full, unmasked RGB565
colour clear on the single-sample default surface. A linked draw can
then use the V3D tile clear without first writing the DMA surface from the
CPU. The context saves the clear colour. Software rendering, readback
and ending an empty frame must materialize a pending clear. No app
pointer, executable code or additional framebuffer crosses the process
boundary for this optimization.

### Draw bounds and framebuffer operations

After a full RGB565 colour clear the context accumulates a conservative
envelope for the non-background pixels, including retained batches.
Software assembly uses post-clip, viewport-transformed vertices for both
indexed and sequential draws. Direct native triangles use the linked
vertex IR when x and y are consecutive attributes with independent
constant or uniform scales and w is one. The driver takes extrema from
validated records without making a transformed copy. Perspective, large
streams, unknown shaders, partial clears and output swaps fall back to
unrestricted composition. The envelope is used only when the output,
dimensions, calling thread and transparent key match the completed
context. It does not change pixel readback or restrict later draws.

The default programmable surface can defer a full RGB565 clear with
independent depth and stencil updates, and coalesce successive colour
clears. Scissored RGB565 colour clears use clipped spans. On the default
target, glInvalidateFramebuffer can cancel an unobserved clear, elide
queued linked draws when all their outputs are discarded, or omit a
depth spill. Other valid attachment discards may remain advisory.

glBindFramebuffer(GL_FRAMEBUFFER, ...) updates both bindings. READ and
DRAW targets may also be set independently. glReadPixels and texture
copies use READ. glBlitFramebuffer supports single-sample colour copies
between distinct complete images with nearest and linear filtering,
scaling, flips and destination scissoring. Compatible RGB565 spans copy
directly on the CPU. Depth, stencil, multisample and same-image blits
are unsupported. A blit replaces colour, so colour-key overlays still
use the existing compositor. No GL call implicitly presents to the LCD.

### Synchronization and scissored passes

`glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0)` inserts a marker within
the current programmable context. Pending commands can run on a temporary
worker while the caller prepares unrelated CPU work. A frame acquired with
cz_gl_begin_frame_wait still needs cz_gl_end_frame. Markers do not present
or schedule an LCD transfer. The original frame submission API remains
available.

Use glClientWaitSync with timeout zero for a nonblocking check, or a
nanosecond timeout for an event-driven wait (rounded up to microseconds).
The worker starts at insertion. Subsequent commands on the same stream
are ordered, so glWaitSync only validates that dependency. Handles belong
to one context. It supports 16 live markers subject to its object limit.
Query with glIsSync and glGetSynciv, and release with glDeleteSync.
Deleting a marker does not cancel its draw.

For eligible linked draws the lower-left GL scissor box is clipped to
the target and converted to top-down V3D coordinates. Empty boxes submit
no triangles. When preserving colour, only intersecting tiles are loaded
and stored. A pass that also clears the background writes the entire
target. The grid dimensions stay fixed while tile_count reports the
number of rendered tiles.

### Pixel-space layers

Create a cached RGB565 target with `cz_gl_create_layer(w,h)`. Set the projection
with `glOrtho(0,w,h,0,-1,1)`, leave modelview at identity and disable depth and
culling. Begin each frame, clear to black and draw ordinary colored GL_TRIANGLES.
`cz_gl_present_layer(ctx,x,y)` ends the frame and composites onto the graphics
framebuffer, skipping RGB565 zero. It does not start LCD transfer. Black cannot
represent opaque ink on this surface. Use a regular surface for opaque black.

On hardware, compatible panel-sized layers with width divisible by eight use
a private linked shader and an initial 6,144-vertex stream (120 KiB).
The first overflow drains the stream. Kernel layers with an indexed
workspace try 18,432 vertices (360 KiB) first. Other layers and the
smaller fallback use 12,288 vertices (240 KiB). The old and new allocations
must fit at once. If neither fits, the layer keeps its original capacity.
No old vertices are copied. ELF returns the old
block to the process-local reuse pool, where the kernel still counts it
against the process GPU quota until exit.
Integer vertical origins are supported. With only a client GL_VERTEX_ARRAY
enabled (two contiguous GL_INT components), glDrawElements(GL_TRIANGLES, 3,
GL_UNSIGNED_SHORT, indices) consumes the current color and indexed positions
before it returns, so another mesh can reuse the same client memory. Flush
or present to submit the accumulated triangles. The GL
implementation rejects collapsed and wholly outside triangles, rounds positions
to 1/16 pixel, and retains prior draws on overflow. Other state uses the usual
pipeline. QEMU uses the software path. Layer creation can fail if the program
or stream cannot be allocated. Call cz_gl_destroy after the last presentation.

Programmable layers can also issue indexed triangles with client attributes
or buffer-backed arrays. The frontend snapshots attribute values at each
draw. Reusing the client memory or changing a constant attribute cannot
change an earlier draw. Compatible small unsigned-short draws with XY and
constant RGB can append to the packed stream. glVertexAttrib4Nub supplies
a normalized byte colour using the same conversion as glColor3ub. Other layouts use general
attribute conversion. Consecutive GL_INT draws can reuse the checked
client layout within a batch. Pointer changes, clearing the batch,
switching to buffers-only mode or flushing discard this validation.
Indices and client positions are read anew on every draw.
On a late link refusal the CPU replays the packed
values. Stream splitting respects triangle boundaries.

Layer shaders round screen coordinates to the nearest sixteenth of a pixel.
The linked cache includes this choice. For a proven pixel-space orthographic
matrix with independent varyings, the frontend can round XY before the
matrix multiply to preserve half-step ties. It centres the private input
at the viewport midpoint in sixteenths, biases nonzero values a quarter
of a subpixel away from zero to tolerate clipping roundoff and adjusts
the private matrix. For small indexed integer triangles it rejects repeated
XY pairs and common outside planes, leaving distinct collinear points
to rasterization. It also bounds the colour-key blit. Unknown expressions and
perspective matrices keep conservative bounds. The projection from
geographic coordinates into layer pixels remains with the application.

Binding promotes a registered context to the front of the live list.
The owner and worker are adjacent so AArch64 can load both together.
Small indexed draws share one ownership check between the programmable
and fixed-function paths. For a validated integer XY stream, an opaque
glVertexAttrib4Nub at location 1 writes the three normalized colors and
an exact alpha of one directly to the current attribute. Other locations
and alpha values keep the full four-component conversion.

For frequent color, vertex and indexed draws the first live context is usable
only if it belongs to this thread and has no worker. Other cases use the normal
binding lookup and wait rules. Consecutive triangle draws can reuse a checked
client layout until an array or state change. They still read the indices and
positions on every call. Byte colors use a 1 KiB table of the original rounded
float divisions. The immediate path waits for three vertices before writing the
stream, preserving each vertex color and dropping rejected triangles before
conversion. AArch64 packs the first two screen positions in one NEON vector.
The entry points for glColor3ub, glVertex2f and glDrawElements keep context
lookup misses and full streams on out-of-line paths. This lets the AArch64
user library handle the common case without saving registers to the stack.
The indexed path uses the center calculated during projection validation.
The elfgl test crosses stream capacity for both immediate and indexed draws,
switches contexts, changes the client pointer and moves the projection
origin while drawing to check state isolation.

For this layer path, glEnd discards incomplete triangles and keeps complete
ones queued. Compatible immediate and indexed triangles share the stream in
call order, including across glVertexPointer changes. A full stream, a draw
with incompatible state, a bound output read, a flush or presentation drains
it. A fence covers the pending layer even without a clear. Invalidating color
can drop the queued layer, which has no depth, stencil or shader side effects.
For large draws, the ARM damage scan stops once the prefix already spans the
whole target in both dimensions. Otherwise it includes every vertex.

### Browser shader probes (C30–C32)

Run `webgltest c30` and `webgltest storage`. The former covers vector
comparisons (including lessThanEqual), boolean vectors, any/all/not,
boolean mix, named struct uniforms such as `lights[1].color` and std140
members such as `Scene.src[1].power` (byte offset 44 in the fixture).
Nested named types work within the compiler limits. Arrays of structures
are supported, but array and sampler fields inside a structure are not.
Allow up to 16 fields and 32 components per structure, 32 reflected
fields per stage and 63 bytes per member path.

The storage probe covers GL_SRGB8 and GL_SRGB8_ALPHA8 with unsigned-byte
RGB and RGBA uploads, including immutable storage and subimages. RGB
is decoded once on upload, leaving alpha linear. Sampling, filtering
and mipmap generation use linear half floats (6 or 8 bytes per texel).
This does not provide sRGB framebuffer encoding.

### Vertex uniforms and small draws (C40, C41 and C43)

For large vertex programs with more than 32 uniform words, the QPU
compiler loads eligible uniform scalars at first use. Under register
pressure it can reload them from the uniform FIFO. The compiler still
checks FIFO and code limits. The ELF 512-word limit can exclude shaders
that also compute world position and normals.

On the kernel default surface, consecutive triangle draws with stable
state and buffer-backed attributes can share a submission. Contiguous
ranges remain direct. Small indexed and split ranges retain indices
until the batch drains. Updating numeric uniforms on a compatible
program snapshots the old vertex and fragment words only when new
vertices have been queued. Repeated setters between draws share that
snapshot. A float vector, scalar or matrix setter that repeats the exact
words already stored in both active stages leaves the current range
open. This preserves signed zero and NaN payloads. Adjacent triangles
can then share a vertex shader invocation within a tile. Each tile
still processes its own geometry. A single tile list references successive shader records with
their own uniform FIFOs. The optional per-context scratch space holds
32,768 words (131,072 on first allocation with MSAA) and up to 1,024 descriptors. The program's FIFO requirements
can lower this limit. Allocation failure or reaching capacity drains the
previous work before the setter takes effect. Raster state changes,
sampler updates, buffer mutations, glGetError and readback can still end
a batch. Programs with uniform blocks, dynamic LOD or layer selectors,
and draws using stencil retain the old barriers.
On the kernel default surface, changing the ARRAY or ELEMENT buffer
binding alone keeps the queued records. An attribute pointer, constant
or enable change materializes the pending VBO records with the old
attributes before replacing them. Further small draws append in API
order using their own validated sources. The uniform ranges still apply
by vertex offset. No vertex buffer is read after its storage is replaced.
The charged scratch stream is allocated on demand (up to 3072 vertices,
8 to 32 floats each). A failed allocation drains the old batch before
changing the attributes. A failed native allocation can replay the packed
inputs under their original uniform values.

Run `webgltest matrix` to compare two and three mat4 transforms and 430
small draws per case. It checks pixels and prints route and submission
counts. The small-uniform case repeats each tint twice and checks that
430 draws produce 215 shader records on hardware. The small-both case moves the same triangle 430 times while
alternating its colour. It also checks the trailing setter, readback
and the next frame. `webgltest fast` also tests index lifetime and range errors.

### CPU work per WebGL draw

The browser checks the bounds of each command. Fixed-size copies cover
common command arguments. Up to 16 consecutive floating-point uniform
commands share one binding check and one snapshot of pending geometry.
The private adapter reads payloads from the synchronous command buffer,
including unaligned values. Locations, conversions, errors and assignment
order still apply to each setter. An integer setter, malformed command
or any other operation ends the run. No pointer escapes the call.
The normal interruption check still runs after draws. Linked programs
map each valid uniform location directly to its declaration, including
all array elements. Block members have no location. The setter still
validates program ownership, types, counts and element offsets.

When appending up to 36 vertices to an already packed batch, the
frontend snapshots indices, checks the last accessible element for
every enabled array, then copies float fields using one descriptor per
attribute. Disabled arrays use the current constant. Unsupported inputs
return to the generic gather before the draw is published.

For ranged V3D submissions whose vertex stages only read the viewport
and whose fragment inputs form one contiguous slice, the first resolved
record serves as a template in cacheable memory. Subsequent records
get independent FIFO addresses and values. Non-indexed linked ranges
emit the shader and array primitive packets together. The host V3D
suite checks packet order, independent FIFO bindings and missing data.

### Opaque WebGL canvas presentation

Opaque contexts use a cacheable RGB565 surface with V3D cache maintenance.
The browser expands the completed image into RGBA with NEON on AArch64.
For padded widths the original fixed-point horizontal filter works in
place, keeping the last eight source pixels separately. Transparent
contexts keep the premultiplied filtering and full upload path.

The last confirmed visible opaque PUT supplies a reference for the same
context and DOM node. Compare each converted row with that reference
and send the full-width band from the first to the last changed row.
Even an unchanged picture sends one row to retain the canvas notification.
A canvas write, resize, failed or detached PUT, context change or page
teardown invalidates reuse. The reference uses the existing RGBA buffer.
This reduces the data sent to the browser engine, not the LCD transfer.

The WebGL page test covers a batch crossing 16 setters with an invalid
setter and a valid tail. The webgl_store host suite compares RGB565
expansion and resampling with a scalar reference for widths 1 through 512.

### Sharing vertex expressions across tiles

VC4 can execute a vertex program again when a primitive spans tiles.
For ranged, untextured triangle batches on a kernel buffers-only surface,
the frontend recognises a Lambert vertex stage with two position matrices,
a normal matrix, ambient light and one to four directional lights. It
checks the scalar IR for every position and RGB output. The result of
this check is cached for the lifetime of the linked program.

For a match (at least 96 vertices and 100 VS words), the CPU evaluates
clip coordinates and lighting once per submitted vertex. A repeated
normal can reuse lighting within one uniform range. Workers split the
stream on range boundaries, using up to two groups at 1,024 vertices
and four at 2,048. The original input stays intact. The idle software
queue holds eight floats per vertex, including one padding word.
V3D reads these records for binning and rendering. The short QPU
programs still perform the perspective divide and viewport transform
and the original fragment shader runs unchanged. No result survives
the draw. Other stages, unsupported state and allocation failures use
the original path. CPU and QPU floating-point rounding can differ.

The host vsnative suite checks the IR match, negative cases, partition
boundaries, repeated normals and the QPU output layout for zero to
eight varyings.

### Per-draw uniforms in GL layers

Kernel GL layers can retain uniform ranges for gathered client arrays
as well as VBOs. The driver consumes the client data before returning
from the draw. Consecutive indexed triangles with tightly packed
unnormalized GL_SHORT xyz positions and a constant RGB attribute can
append directly to the shared stream. New origins can therefore share
a submission without keeping pointers into the application's SD cache.
The snapped 2D path still flushes when its factored projection changes.
The ELF interface keeps its existing isolation boundary and does not
pass kernel range pointers from userspace.

The layer case of `webgltest matrix` changes both vertex and fragment
uniforms, overwrites client arrays after each call, changes the final
uniform without drawing and verifies the resulting pixels. On hardware
it requires one submission for eight draws.

### Indexed vertex reuse in kernel GL layers

For linked triangles with an unnormalized tightly packed GL_SHORT xyz
client array at location 0, constant RGB at location 1 and unsigned-short
indices, the driver can submit a VC4 indexed primitive list. Each draw
still reads the client's current data. A 128-slot lookup keyed by the
source index compares all three coordinates and the exact colour bits
before reusing a packed vertex. A new uniform range starts a disjoint
interval of indices. Neither a reused client pointer nor an equal index
alone proves the transformed vertex is reusable.

The driver allocates the index list and lookup on demand against the
context budget. The initial list holds 16,384 u16 entries. A grown
stream tries 32,768 entries and can retain the shorter list if needed. It falls back to expanded geometry if the
allocation fails. Software replay walks the saved indices in draw order.
No cached transformed output is shared across submissions or contexts.
The grid case in `webgltest matrix` overwrites client data, changes colours
and exercises uniform boundaries. It reports element and packed vertex
counts. These are input counts, not hardware cache hit counters.

### Conservative rejection before vertex packing

For single-triangle calls in an active indexed batch, the kernel layer
can discard triangles with two equal projected positions or three
positions outside the same viewport edge. It keeps the opening draw
and all other draw sizes. A scalar IR match in `gl_project.inc` checks
the full position calculation, including the order of truncation,
constant clip z and w, and viewport scale. This covers a specific
quantised orthographic transform with integer translation, Q14 rotation
and power-of-two scaling. Other shaders use the normal indexed path.

A 128-entry table (2 KiB) caches the projection and, for direct draws,
a reference to the packed vertex. It also caches the four outside-plane
bits. The identity rotation uses integer translation directly. Each entry includes the actual short
XYZ and a generation advanced after uniform writes, including writes
after a fully rejected range. Uncertain rotations
near truncation boundaries, out-of-range coordinates and unsupported
uniforms retain the original geometry. The QPU still shades surviving
vertices. Rejected triangles count toward the logical triangle total.
The projection case in `webgltest matrix` checks an invisible uniform
range, changes to client memory and a triangle collapsing after truncation.

### Passing projected positions to the layer shader

For the orthographic transform above, the kernel can reuse the CPU's
projected pixels as input to the private layer program. The additional
guard follows the three colour components through the vertex outputs,
linker slots and fragment instructions. It requires opaque unmodified
RGB and excludes culling, scissor, feedback and sample coverage. The
application still provides the original short XYZ data and shader.

The projection rounds the two products separately in binary32 before
adding or subtracting, then truncates and scales in the original order.
Position cache entries include the current uniform generation. Packed
vertices from different uniform generations can share a submission.
Changing the generation invalidates a slot's packed vertex ID on access. The private shader consumes five words per
vertex and shares the index list. Its only uniform is viewport scale.
Coordinates outside the checked range or unsupported uniforms end the
projected batch before the original program processes the next draw.
The opening triangle is retained to establish the batch.

On a program switch, a kernel layer may keep its snapped XY/RGB prefix
when the next program matches the projected XYZ path. Both shaders must
pass the opaque RGB checks, with vertex input slots checked separately.
The prefix stays in place and receives sequential indices before any
new geometry is appended. This preserves draw order even if the next
draw forces an immediate flush. Other switches drain as usual.
The projected triangle counter includes the prefix when submitted together.

The hardware matrix test alternates colours across 5,500 triangles to
force growth. It checks the final pixel and requires one submission on
the second frame.

The projection test in `webgltest matrix` checks the submitted count,
rejections, direct projections and a fractional translation between two
eligible draws. Projected and indexed counts can overlap: one describes
the position calculation and the other the hardware primitive format.

### Repeated projected client draws

After a checked append, consecutive three-index unsigned-short draws can
reuse the validated XYZ attribute layout. The draw still checks context
ownership, index pointer arithmetic and error state, and rereads the
client's indices and coordinates. A pointer update can keep this layout
only for attribute zero with three non-normalized shorts, packed stride,
client storage and a new base checked for the full u16 index range.
Other pointer changes, buffers-only mode, invalidation and stream drains
revoke the shortcut. No client memory becomes immutable as a result.

Within a nonblocking operation the projection and uniform paths look up
the active shader through the already checked context. They retain no
binding across calls. On AArch64, NEON checks the four integer offsets
together and rotates XY in two lanes. It scales each Q14 product during
conversion to float, preserving separate product rounding before the
addition. The output loop widens a pair of signed pixel coordinates at
once and advances the output cursor only for new vertices.

For snapped float XY draws using six unsigned-short indices in the order
A B C A C D, the driver snaps four records and duplicates the two shared
records in place. It never assumes the quad starts at vertex zero or that
the caller will keep its coordinates unchanged after the draw.

For a projected batch, glUniform4f can update a vertex-only vec4 in place
after validating the location, type and stage offsets. This marks the
projection dirty before the next vertex. The supported binary zoom is
checked by its exponent and zero fraction, including both endpoints
from 1/4096 through 1. Other uniform types keep the general setter.

The projected stream keeps opaque byte colour writes at location 1 packed
in the owning context. A surviving draw or a current-attribute query
expands the last write through the usual UNORM table. A later setter can
overwrite the value even when the preceding triangle was rejected.
The colour setter and indexed draw use the same check of the layer flags.
Each entry still verifies the calling thread and worker ownership.

`glMultiDrawElements` accepts arrays of counts and index pointers (byte
offsets with an element buffer). The calls share the current attributes
and execute in order. Zero counts skip their entries. Negative counts
are rejected before drawing. Projected short-index triangles reuse the
checked context inside the call. A general draw can block, so the next
entry checks ownership again. The application must split the list at
colour or transform changes. The driver retains no list pointers.

For each referenced index the driver
reads exactly six bytes, even if the application reused an address.
The slot holds a one-based ID in the private vertex buffer. Matching
XYZ, generation and RGB bits let the driver emit that ID directly,
skipping a second lookup by projected XY. A miss appends a new record.
The driver snapshots all three IDs before emitting a triangle, so even
indices colliding in a single slot cannot overwrite an earlier reference.
A change in RGB starts a new interval of valid IDs. Positions stay cached,
but a colour change back to a previous RGB can require another record.
Explicit VBO input also checks the current store, mapping and
highest referenced index before reading. No GL object names are created
and no application storage is retained beyond its normal GL lifetime. On AArch64 a miss converts both centred
coordinates with the quarter-subpixel bias using NEON. The scalar path
uses the same rounding rule.

Pixel projection shifts the two absolute offsets by the binary zoom
and restores their signs after checking that both magnitudes fit in
11 bits. The validated rotation and signed-short inputs keep the offsets
away from INT_MIN. This preserves truncation toward zero for negative
coordinates. An overflow on either axis still sends the triangle through
the general path before testing for coincident vertices or a common
outside plane.

#### Parallel projection of short-index triangles

A kernel layer with a proven screen transform can reserve a 512-face queue
inside its charged compact allocation (about 67 KiB extra). A smaller
allocation still supports the scalar path. The queue snapshots each draw's
three signed-short positions, current RGB and transform before returning.
Each new transform occupies the next consecutive slot. Draws reuse that
slot until a uniform change, independently of packed or floating-point
colour. The first successful insertion after a drain resets the slot to
zero. The queue writer combines the slot index and packed-colour flag in
one store. Workers reuse decoded RGB for consecutive identical packed
colours. A floating-point colour invalidates this reuse. Worker groups keep projected positions relative to the viewport
centre for clipping, vertex reuse and packing. The first primitive
or the preceding XY layer supplies a nonempty prefix.

From 96 faces, cz_parallel_for runs four contiguous ranges with a stride
of ceil(faces / 4), capped at 128 faces. Shorter queues run on the caller.
The first range writes straight into the reserved layer stream. Its start
is known before rejection, while later offsets depend on earlier results.
Each group projects and rejects triangles, resolves opaque UNORM colours
and builds a vertex stream and local index list with screen-position reuse.
Only the owning thread merges them, in API order, and submits to V3D.
The last group can be partial. Bounds on position, zoom and offsets ensure
that queued draws cannot require a late shader fallback. State changes,
unsupported draws and capacity limits drain the pending prefix before
switching paths. Discarding a whole batch also discards its queued faces.

The projection queue tracks bursts per context. Completing 4096 queued
faces within 100 ms twice, with no more than 100 ms between completions,
requests a 180 ms CPU boost from the existing governor. Requests are
spaced at least 100 ms apart. A single large frame can meet both thresholds.
Only queue drains update this state, so an idle layer cannot renew the
request. Power-save policy ignores the request. Repeated heavy frames can
keep the CPU at the higher frequency and increase power consumption.

The host webgl_fragment suite exercises reverse completion, short-lived
arrays, colour changes, reuse, range boundaries and the scalar tail.

The projection storage case of `webgltest matrix` covers repeated draws,
in-place edits without a setter, rebinding, colour changes and VBO updates
through `glBufferSubData`. The internal counters `reuse_hits` and
`reuse_checks` count direct references and new records respectively.
They do not count the mandatory source reads or hardware cache hits.

### Single-pass multisampling (C44)

On hardware, a buffer-only context can batch opaque triangles after a
full clear on an aligned default surface up to 512 by 512. With depth
writes, clear depth to 1 and invalidate GL_DEPTH at presentation if its
contents are no longer needed. This drains the batch with depth tests
active, without a depth store. The V3D bins 32 by 32 tiles and resolves
four samples when storing the final colour. This works with RGB565 and
RGBA8. The linked FIFO holds 131,072 words shared across the ranges.

A resolved colour cannot restore individual samples. When a browser
batch needs retained samples before it can resolve, the linked path
can switch to one sample for the context. Check GL_MULTISAMPLE after
submission. Retained RGB565 coverage remains a separate path. The
hardware matrix test checks 654 draws with changing uniforms and VBOs,
solid centres, partially covered edges and a single submission.

### Vertex JIT uniform operands

For coordinate and vertex programs, defer eligible uniform reads to the
first use. If a scalar is needed only by one floating multiply, add or
subtract, consume one FIFO token directly on that instruction. The other
operand can use either register bank. With an A-bank source the FIFO uses
port B. When both operands need distinct reads, emit the other load first
and keep the descriptor sequence in hardware read order. The feedback
path retains the existing instruction selection.

This preserves intermediate matrix-vector results, subtraction order and
the existing uniform layout. Reassociating matrix products could change
rounding. The vsnative test executes both streams for all 16 lanes,
including a separate normal transform, repeated reads and subtraction.

### Browser draw command encoding

The Oxide binding in `lib/oxide/page_gl.rs` writes ordinary integer
`drawArrays` and `drawElements` calls into the existing WebGL command list.
The list still goes through validation in `lib/web/gl.c`. The JavaScript
methods handle list startup, rollover, argument coercion and negative
element offsets. Uniforms use the same byte encoder, so matrix and vector
payloads from Float32Array views need no intermediate array of integers.

The WebGL page test includes negative element offsets, misaligned
attributes and a draw count with an observable conversion.
