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
- **No GPU lockup**: Every CT0/CT1 wait MUST enforce a bounded timeout (e.g. 250 ms) using `cz_time_us()` + `cz_yield()`, logging `V3D_CT0CS`/`V3D_CT1CS`/`V3D_ERRSTAT` on timeout and resetting control lists (`V3D_CT0CS = 1<<15`, `V3D_CT1CS = 1<<15`).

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
   - `0x73` **Tile Coordinates** `(0, 0)` + `0x1D` **Store Tile Buffer General** (dummy clear store or per-tile loop):
   - For each tile `(x, y)` in `0..tx-1`, `0..ty-1`:
     - `0x73` **Tile Coordinates** `(x, y)`
     - `0x11` **Branch to Sub-List**: `tile_alloc_bus + (y * tx + x) * 32`
     - `0x18` **Store Multi-Sample Resolved Tile Color Buffer** (or `0x19` EOF on the last tile!) → `V3D_RFC` increments on completion.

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
  - Geometry submission: `glBegin(GL_TRIANGLES | GL_QUADS | GL_TRIANGLE_STRIP)`, `glEnd`, `glVertex3f`, `glColor3f`, `glNormal3f`
- **How Option A connects to V3D**:
  - `glVertex3f` transforms the vertex through `MVP = Projection * ModelView`, computes optional `GL_LIGHT0` diffuse+ambient lighting, clips near-plane (`w > 0`), maps NDC to 12.4 screen coords `(xs, ys)`, `zs`, `1/w`, and appends a 24-byte NV vertex directly into the DMA-backed V3D vertex buffer!
  - `cz_gl_end_frame()` submits the accumulated NV vertex buffer to `cz_v3d_submit_frame()` → V3D HW Binner + 12 QPU Renderer → RGB565 DMA buffer → `cz_gfx_blit()` + `cz_gfx_present()`.
- **Host testability**:
  - On host (Linux x86_64), `tests/host/v3d/` provides a **V3D hardware mock** that parses the real BCL/RCL command streams, validates every opcode, bus address (`0xC0000000` range), tile count, NV shader record, and vertex count, and simulates a reference triangle coverage check so `tests/host/v3d/run.sh` (ASan + UBSan + TSan) verifies the full TinyGL → V3D pipeline!

---

## 4. Shell Commands & Verification

- `v3d info`: enables QPU, prints `V3D_IDENT0/1/2` (magic `'V3D'`, slices, QPUs, TMUs) and V3D status.
- `v3d tri`: submits a minimal HW-rendered Gouraud triangle via `cz_v3d_submit_frame()`, checks non-zero RGB565 output pixels, prints frame time (us) & pixel count, and optionally displays on LCD.
- `v3d gltest`: renders a 3D lit rotating cube through **TinyGL Option A (`glMatrixMode` / `glFrustum` / `glRotatef` / `glBegin(GL_TRIANGLES)` / `glEnd`) → V3D HW**, verifies non-zero pixels & frame time, and displays on LCD.
- **Formal verification**: `formal/cbmc_v3d_cl.c` verifies BCL/RCL buffer bounds, tile count arithmetic, and `CZ_DMA_BUS` address invariants with CBMC (`formal/run.sh`).
