# VideoCore IV V3D + TinyGL (Option A: OpenGL 1.x Frontend → HW V3D Backend)

See the [WebGL C profile](webgl.md) for linked vertex and fragment shaders.

See [V3D Lab](v3d-lab.md) for direct hardware experiments and the
[OpenGL interface plan](../V3D_LAB_PLAN.md) for future extensions.
[QPU Lab](qpu-lab.md) shares the driver's submission guard because standalone
compute and rendering use the same VPM. A conflicting submit returns -CZ_EBUSY.
Keep the firmware's VPMBASE reservation across draws and compute jobs.
Read it again after an engine reset. Switching this partition around each
compute job caused intermittent vertex corruption on subsequent draws.
The worker limit is derived from the reserved rows.
The private [Maps worker dispatcher](https://github.com/dj-oyu/cardputer-maps/blob/main/docs/modules/maps-qpu.md) reads VPMBASE, constrains
group size and submits one firmware control pair per worker. It shares the
same guard and timeout quarantine. Hardware synchronization is unverified.


[Editable API ideas](../TINYGL_API_CANDIDATES.md) are separate from the implemented subset below.

## 1. Architectural Goal & Division of Responsibility

| Subsystem | Engine | Role |
|---|---|---|
| **Lightweight 2D/3D UI** | **ShapoGFX** (`gui/shapo/`) | CPU AA lines, rounded rects, HUDs, lightweight wireframes (stays SW) |
| **CPU shaders** | **ShapoGFX 3D** (`apps/shaderlab`) | Per-pixel shaders written in C++, on all four cores |
| **HW Video Decode** | **VideoCore IV VCHIQ/MMAL** (`drivers/vc/`) | Fixed-function H.264 decode (366 fps) |
| **HW 3D Graphics** | **VideoCore IV V3D / 12 QPU** (`drivers/vc/v3d.c`) + **TinyGL Option A Frontend** (`gui/tinygl/`) | Full HW 3D rendering: OpenGL 1.x state/matrix/lighting API feeding real V3D Tile Binning + QPU fragment shaders + HW 24-bit Z-buffer + RGB565 direct output |

**Non-negotiable rule**: TinyGL MUST NOT use a software triangle rasterizer (`ZB_fillTriangle*`). All triangle rasterization, Z-buffering, color interpolation, and RGB565 tile store MUST execute on the real BCM2710A1 VideoCore IV V3D hardware (12 QPUs).

### 1.1 Who may use it

One V3D serves the kernel's users (sketches, `v3d`) and ELF apps with `CZ_PERM_GPU`
([elf.md](elf.md), "The V3D"). A frame waits for its end under the driver's lock (`cz_v3d_lock()`, recursive); whoever
comes meanwhile waits. Take it around calls that belong together, as `lib/tgl/target.c` does with a program and its pass.
Core 0 only: a computation on a worker core (Oxide, `cz_parallel_for`) that calls the driver panics at once instead of
sharing it unnoticed.

---

## 2. Hardware Interface (`drivers/vc/v3d.c`, `include/cz/v3d.h`)

### 2.1 Power, Clocks & MMIO
- **Peripheral base**: `CZ_PERIPH_BASE + 0x00C00000UL` (`0x3FC00000UL` on BCM2837 / BCM2710A1).
- **Enable QPU**: Mailbox property tag `0x00030012` (`ENABLE_QPU`, `u32 enable = 1`) via `cz_mbox_call_tag(0x00030012, &en, 4, 4)`.
- **Identification**:
  - `V3D_IDENT0` (`+0x000`): lower 24 bits MUST be `0x443356` (`'V','3','D'`).
  - `V3D_IDENT1` (`+0x004`): `NSLC` (slices, bits 7:4 = 3), `QUPS` (QPUs/slice, bits 11:8 = 4 → 12 QPUs), `TUPS` (TMUs/slice, bits 15:12 = 2).
  - `V3D_IDENT2` (`+0x008`): `VRIS`, `TLBSZ`, `TLBDB`.
- **Cache control**: `V3D_L2CACTL` (`+0x020`, write `1` to enable L2, `4` to clear), `V3D_SLCACTL` (`+0x024`, write `0x0F0F0F0F` to flush all slice caches before each frame).

### 2.2 DMA Memory & Bus Addresses
- All V3D-visible buffers (BCL, RCL, Tile Allocation Memory, Tile State Data Array, NV Shader State, Shader Record, QPU Fragment Shader Microcode, Vertex Buffer, RGB565 Color Output Buffer) MUST be allocated from `cz_dma_alloc()` (uncached/coherent DMA pool) and converted to VideoCore bus addresses via `CZ_DMA_BUS(ptr)` (L2-uncached `0xC0000000` alias).
- **Mandatory barrier**: `dsb sy` before writing `V3D_CT0EA` / `V3D_CT1EA`, and `dsb sy` after `V3D_CT1CS` completion before CPU reads RGB565 output.
- **No GPU lockup**: every CT0/CT1 wait is bounded (currently 900 ms) with `cz_time_ms()` plus `cz_sleep_us()`/`cz_yield()` — never a busy-spin — and logs `V3D_CT0CS`/`V3D_CT1CS`/`V3D_PCS`/`V3D_ERRSTAT` on timeout. Completion is accepted when the frame counter moves *or* when the thread left RUN state with `CTnCA == CTnEA` and PCS idle, mirroring how Linux reads it (`vc4_gem.c` starts lists with CTnCA→CTnEA writes only).

### 2.3 Two-Pass Tile-Based Deferred Rendering (TBDR)
Target surface: `320×170` (or caller-specified `w×h` up to `320×170`, 64×64 tiles → `tx = (w+63)/64 = 5`, `ty = (h+63)/64 = 3`, **15 tiles total**):

Positions and edges, as measured (run 60): the vertex shader's `FTOI` cuts towards zero, so a corner moves up to 1/16
pixel towards the centre of the viewport; a pixel whose centre lies exactly on a vertical edge belongs to the triangle on
its left, the opposite of the usual rule. Clear colours are rounded by `cz_v3d_565()`, the way the tile store rounds a face.

1. **Pass 1 — Binning Control List (BCL → `V3D_CT0CA` / `V3D_CT0EA`)**:
   - `0x70` **Tile Binning Mode Configuration**: tile alloc bus addr, size, tile state data bus addr (48 B × tiles), `tx`, `ty`, flags (`auto_init_tsda | multisample=0 | 64bit=0`).
   - `0x06` **Start Tile Binning**
   - `0x66` **Clip Window**: `(0, 0, w, h)`
   - `0x60` **Configuration Bits**: enable forward/reverse faces (per GL cull state), early-Z / depth test enable. Bit 2 (clockwise primitives) must be set for
     OpenGL's counter-clockwise front, because Y points down; Mesa sets it too. Without it culling drops the front faces (run 60).
   - `0x67` **Viewport Offset**: `(w/2 * 16, h/2 * 16)` in 12.4 fixed-point (or `(0, 0)` when TinyGL supplies screen-space 12.4 X/Y directly!).
   - `0x41` **NV Shader State**: points to 16-byte NV Shader Record (`flag_bits`, `shaded_vertex_stride`, `num_varyings`, `fs_code_bus`, `fs_uniforms_bus`, `vertex_data_bus`).
   - `0x21` **Vertex Array Primitives**: `mode = TRIANGLES (4)`, `count`, `first_vertex = 0`.
   - `0x05` **Flush All State** → `0x01` **NOP / Halt** (`V3D_BFC` increments on completion).

2. **Pass 2 — Rendering Control List (RCL → `V3D_CT1CA` / `V3D_CT1EA`)**:
   - `0x72` **Clear Colors**: RGBA clear color (duplicated 32-bit×2), 24-bit Z clear (`0xFFFFFF`), stencil `0`.
   - `0x71` **Tile Rendering Mode Configuration**: color buffer bus addr, `w`, `h`, flags (`LINEAR` + `BGR565` or `RGBA8888` — use `BGR565` / `RGB565` linear for zero-copy `cz_gfx_present()`!).
   - `0x73` **Tile Coordinates** `(0, 0)` + `0x1C` **Store Tile Buffer General** in "None" mode (the dummy store that makes the tile buffer pick up the new clear values; `0x1D` is *Load*, not Store — corrected against `vc4_packet.xml` after the first device round):
   - For each tile `(x, y)` in `0..tx-1`, `0..ty-1`:
     - `0x73` **Tile Coordinates** `(x, y)`
     - `0x11` **Branch to Sub-List**: `tile_alloc_bus + (y * tx + x) * 32`
     - `0x18` **Store Multi-Sample Resolved Tile Color Buffer** (or `0x19` EOF on the last tile!).  The tile buffer always holds 4× samples internally, so a plain RGB565 flush uses these MS-resolved stores, which is what completes on the real chip.

3. **Pre-assembled QPU Fragment Shaders (`drivers/vc/v3d_shaders.h`)**:
   - **NV Vertex Format** (when TinyGL frontend performs modelview/projection/lighting in float and emits screen-space NV vertices):
     - `int16_t xs, ys` (12.4 fixed-point screen coordinates)
     - `float zs` (`0.0f .. 1.0f` depth for HW 24-bit Z-buffer)
     - `float rhw` (`1.0f / w` for perspective-correct varying interpolation)
     - `float r, g, b` (3 varyings: vertex RGB color in `0.0f .. 1.0f`)
     - Total stride = **24 bytes** (`num_varyings = 3`).
   - **Fragment Shader (`v3d_fs_gouraud`)**:
     - Reads 3 varyings (`r, g, b`) via `r0 = vary`, adds `r5` (`W` interpolation), packs `r, g, b, 1.0` into `tlb_colour_all` (RGBA8888 → HW converts to RGB565 on tile store!), executes `thrend` + `sbwait` / `sbdone`!
     - Assembled statically as a `static const u32 v3d_fs_gouraud[]` array with full instruction-by-instruction comments matching the Broadcom VideoCore IV 3D Architecture Reference Guide.

---

## 3. TinyGL Option A Frontend (`gui/tinygl/`, `include/cz/gl.h`)

The shared `<cz/gl.h>` also declares the [programmable API](webgl.md).
Existing TinyGL sketches and classic ELF binaries keep the V3D draw list.
ELF apps can also import the programmable API from libcz. The classic hardware path implements the following
**OpenGL 1.x API** with rasterization in `drivers/vc/v3d.c`.
- **Implemented OpenGL 1.x subset**:
  - Context lifecycle: `cz_gl_create(w, h)`, `cz_gl_destroy(ctx)`, `cz_gl_begin_frame(ctx)`, `cz_gl_end_frame(ctx, dst_rgb565)`
  - Matrix stack: `glMatrixMode(GL_MODELVIEW | GL_PROJECTION)`, `glLoadIdentity`, `glPushMatrix`, `glPopMatrix`, `glTranslatef`, `glRotatef`, `glScalef`, `glFrustum`, `glOrtho`, `glViewport`
  - State: `glClearColor`, `glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)`, `glEnable/glDisable(GL_DEPTH_TEST | GL_CULL_FACE | GL_LIGHTING | GL_LIGHT0)`, `glLightfv` (directional diffuse + ambient)
  - Added for [sketches](tgl.md): `glLoadMatrixf`, `glMultMatrixf`, `cz_gl_frame_info` (the last
    frame's vertices, draws and dropped vertices), and `cz_gl_create_recorder`, a context that collects frames without a V3D
  - The clear colour's green channel was scaled to 31 instead of 63 (half as bright) until these were added
  - Geometry submission: `glBegin(GL_TRIANGLES | GL_QUADS | GL_TRIANGLE_STRIP)`, `glEnd`, `glVertex3f`, `glColor3f`, `glNormal3f`
- **Vertex work on the QPUs (the default, `cz_gl_set_hw_transform(ctx, true)`)**: `glVertex3f`
  only stores the object-space vertex (position, the current normal and colour: 36 bytes,
  `cz_v3d_gl_vertex_t`) in the DMA vertex buffer. The frontend cuts the frame into draws
  (`cz_v3d_gl_draw_t`, at most 2048): a new draw starts when a matrix, the viewport, the light or an
  enable changes, and at every strip or fan; consecutive `GL_TRIANGLES`/`GL_QUADS` blocks with the
  same state share one (quads become two triangles as they arrive). Each draw carries its MVP, the
  modelview's 3x3 for normals, the light and the viewport, and the driver turns it into a GL shader
  record (`drivers/vc/v3d_vs_shader.h`): the coordinate shader (binning: clip and screen position)
  and the vertex shader (rendering: screen position, depth, 1/w and the GL_LIGHT0 colour) run on the
  QPUs, read the attributes from the VPM and write their results there. The binner clips at the near
  plane, so a triangle that crosses it is cut instead of dropped. A half-finished triangle at the end
  of a draw is dropped. The host suite runs both shaders on its QPU model and compares them with the
  CPU path vertex by vertex (`tests/host/v3d/gl_vs_test.h`).
- **How Option A connects to V3D on the CPU path** (`cz_gl_set_hw_transform(ctx, false)`; one
  glBegin mode a frame):
  - `glVertex3f` transforms the vertex through `MVP = Projection * ModelView`, computes optional `GL_LIGHT0` diffuse+ambient lighting, clips near-plane (`w > 0`), maps NDC to 12.4 screen coords `(xs, ys)`, `zs`, `1/w`, and appends a 24-byte NV vertex directly into the DMA-backed V3D vertex buffer!
  - `cz_gl_end_frame()` submits the accumulated NV vertex buffer to `cz_v3d_submit_frame()` → V3D HW Binner + 12 QPU Renderer → RGB565 DMA buffer → `cz_gfx_blit()` + `cz_gfx_present()`.
- **Host testability**:
  - On host (Linux x86_64), `tests/host/v3d/` provides a **V3D hardware mock** that parses the real BCL/RCL command streams, validates every opcode, bus address (`0xC0000000` range), tile count, NV shader record, and vertex count, and simulates a reference triangle coverage check so `tests/host/v3d/run.sh` (ASan + UBSan + TSan) verifies the full TinyGL → V3D pipeline!

---

## 4. Shell Commands & Verification

- `v3d info`: enables QPU, prints `V3D_IDENT0/1/2` (magic `'V3D'`, slices, QPUs, TMUs) and V3D status.
- `v3d tri`: submits a minimal HW-rendered Gouraud triangle via `cz_v3d_submit_frame()`, checks non-zero RGB565 output pixels, prints frame time (us) & pixel count, and optionally displays on LCD.
- `v3d gltest`: renders a 3D lit rotating cube through **TinyGL Option A (`glMatrixMode` / `glFrustum` / `glRotatef` / `glBegin(GL_TRIANGLES)` / `glEnd`) → V3D HW**, verifies non-zero pixels & frame time, and displays on LCD.
- `v3d clock [MHz]`: the measured clocks of the V3D, the CPU and the VPU core, and sets the V3D's within what the firmware allows
  (250 to 300 MHz) until the CPU's clock changes. It is 300 MHz while the CPU is at 1 GHz and 250 MHz otherwise; the governor counts
  the V3D's time as load ([power.md](power.md)). Times of two builds compare only at the same clock.
- `v3d earlyz on|off|test`: early-Z, an experiment that is off by default. On the device it took 18% off a
  scene drawn front to back and nothing off `v3dbench stress`, without a wrong pixel (run 58). The V3D then drops hidden quads before their pixels are shaded, in draws with a depth test; without
  it every pixel is shaded and the depth test comes last. It pays when near things are drawn first. `test` draws
  four scenes both ways (front to back, back to front, crossing triangles, equal depths), compares every
  pixel and prints render times, fragment cycles and clipped quads. `tests/device/earlyz.czb` runs it.
- `v3d pack [on|off]`: runs the triangle, vertex and light raytracing shaders packed (the default) or as
  emitted, and prints their lengths. `tests/device/qpupack.czb` compares the two; on the device
  packing took 12% off the light raytracer and 1.5% off `v3dbench stress` (run 58).
- `v3d irq on|off`: pass completion by interrupt or by polling (default off: see section 5).
- `v3d rtstop <k>`: bring-up. Rebuilds the raytrace shader so that it ends before stage `k` (2..11),
  or after the first `k - 100` instructions when `k >= 100`, with a constant magenta, so you can find
  where its TLB writes stop landing. `v3d rtstop 99` restores the full shader.
- The ELF app `apps/v3dbench` runs the lines of `/sd/apps/data/v3dbench/run.txt` when it starts and answers in
  `result.txt` (`tests/device/v3d.czb` shows how; allow it the chip once: `elf allow v3dbench gpu`). Below,
  `v3dbench X` means the line `X`.
- `v3dbench scene <1-6> [angle]`: draws one frame of a bench scene on the screen and prints `px=`
  (pixels that differ from the clear colour), the submit time and each pass's time.
- `v3dbench heavy [spheres spp bounces fog]`: the load of scene 6 (default 8 spheres, 2 samples per
  pixel, 6 bounces, 8 fog steps).
- **Heavy raytracer** (`CZ_V3D_FS_RAYTRACE_HEAVY`, `drivers/vc/v3d_rt_heavy_shader.h`, scene 6
  "Glass+Water+Fog"): a QPU program with loops and branches. Glass spheres refract (Snell, Schlick
  Fresnel, total internal reflection, tint); a rippled water surface (index 1.33) bends the floor and
  absorbs per channel with depth; every ray segment is ray-marched through fog, each step tested against
  every sphere for light shafts. The fog is a density field the wind carries (`CZ_V3D_RTH_U_WIND_*`).
  The water is a fast, murky green river (`FLOW_VX/VZ`, `TIME`): a swell along the current, long
  streaks drawn out along it, two short waves at angles to it that run faster than the current and
  break the pattern up, and behind every sphere that breaks the surface a wake of vortices with foam.
  The bench sets the fog to 0.16 in the air and 3.2 under water, so the floor fades with depth. Its uniforms
  (`CZ_V3D_RTH_U_*`) hold a sphere table that the shader re-reads by writing the uniforms address.
- **Shaders from outside** (`CZ_V3D_FS_USER`): `cz_v3d_user_shader()` checks and loads a program made at run time, today those of
  sketches ([tgl.md](tgl.md#shaders)). Two things to know for any new shader (run 63): interpolated varyings are off by
  more than 1/512 for most pixels, so a pixel coordinate has to be rounded, and `FTOI` keeps the low 32 bits of a number that is too large.
  A third one (run 70): the 8-bit colour pack is `floor(256 v + .5 - floor(4 v) / 4)`, not the nearest byte.
- **Render to texture**: `cz_v3d_target_create()` (`cz/v3d_tex.h`) makes a texture the V3D can draw into (RGBA8888, T format, one level, sizes in steps of
  32 up to 320 x 192, cleared to 0). `cz_v3d_user_pass()` runs the loaded program over it, or over an RGB565 buffer, and returns when the V3D has
  finished. Programs with lookups are loaded with `cz_v3d_user_shader_tex()`, which names the texture of each lookup; the driver appends the TMU's
  parameter words to the uniforms, so a program never holds an address, and refuses a pass that reads its own target. Such a program
  cannot be used with `cz_v3d_submit_frame()`. The last four programs stay loaded. A 64-bit hash filters candidates.
  The driver compares the counts, texture unit list and every instruction word before skipping validation and upload. Sketches use this as [targets](tgl.md#targets-a-shader-reads-what-another-one-drew).
- **What the driver derives** (`v3d_rth_derive`, before every frame), so any scene written against the
  uniforms gets it without help: the stream's own bus address (word 0); the sun's frame and a
  per-sphere shadow table in it (a sphere blocks the sun from a point when it lies ahead along L and
  within its radius across, instead of a ray-sphere test: the disc test is expanded to
  (A u + K) + (B v + q) with q = u^2 + v^2 once a point, so three of its eight operations run on the mul
  pipe; the factors of the spheres in front multiply, light through two glass balls is dimmed twice;
  each factor sits one sphere late in the table, so the in-order uniform stream does not wait for a
  sphere's test to finish); the current's
  direction and offset; and a wake table for every sphere through the water (up to 6). The program is
  rebuilt when either count changes: the fog march's shadow test is unrolled for the sphere count
  (it is the hot inner loop), while the loops that run once a bounce (sphere hits, wakes) stay rolled,
  so the program stays small enough for the QPU instruction cache (see the counters below).
- **Scheduler** (`drivers/vc/v3d_qpu_sched.h`, `v3d_qpu_schedule()`): a generic post-pass that packs
  the one-operation instructions our builders emit. Between branches it builds the dependences (regfile
  2 instructions, accumulators and flags 1, SFU, uniform seeks and VPM read setups 3, a branch's flags 2;
  a write may share the instruction with the last read of the old value) and fills instruction after
  instruction with the operation that has the longest chain behind it; it also tries program order and
  keeps the shorter. Uniforms, varyings, VPM rows and the TLB keep their order. Copies may use either
  pipe (`OR x,x` / `V8MIN x,x`), uniforms and varyings either read port, colour packs any order, small
  constants become small immediates, and what came before a branch goes into its empty delay slots. The
  rules are the reference guide's "Summary of Instruction Restrictions"; TLB accesses stay at the end,
  so the scoreboard is held briefly, and depth stays two instructions before the program end.
  When the second operation cannot fit, the scheduler can also reconsider
  the first operation's copy pipe or uniform/varying read port. It does not
  reverse dependencies. Before a conditional branch the priority of a flag
  write includes the settling cycle, branch and three delay slots. Independent
  instructions may then fill the tail under the same hazard checks.
  | shader | before | now |
  |---|---|---|
  | triangle (Gouraud) | 17 | 12 |
  | triangle, panel byte order | 51 | 30 |
  | coordinate | 55 | 38 |
  | vertex, lit / unlit | 99 / 60 | 68 / 42 |
  | light raytracer | 435 | 341 |
  | heavy raytracer, 8 spheres and 5 wakes | 1001 | 943 |

  The vertex shaders also got other registers: a uniform takes a read port, so the sums are in regfile B
  and their factors in accumulators. The old ones read the VPM two instructions after its setup, one less
  than the guide asks for. Host tests (`qpu_pack_test.h`) run every shader and 20000 random programs
  emitted and packed on the QPU model and compare the VPM, colour and depth bit for bit; the model stops
  on every restriction above. The times below are from before this version (the first scheduler, heavy
  raytracer only). On the device, scene 6 went 62 ms -> 36.7 ms (shadow table, forward-differenced fog density,
  unrolling) -> 33.0 ms (scheduler), then 40 ms with the rocks, wakes and foam, 37.3 ms
  (26.8 fps) with the per-bounce loops rolled again, 34.9 ms with the opaque and the glass/water
  shading skipped for batches where no live lane needs them (`qx_skip_unless`: neighbouring pixels
  mostly hit the same material, and skipped code is neither run nor fetched), and 30.8 ms (32 fps)
  with the shadow test on accumulators and the mul pipe, its factors read late, and copies in either
  pipe (fog step 119 -> 99 instructions, the program 1030 -> 949 words).
- **Many triangles** (`v3dbench stress <n> [size/1000] [frames]`: n lit particles through TinyGL, the
  time of each stage). A frame holds up to 65535 NV vertices (21845 triangles; it was 3072, and
  `glVertex3f` drops what does not fit). When the tile allocation memory is full the binner takes
  overflow blocks from a pool (`BPOA`/`BPOS`): the driver hands it 1 MiB before every binning pass
  and another (up to 4) when `PCS.BMOOM` says it ran out. Without a pool it stopped at about 16K
  small triangles, and the engine stayed wedged until a reboot; a pass that never ends now also
  switches the V3D off and on through the firmware. The polling wait scales its first sleep by the
  frame's vertex count against the frame it measured (a 100-triangle frame after a 21K one slept
  98 ms, now 0.45 ms). On the CPU path the frame is CPU-bound: TinyGL's transform and lighting take
  834 ns a vertex on the ARM (21845 triangles: 66 ms CPU, 2.0 ms binning, 2.3 ms rendering). With the
  vertex work on the QPUs (the default) `glVertex3f` takes 121 ns, the frame
  19.6 ms of CPU (of which about 12 ms is the bench making its particles) and 6.4 ms on the GPU
  (binning 2.0, rendering 4.4: the vertex shader runs again for every tile a triangle touches):
  14 -> 38 fps. 21845 large triangles take 112 ms to render (overdraw).
- **Instruction cache** of the heavy raytracer: misses come at about one per 290 instructions run,
  whatever the layout. Rolling the surface's shadow test (-23 words) changed nothing (277K misses);
  shifting the whole program by 0..448 words (`v3d rthpad <n>`, an experiment knob) moved the count
  by +-5% with no pattern and the frame time not with it. Only code that fits the cache as a whole
  (the light raytracer: 435 words then, 165 misses a frame) avoids them.
- **Performance counters**: `v3d perf on`, draw, `v3d perf` prints the V3D counters of the last
  render pass (`cz_v3d_perf_enable` / `cz_v3d_perf_read`): quads clipped by early-Z, shaded and failing the Z test, QPU idle,
  vertex, fragment and valid-instruction
  cycles, TMU / scoreboard / varying stalls, instruction and uniform cache hits and misses, L2 hits and
  misses. A miss in the QPU instruction cache costs about 46 cycles (served from L2).
- **QPU model** (`tests/host/v3d/qpu_sim.h`): the host suite runs the heavy raytracer on an interpreter
  of the instructions our builders emit, and compares every pixel with a C version of the same steps
  (`rt_heavy_test.h`, 3 settings). It stops on what the hardware would get silently wrong: a regfile
  read right after its write, r4 read too early, a uniform read right after moving the stream,
  branches in delay slots. Its instruction count predicts the device time while the program fits the
  QPU instruction cache: the light raytracer runs 98% of its cycles on valid instructions. Scene 6
  does not: at 1581 words it spent 25% of its cycles on instruction cache misses (627K misses a
  frame); rolled to 1001 words, 17% (347K); at 949 words with the skips, 15% (272K). The per-bounce
  code (about 800 words) is still larger than the cache. It writes
  `build/v3d-host/host/rt_heavy.ppm`.
- **Panel byte order** (`frame.panel_order`): the ST7789 takes RGB565 high byte first, so a frame
  normally needs a byte swap before SPI. With `panel_order` the Gouraud fragment shader
  (`v3d_fs_gouraud_panel_build`, 30 words instead of 12, NV and GL paths) writes colours whose 565
  store, read as little-endian halfwords, is already swapped: from r5, g6 and b5 it forms the swapped
  value's three fields, (g6 & 7) << 2 | b5 >> 3, (b5 & 7) << 3 | r5 >> 2 and (r5 & 3) << 3 | g6 >> 3, and
  packs them as field / 31, / 63 and / 31. The tile store then does not dither (format 2), and the clear
  colour is swapped the same way. The undithered store does not truncate: measured with `v3d storetest`,
  it rounds as (X - X/32 + 4) / 8 and (X - X/64 + 2) / 4, so a plain `x << 3` came out one step low
  near the top (248 -> 30), which after the swap is a large error; field / 31 gives the value back
  exactly under both that rule and truncation. The host suite runs both shaders on the QPU
  model over all 65536 colours; `v3d panelcheck` draws the same frame both ways on the device:
  no pixel differs by more than the plain store's dither (one step).
- **Frames with no CPU** (`v3d dmaloop [s] [nocull|dry|dump|bars|one|swap|time|empty|overlap]`, `drivers/vc/v3d_dma_chain.c`,
  on the driver `cz/v3d_chain.h` below):
  after one ordinary frame builds the control lists, a ring of DMA control blocks on one channel
  runs the V3D and the panel by itself. Per frame it clears BFC/RFC, flushes
  the V3D caches, hands over the overflow pool, starts binning, waits for BFC, starts rendering,
  waits for RFC, copies the next pose's uniforms from a 256-row table (row = frame counter), counts
  the frame, sends RAMWR (DC low) and the frame through SPI (DC high) in two parts, waiting for
  SPI TA to go down after each (see the pitfalls). The V3D writes panel byte order (above), so nothing is copied; a second channel
  drains the SPI RX FIFO for ever. `swap` renders plain RGB565 instead and starts a third channel
  (by writing its CONBLK_AD and CS) that swaps the bytes into a staging buffer with 2D DMA in 8
  parts, writing a progress byte after each, each part going to SPI as soon as it is swapped.
  With a second free full channel the swap is split in two (low and high bytes); this device has
  only one, so `one` and the default behave the same here. A wait is a branch in the style of the RP2040 "DMA machine": a block copies a
  status byte into byte 1 of the next block's source address, which then reads that row of a
  64 KiB table of control-block addresses ("go on" or "retry"); a retry is one word into the PWM
  FIFO (DREQ 5, 20 kHz), so polling costs one bus read every 50 us. The panel driver steps aside
  (`cz_st7789_raw_begin/end`) and the SPI driver lends the bus (`cz_spi_lease`). On the device a
  spinning lit cube runs at 47.4 fps with the CPU 99.9% idle and the same IRQ and timer counts as
  sleeping (`dry`); 43.8 fps with `swap` (27.8 with the swap before the transfer), every swapped
  byte checked. Alone the swap takes 15 ms (one byte per DMA beat) and the SPI transfer 20.9 ms at 41.7 MHz.
  Without the swap a frame is binning + rendering (0.2 ms for the cube) and then SPI, one after the
  other: SPI is 99% of it, and a second buffer would gain 1% (`overlap`). At 62.5 MHz (the default since run 59)
  it runs at 70 fps. `bars` sends the `lcd test` colour bars
  through the same chain to compare the panel's colours. Building blocks and their
  measurements: `v3d dmaprobe 1..7`. Pitfalls found on the way: with `CZ_DMA_TI_TDMODE`, YLENGTH n
  moves n + 1 rows (it overran a buffer and hung the device); the PWM block takes a register write
  only after a short pause; SPI CS.DONE is up from the first byte on in DMA mode (`v3d dmaprobe 7`), so
  waiting for it moved DC in the middle of RAMWR and the panel stayed black while every counter and
  pixel check passed: only someone looking at the panel sees that. TA (cleared by ADCS) is the end.
- **The chain as a driver** (`include/cz/v3d_chain.h`, `drivers/vc/v3d_chain.c`, ring in `v3d_chain_ring.h`):
  the ring above for any GL frame of up to 409 draws. One table row holds the uniforms of all draws (160 bytes
  each), so matrices, light and viewport can change; vertices, draw list and clear colour are fixed at `open`.
  - *Loop*: all rows are written first, up to 256 (`cz_v3d_chain_max_rows()`; the table is 64 KiB), and the CPU does
    nothing. The owner calls `cz_v3d_chain_check()` once a second to notice a hang.
  - *Stream*: `cz_v3d_chain_push()` queues a row while the ring runs. A byte per row says 0 "wait", 1 "take it" or 2
    "end", and the ring branches three ways on it. After copying a row the DMA clears the byte and raises its
    interrupt, which wakes a CPU waiting for a free row: no polling by the CPU. Waiting for a row, the
    DMA looks every 50 us.
  - *Ownership*: the V3D is lent (`cz_v3d_lend()`; submits return `-CZ_EBUSY`), as are SPI0, the panel, two DMA channels
    and the PWM block. Flushes meanwhile reach only the panel driver's copy, so overlays (volume, notices) are not
    seen and nothing blocks. A chain that does not stop within 500 ms is cut off and the V3D reset.
    The owner must stop when the display goes off. A kernel panic does not stop a chain, so its text may not show.
  - *Times*: with `v3d dmaloop S time` the ring copies the system timer (1 MHz) into memory at each stage of a frame and
    each frame's set into a log of 256 rows, so measuring costs the CPU nothing and the frame a few us. The command prints
    minimum, median and maximum of binning, rendering, command, pixels and the gaps, and the V3D, core and SPI
    clocks while it runs. The end of a wait is seen up to 50 us late (the pacer). `empty` moves the cube out of
    view: what remains of `render` is clearing and storing the tiles. `overlap` sends the first picture on a third
    channel while the V3D draws into its own buffer: the frame rate double buffering could reach, and, compared with
    `time`, what the two cost each other in memory traffic. The panel shows a still picture then.
  - *Tested* (`tests/host/v3d/test_chain.c`): the control blocks run on a simulated board (V3D lists, SPI, DC pin, pacer)
    that refuses overlapping passes, uniforms changed under a pass and SPI or DC touched during a transfer. Every
    picture on the panel must carry the right row. The ring of `v3d dmaloop`, in all its modes, is hashed and equal to
    the one measured on the device before the split. **Not run on the device yet**: this version of `dmaloop`, the
    stream and tables of more than one draw (`tests/device/dmachain.czb`).
- **ERRSTAT**: bit 12 (VCDI, "VCD idle") is always set and is a state, not an error. Bits 13 and 14
  (VCMRE / VCMBE, the vertex cache manager in the render and the binning pass) are set by frames
  whose tiles use more vertices than the vertex cache holds: on the device from about 18
  screen-sized triangles or about 41 small ones (`v3dbench stress N`, `v3d reset` / `v3d err`
  between runs), not by single small frames. The NV path sets 13, the GL path both (its coordinate
  shader runs in the binner). The hardware fetches the vertices again and the image is right:
  `v3d vcmtest N` draws N large flat triangles and checks every pixel against a CPU coverage test,
  and finds none wrong up to 120. VPACNTL (the VPM allocator limits) and a PRIMITIVE_LIST_FORMAT
  packet in the bin list do not change it. So the driver treats 12 to 14 as status and logs only
  other bits, once each when first seen (it used to warn after every frame, 500 lines a second in
  the bench, which filled the log and twice hung the console). `v3d rd/wr <off> [val]` read and
  write a V3D register for bring-up.
- **On the device**: `tools/czterm.py batch -f tests/device/v3d.czb --out build/hw/v3d [--update IMG]`
  runs info, tri, the bench, three scene screenshots and the firmware mailbox check over one
  connection in about 16 s (about 50 s more with the install).
- **Formal verification**: `formal/cbmc_v3d_cl.c` verifies BCL/RCL buffer bounds, tile count arithmetic, and `CZ_DMA_BUS` address invariants with CBMC (`formal/run.sh`).

---

## 5. What the real chip taught us (first hardware bring-up)

The Cardputer Zero reports V3D **version 2** (`IDENT0=0x02443356`, `IDENT1=0xc1102431`: 3 slices ×
4 QPU = 12, TMU 2, rev 1, VPM 12 KB).  Measured behaviour, in the order it was found:

* **Binning works as framed** (`vc4_packet.xml` offsets): the binner parses our BCL, fills the tile
  allocation memory, and its frame counter moves immediately.
* **`WAIT_ON_SEMAPHORE` wedges the renderer on this chip.**  A render list carrying it stops right
  after that packet (`CT1CA` frozen, `CT1CS` RUN|SUBS, `RFC` never moves) even though binning
  completed and its `INCREMENT_SEMAPHORE` ran; remove the packet and the same list renders to
  completion.  `submit_frame()` already waits for the binning pass in software before starting the
  renderer, so the wait is now **off by default**; `cz_v3d_frame_t.wait_semaphore` / `v3d tri sem`
  opts back in for experiments.
* The NV shader record needs the documented shader flags: bit 0 (single-threaded fragment shader)
  and bit 3 (`VC4_SHADER_FLAG_SHADED_CLIP_COORDS`, because our NV vertices arrive with screen-space
  12.4 coordinates).  `v3d tri fl=<hex>` overrides the flag word during bring-up.
* **Stores**: the MS-resolved colour stores (code 24, last tile 25) complete, and general stores do
  too.  Code 29 (0x1D) is *Load Tile Buffer General*; the earlier doc line claiming it as Store was
  wrong (general store is 28 / 0x1C).
* Mesa's clipper state (Clip Window, Viewport Offset, Clipper XY scaling, Clipper Z scale/offset,
  Z min/max planes) is emitted in the BCL like `vc4_emit.c`; it did not change the hang but matches
  a known-good driver.
* `ERRSTAT=0x00001000` (bit 12, "VCDI" in the hermanvg map) stays asserted through successful frames
  on this chip; no reference we have documents its meaning.  Each frame reports it (`err=`) instead
  of treating it as a failure.
* **Waiting for a pass.** Until 2026-12-21 the wait's first look at the hardware came after two
  1 ms sleeps, so every frame took at least 4.0 ms whatever the GPU did. It now sleeps through 7/8
  of what the last pass of the same kind took, then looks again after 1/32 of the time spent so far
  (10..500 us); a pass found already done at the first look drops the guess, so the next one is
  measured from the start. The eight-entry FIFO matches the shader hash, dimensions and
  tiling before reusing a prediction. A miss starts without a prediction so a heavy landscape
  cannot impose its wait on the next presentation pass merely by sharing a table index.
* **The V3D interrupt is off by default.** It does reach the ARM (GPU IRQ 10, `CZ_IRQ_V3D`;
  `INTENA` FLDONE ends the binning list, FRDONE the render list, as in Linux `vc4_irq.c`), and it
  was 2% faster on the raytrace (506 vs 497 fps). But the same line reaches the VideoCore: with
  FLDONE/FRDONE enabled, one `v3dbench run` (a few hundred frames) left the firmware mailbox timing
  out (`-110`) until the next reboot, so `update status` lost tryboot. With polling, three runs in a
  row leave it answering. `v3d irq on|off` switches at run time for experiments; `v3d info`
  prints `completion: polling|interrupt (N interrupts)`.
  A diagnostic kernel built with `-D CZ_V3D_IRQ_PROBE` additionally supports
  `v3d irqprobe bin` or `v3d irqprobe render` once per boot. Each test takes
  three reference frames, arms just one source, masks it in the ISR and
  checks every pixel and the firmware revision after each draw. On hardware
  even the first isolated IRQ of either kind left mailbox calls timing out.
  Reboot before using tryboot. Keep both sources disabled in normal operation.
* **Without a depth test the compare function must be ALWAYS.** The configuration bits had 0
  (NEVER) when `depth_test` was false; the fragment shader's TLB Z write then threw every colour
  away, so the raytrace scene stored only the clear colour (after the first frame of a boot,
  which came out black). The bench measured an empty screen until this was fixed.
* `v3d dump` prints both control lists' wire bytes and bus ranges plus the tile memory layout, which
  is how the stall offsets above were measured.

See the [V3D hardware profiler](v3d-profiler.md) for counter groups and measurement boundaries.

### Fullscreen target geometry

For texture-free user programs of at least 1024 QPU words rendered into a
tiled target, the driver draws one triangle at (0,0), (2w,0), (0,2h).
The original clip window bounds the draw. The two coordinate varyings
scale with the vertices, so pixel centres retain their target coordinates.
This avoids duplicate shading groups along the diagonal. The 1024-word
threshold limits the change to expensive programs and is not a measured
break-even point. Short shaders, texture reads, LCD output and built-in
raytracers keep their existing geometry. The host GPU test checks the
clip window and primitive count at 1023 and 1024 words. Hardware replay
covers Spring River at 320 × 128. Other target sizes have not been
compared pixel by pixel on hardware.

### Keeping large fragment programs near 16 KiB

One VC4 instruction word is eight bytes. The 2048-word target comes from
the instruction-only sweep in v3d-profiler.md. It is a heuristic, not a
shader size limit. The compiler uses two cheap proxies before final length
is known.

* On equal partner counts in fullscreen IR, prefer banks in groups of
  four (BBBB AAAA) at 256–2048 operations and pairs (AA BB) at 2049–3072. This reduces moves needed to read
  two values through the same port. Retry ordinary allocation only if
  emitted code exceeds capacity. Both orders try all bank registers.
  Skip decoding unrelated operand lists during the partner scan.
* Above 2048 unpacked words the scheduler can try another ordering for
  blocks of 5–192 operations. Favor long-latency writes and constrained
  reads. Include conditional branch delay slots in the block cost.
  Small programs keep their previous schedule.

The same code runs during pack construction and on-device compilation.
Use shcache pack-off before each benchmark to isolate the on-device path.
The TinyGL host suite compares three landscape shaders against the CPU
for three cue values. The VC4 suite also compares 512 pairs of padded
programs at 2048 and 2049 words against simulated execution.

### Bounded scheduling and register allocation work

The QPU scheduler reuses its output storage during block scheduling to
record successors and their latencies. Dense blocks fall back to scanning
any prefix that did not fit. Blocks with 6–384 operations can try a reversed
tie order when the earlier candidates miss the dual-issue lower bound.
The scheduler selects that order only for a lower estimated local cost.

The register allocator indexes the later-defined operand's partner uses
and records the next branch and SFU/texture boundary in a backward pass.
Each input IR instruction needs two extra bytes of transient link storage.
This index is rebuilt on each allocation attempt. When fewer constants
are available than requested, skip retries that would hoist exactly the
same values. For up to 192 IR operations a non-immediate constant becomes
eligible at two weighted uses, otherwise at three.

Small top-level arithmetic loops can expand up to 320 trial operations
when their trip count is known and at most 16, the body has up to 20
operations, fewer than 64 precede it and the shader fits 192 tokens.
The host suite compares the resulting pixels with forced rolling.
See v3d-profiler.md for the host-only search over alternative policies.

### Cycle-guided JIT choices

For equal schedule costs the scheduler favors earlier first and last TMU0 S
writes (2:1, capped at 21 words each). This reuses existing trials. For
textured programs the register bank tie masks are 0x07 for 128–511 IR ops,
0xe9 for 512–2048 and 0xa9 for 2049–3072. The offline selection minimized
summed predicted cycles per class subject to no increase in words, peak lines
or predicted cycles on any calibration case (steam/sheet, room/wake, mirror).
These are empirical preferences. They do not guarantee lower waits on every
pass. See BENCHMARK.md for the wake regression and v3d-profiler.md for replay.

### Programmable RGB565 clears and array validation

For a full unmasked default-target color clear with a bound shader on
hardware, the frontend can keep the RGB565 clear value in the context
until submission. A successful linked tile pass consumes it as its
background. Readback, software fallback, empty submission, direct output
access and partial CPU draws materialize pending color first. Resize drops
the old target's pending state. Scissor, MSAA, RGBA, FBOs, reference and
emulated paths still clear eagerly. No public API or shader change is
required. The arrays probe checks a clear followed by a clear-color change
and readback without a draw.

Array preflight walks linked symbols once per draw to find used attribute
locations. Enabled sources still undergo bounds and mapping checks before
the first vertex, including instanced divisors.

### Direct triangle replay

When a state barrier drains a validated triangle stream, try the linked
draw directly. The current VBO mapping, byte range and layout are still
checked. A gather or software fallback must enter the ordinary array
path, including preflight and primitive assembly. Contiguous extensions
still validate each new range. No client pointer is cached across calls.

## CPU-readable targets and repeated GL draws

Kernel clients that composite in software can use `cz_gl_create_cached`.
The RGB565 surface owns complete cache lines, with space for the last
four-row tile group. The driver maintains cache visibility around GPU writes.
Wait for completion before reading the output. Do not swap this target or
pass it to `cz_display_show`. Ordinary DMA targets remain available.

Linked draws cache the last validated vertex layout per context. Layout,
object and link changes invalidate the entry. Each use still checks buffer
state and the requested range. Shader compilation checks the in-memory stage
cache before allocating a compiler thread. Misses retain the worker path.
Neither cache requires application-specific shader or geometry identifiers.
