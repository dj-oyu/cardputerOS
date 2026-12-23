# VideoCore IV V3D + TinyGL (Option A: OpenGL 1.x Frontend → HW V3D Backend)

## 1. Architectural Goal & Division of Responsibility

| Subsystem | Engine | Role |
|---|---|---|
| **Lightweight 2D/3D UI** | **ShapoGFX** (`gui/shapo/`) | CPU AA lines, rounded rects, HUDs, lightweight wireframes (stays SW) |
| **HW Video Decode** | **VideoCore IV VCHIQ/MMAL** (`drivers/vc/`) | Fixed-function H.264 (366 fps) & JPEG (74 ms) decode |
| **HW 3D Graphics** | **VideoCore IV V3D / 12 QPU** (`drivers/vc/v3d.c`) + **TinyGL Option A Frontend** (`gui/tinygl/`) | Full HW 3D rendering: OpenGL 1.x state/matrix/lighting API feeding real V3D Tile Binning + QPU fragment shaders + HW 24-bit Z-buffer + RGB565 direct output |

**Non-negotiable rule**: TinyGL MUST NOT use a software triangle rasterizer (`ZB_fillTriangle*`). All triangle rasterization, Z-buffering, color interpolation, and RGB565 tile store MUST execute on the real BCM2710A1 VideoCore IV V3D hardware (12 QPUs).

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

1. **Pass 1 — Binning Control List (BCL → `V3D_CT0CA` / `V3D_CT0EA`)**:
   - `0x70` **Tile Binning Mode Configuration**: tile alloc bus addr, size, tile state data bus addr (48 B × tiles), `tx`, `ty`, flags (`auto_init_tsda | multisample=0 | 64bit=0`).
   - `0x06` **Start Tile Binning**
   - `0x66` **Clip Window**: `(0, 0, w, h)`
   - `0x60` **Configuration Bits**: enable forward/reverse faces (per GL cull state), early-Z / depth test enable.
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

TinyGL Option A provides the familiar **OpenGL 1.x API** while delegating ALL rasterization to `drivers/vc/v3d.c`:
- **Implemented OpenGL 1.x subset**:
  - Context lifecycle: `cz_gl_create(w, h)`, `cz_gl_destroy(ctx)`, `cz_gl_begin_frame(ctx)`, `cz_gl_end_frame(ctx, dst_rgb565)`
  - Matrix stack: `glMatrixMode(GL_MODELVIEW | GL_PROJECTION)`, `glLoadIdentity`, `glPushMatrix`, `glPopMatrix`, `glTranslatef`, `glRotatef`, `glScalef`, `glFrustum`, `glOrtho`, `glViewport`
  - State: `glClearColor`, `glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)`, `glEnable/glDisable(GL_DEPTH_TEST | GL_CULL_FACE | GL_LIGHTING | GL_LIGHT0)`, `glLightfv` (directional diffuse + ambient)
  - Added for [sketches](tgl.md): `glLoadMatrixf`, `glMultMatrixf`, `cz_gl_normalize_light`, `cz_gl_frame_info` (the last
    frame's vertices, draws and dropped vertices), and `cz_gl_create_recorder`, a context that collects frames without a V3D
  - The clear colour's green channel was scaled to 31 instead of 63 (half as bright) until these were added
  - Geometry submission: `glBegin(GL_TRIANGLES | GL_QUADS | GL_TRIANGLE_STRIP)`, `glEnd`, `glVertex3f`, `glColor3f`, `glNormal3f`
- **Vertex work on the QPUs (the default, `cz_gl_set_hw_transform(ctx, true)`)**: `glVertex3f`
  only stores the object-space vertex (position, the current normal and colour: 36 bytes,
  `cz_v3d_gl_vertex_t`) in the DMA vertex buffer. The frontend cuts the frame into draws
  (`cz_v3d_gl_draw_t`, at most 512): a new draw starts when a matrix, the viewport, the light or an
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
- `v3d irq on|off`: pass completion by interrupt or by polling (default off: see section 5).
- `v3d rtstop <k>`: bring-up. Rebuilds the raytrace shader so that it ends before stage `k` (2..11),
  or after the first `k - 100` instructions when `k >= 100`, with a constant magenta, so you can find
  where its TLB writes stop landing. `v3d rtstop 99` restores the full shader.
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
- **Scheduler** (`drivers/vc/v3d_qpu_sched.h`, `v3d_qpu_schedule()`): a generic post-pass for programs
  built with the `qpu_asm_t` helpers. It splits the one-operation instructions into operations and
  packs them into both pipes at the earliest instruction their latencies allow (regfile 2,
  accumulators 1, SFU 3, flags 1, branch flags 2, uniforms 3 after a stream move), drops the NOPs that
  only waited, keeps branches with their delay slots, signals, varyings and the TLB in place, and
  relocates branch offsets. A plain copy (add `OR x,x`) goes into the mul pipe as `V8MIN x,x` when
  only that pipe is free (most copies are the ones the builders insert when both operands sit in the
  same register file). The host test checks the packed program against the unpacked one bit for
  bit. On the device, scene 6 went 62 ms -> 36.7 ms (shadow table, forward-differenced fog density,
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
  vertex work on the QPUs (`v3dbench path qpu`, the default) `glVertex3f` takes 121 ns, the frame
  19.6 ms of CPU (of which about 12 ms is the bench making its particles) and 6.4 ms on the GPU
  (binning 2.0, rendering 4.4: the vertex shader runs again for every tile a triangle touches):
  14 -> 38 fps. 21845 large triangles take 112 ms to render (overdraw).
- **Instruction cache** of the heavy raytracer: misses come at about one per 290 instructions run,
  whatever the layout. Rolling the surface's shadow test (-23 words) changed nothing (277K misses);
  shifting the whole program by 0..448 words (`v3d rthpad <n>`, an experiment knob) moved the count
  by +-5% with no pattern and the frame time not with it. Only code that fits the cache as a whole
  (the light raytracer: 435 words, 165 misses a frame) avoids them.
- **Performance counters**: `v3d perf on`, draw, `v3d perf` prints the V3D counters of the last
  render pass (`cz_v3d_perf_enable` / `cz_v3d_perf_read`): QPU idle, fragment and valid-instruction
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
  (`v3d_fs_gouraud_panel_build`, 51 words instead of 17, NV and GL paths) writes colours whose 565
  store, read as little-endian halfwords, is already swapped: from the packed word it forms
  v = r5<<11 | g6<<5 | b5, swaps it to s, and writes s's fields as the R, G and B channels, each with
  its top bits repeated below. The tile store then does not dither (format 2), and the clear colour
  is swapped the same way. The undithered store does not truncate: measured with `v3d storetest`,
  it rounds as (X - X/32 + 4) / 8 and (X - X/64 + 2) / 4, so a plain `x << 3` came out one step low
  near the top (248 -> 30), which after the swap is a large error; repeating the top bits gives the
  value back exactly under both that rule and truncation. The host suite runs both shaders on the QPU
  model over all 65536 colours; `v3d panelcheck` draws the same frame both ways on the device:
  no pixel differs by more than the plain store's dither (one step).
- **Frames with no CPU** (`v3d dmaloop [s] [nocull|dry|dump|bars|one|swap]`, `drivers/vc/v3d_dma_chain.c`):
  after one ordinary frame builds the control lists, a ring of DMA control blocks on one channel
  runs the V3D and the panel by itself. Per frame it clears BFC/RFC, flushes
  the V3D caches, hands over the overflow pool, starts binning, waits for BFC, starts rendering,
  waits for RFC, copies the next pose's uniforms from a 256-row table (row = frame counter), counts
  the frame, sends RAMWR (DC low) and the frame through SPI (DC high) in two parts, waiting for SPI
  DONE after each. The V3D writes panel byte order (above), so nothing is copied; a second channel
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
  byte checked. Alone the swap takes 15 ms (one byte per DMA beat) and the SPI transfer about 14 ms.
  Without the swap a frame is binning + rendering (about 7 ms) and then SPI, one after the other;
  rendering the next frame into a second buffer during SPI would bring it to the SPI rate (about
  69 fps), which needs two render lists. `bars` sends the `lcd test` colour bars
  through the same chain to compare the panel's colours. Building blocks and their
  measurements: `v3d dmaprobe 1..6`. Pitfalls found on the way: with `CZ_DMA_TI_TDMODE`, YLENGTH n
  moves n + 1 rows (it overran a buffer and hung the device); the PWM block takes a register write
  only after a short pause.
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
4 QPU = 12, TMU 2, rev 1, VPM 12 MB).  Measured behaviour, in the order it was found:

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
  measured from the start. A few wakeups per pass, no busy spin.
* **The V3D interrupt is off by default.** It does reach the ARM (GPU IRQ 10, `CZ_IRQ_V3D`;
  `INTENA` FLDONE ends the binning list, FRDONE the render list, as in Linux `vc4_irq.c`), and it
  was 2% faster on the raytrace (506 vs 497 fps). But the same line reaches the VideoCore: with
  FLDONE/FRDONE enabled, one `v3dbench run` (a few hundred frames) left the firmware mailbox timing
  out (`-110`) until the next reboot, so `update status` lost tryboot. With polling, three runs in a
  row leave it answering. `v3d irq on|off` switches at run time for experiments; `v3d info`
  prints `completion: polling|interrupt (N interrupts)`.
* **Without a depth test the compare function must be ALWAYS.** The configuration bits had 0
  (NEVER) when `depth_test` was false; the fragment shader's TLB Z write then threw every colour
  away, so the raytrace scene stored only the clear colour (after the first frame of a boot,
  which came out black). The bench measured an empty screen until this was fixed.
* `v3d dump` prints both control lists' wire bytes and bus ranges plus the tile memory layout, which
  is how the stall offsets above were measured.
