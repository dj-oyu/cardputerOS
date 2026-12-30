# TinyGL OpenGL API candidates

**Working notes for driver experiments.** Add, split, reorder or delete rows
as the driver changes. A row is a hypothesis about usefulness. It conveys
no support guarantee, delivery commitment or conformance claim.

For available C declarations see [gl.h](../include/cz/gl.h). Check actual
behaviour in [gl_frontend.c](../gui/webgl/gl_frontend.c), the
[V3D driver](../drivers/vc/v3d.c) and [tests](../tests/host/v3d/).
Keep this file out of capability discovery, code generation and agent
prompts that describe what the device can run.

**Implementation snapshot on `feat/v3d-compute`** (145 distinct public `gl*`
functions). A check marks a declared entry point with a frontend implementation
within the [documented subset](modules/webgl.md). It does not certify
every test in the last column, device validation or full GL conformance.
Checks on Web rows cover the stated subset. The original requests remain below for comparison.
The first four tables of calls cover 109 functions, including the two ES
depth variants. The additional calls below cover 12 more, and compute
covers four including readback. Web experiments add 19 calls from B5 and
one compiler control from B4.
Keep every row during hardware evaluation. Review the
[module limits and test paths](modules/webgl.md)
before assigning further work. Maps remains an independent low-level
reference pending device validation and measurements.

| Parallel work area | Files within gui/webgl |
|---|---|
| State, transforms and submission | gl_frontend.c, gl_state.inc, gl_geometry.inc, gl_surface.inc |
| Arrays, VBO and SSBO storage | gl_arrays.inc |
| Textures, attachments and readback | gl_texture.inc |
| Programs, uniforms and dispatch | gl_shader.inc |

## How to use this list

Prefer a small set of calls that lets an agent finish a familiar program
without knowing the board. Pick one workload, test the relevant driver
path, then revise the row. Record a useful finding beside the experiment.
Drop a candidate if another standard call covers the use case or if its
cost outweighs the benefit. Once implemented, move support details to the
header, module guide and tests, mark the row and keep it during device evaluation.
Revise the checks as the driver evolves.

Use desktop OpenGL 1.x conventions for the existing immediate-mode path.
Keep [OpenGL ES 2.0](https://registry.khronos.org/OpenGL/specs/es/2.0/es_full_spec_2.0.pdf)
and GLSL ES 1.00 examples separate. Shared names below refer to the
behaviour of the selected profile. Preserve standard arguments, tokens,
state lifetime and error behaviour. Keep DMA, QPU instructions, built-in
shader IDs and hardware counters behind the driver.

## Revisit existing behaviour first

These names already occur in the frontend. Check these cases when working
on the corresponding driver path.

| Implemented | Existing calls | Why revisit | Smallest revealing test |
|---|---|---|---|
| ✅ | glBegin, glEnd, glEnable, glDisable | Draws in a batch must retain their original mode and depth/cull state. | Draw two independent strips and a triangle with different state. Look for connectors and state leaking backwards. |
| ✅ | glClear, glClearColor | Masks and clear-only frames must survive batching. | Clear colour alone, depth alone and both. Include a clear-only frame and a clear between draws. |
| ✅ | glVertex3f, glFrustum | Dropping an individual vertex with nonpositive W can change later primitive grouping. | Move one triangle across the near plane. An unrelated triangle must stay intact. |
| ✅ | glViewport, glOrtho | GL window coordinates and the LCD have different origins. | Label four corners and use an offset viewport. Compare to readback. |
| ✅ | glNormal3f, glLightfv | Nonuniform scaling needs the correct normal transform. | Compare an oblique face before and after scaling with a directional light. |

## First candidates to try

The order is provisional. Each row can be taken independently when its
driver prerequisites are ready.

| Implemented | Use case | Candidate calls or tokens | Driver experiment or reason to defer |
|---|---|---|---|
| ✅ | Let generated code diagnose mistakes | glGetError, glGetString, glGetIntegerv, glGetFloatv, glIsEnabled | Try an invalid enum, matrix stack underflow and a legal draw. Report only real limits. Avoid advertising an unimplemented GL version. |
| ✅ | Draw 2D overlays and imported transforms in immediate mode | glVertex3fv, glColor3fv, glLoadMatrixf, glMultMatrixf | Compare a column-major transform against the existing translate/rotate sequence. |
| ✅ | Control occlusion and face orientation | glDepthFunc, glDepthMask, glDepthRange, glDepthRangef, glClearDepth, glClearDepthf, glFrontFace, glCullFace, glPolygonOffset | Use depth, zfight, winding and reject. Check a depth-tested overlay with writes disabled. |
| ✅ | Clip UI and preserve channels | glScissor, GL_SCISSOR_TEST, glColorMask | Test a clipped clear crossing a tile boundary. Preserve pixels outside the box and masked channels. |
| ✅ | Draw textured sprites and cubes | glGenTextures, glBindTexture, glDeleteTextures, glTexImage2D, glTexParameteri, glPixelStorei | Upload an asymmetric 2×2 image and an odd-width RGB image. Check unpack alignment, filtering, wrap and resource reuse. TMU word reads alone do not demonstrate texture sampling. |
| ✅ | Feed fixed-function texture coordinates | glTexCoord2f, glTexCoord2fv, glTexEnvi, GL_TEXTURE_2D | Compare replacement and modulation on a receding quad. Verify perspective correction and a texture switch within one frame. |
| ✅ | Composite translucent layers | glColor4f, glColor4ub, GL_BLEND, glBlendFunc, glBlendEquation | Carry alpha through the pipeline. Compare source-over and additive particles in both draw orders on RGB565. Keep glColor4f and glColor4ub on the desktop path. |
| ✅ | Reuse geometry | glDrawArrays, glDrawElements, GL_UNSIGNED_SHORT | Compare listquad, strip and fan, then an indexed cloth grid. Validate offsets, counts, index bounds and repeated draws. |
| ✅ | Supply desktop client arrays | glEnableClientState, glDisableClientState, glVertexPointer, glColorPointer, glNormalPointer, glTexCoordPointer | Start with interleaved positions and colours. Check stride, array lifetime and changes after submission. |
| ✅ | Verify the result from generated code | glReadPixels, GL_PACK_ALIGNMENT | Read a small odd-width rectangle. Check origin, row padding, format conversion and completion. |

## Reconsider as the backend grows

| Implemented | Workload or dependency | Candidate calls or tokens | Evidence worth collecting |
|---|---|---|---|
| ✅ | Frequent texture updates | glTexSubImage2D, glActiveTexture, glGenerateMipmap (ES 2.0) | Change one atlas region without disturbing neighbours. Add units or mip levels only after sampler and memory tests. |
| ✅ | Persistent mesh storage | glGenBuffers, glBindBuffer, glBufferData, glBufferSubData, glDeleteBuffers | Compare CPU staging with repeated draws from an existing buffer. Exercise reallocation and deletion while bound. |
| ✅ | Lines, points and simple plots | GL_LINES, GL_LINE_STRIP, GL_POINTS, glLineWidth, glPointSize (desktop) | Compare clipping, endpoints and supported widths. Check whether ordinary triangle geometry is sufficient for the intended demos. |
| ✅ | Fixed-function shading | glShadeModel, glMaterialfv, glColorMaterial, glFogf, glFogfv, GL_NORMALIZE | Try flat faces, fogged terrain and lit meshes. Remove variants that duplicate a cheaper programmable path without helping existing apps. |
| ✅ | Masks and shadows | GL_STENCIL_TEST, glStencilFunc, glStencilOp, glStencilMask, glClearStencil | Demonstrate a masked portal with independent depth and stencil clears before relying on stencil storage. |
| ✅ | Offscreen passes (ES 2.0) | glGenFramebuffers, glBindFramebuffer, glFramebufferTexture2D, glCheckFramebufferStatus, glDeleteFramebuffers | Render to a texture, then sample it in a second pass. Verify incomplete attachments, orientation and cache visibility. |
| ✅ | Offscreen depth (ES 2.0) | glGenRenderbuffers, glBindRenderbuffer, glRenderbufferStorage, glFramebufferRenderbuffer, glDeleteRenderbuffers | Confirm size matching, allocation limits and cleanup across repeated resize cycles. |
| ✅ | Antialiasing and synchronization | glGetIntegerv with GL_SAMPLES and GL_SAMPLE_BUFFERS, glFlush, glFinish | Query the actual target. Compare coverage and tile storage. Revisit synchronization when submission becomes asynchronous. |

## Programmable graphics as a separate ES 2.0 subset

A useful first program is a full-screen animated effect with one time
uniform. The lab's preassembled effects provide image references. They do
not establish GLSL compilation support.

| Implemented | Capability | Candidate calls | First check |
|---|---|---|---|
| ✅ | Compile and diagnose GLSL ES | glCreateShader, glShaderSource, glCompileShader, glGetShaderiv, glGetShaderInfoLog, glDeleteShader | Accept a minimal shader and reject an unsupported expression with a useful log. |
| ✅ | Link and switch programs | glCreateProgram, glAttachShader, glLinkProgram, glGetProgramiv, glGetProgramInfoLog, glUseProgram, glDeleteProgram | Reject mismatched varyings. Alternate two linked programs in one frame. |
| ✅ | Supply vertex attributes | glGetAttribLocation, glBindAttribLocation, glVertexAttribPointer, glEnableVertexAttribArray, glDisableVertexAttribArray | Draw interleaved position and UV data through glDrawArrays and glDrawElements. |
| ✅ | Animate and sample textures | glGetUniformLocation, glUniform1f, glUniform1i, glUniform2f, glUniform4fv, glUniformMatrix4fv | Check per-program state, inactive locations, a sampler and a changing matrix. |


### Other implemented frontend calls

- [x] Immediate vertices and colours (`glVertex2f`, `glVertex4f`, `glColor3f`, `glColor3ub`)
- [x] Texture coordinates (`glTexCoord4f`)
- [x] Matrix state (`glMatrixMode`, `glLoadIdentity`, `glPushMatrix`, `glPopMatrix`)
- [x] Transforms (`glTranslatef`, `glRotatef`, `glScalef`)

## Orders from the Web app

### Requirement checklist

These are driver capabilities, independent of integration into `lib/web`.
See [Web workloads](modules/webgl.md) for the path
selection rules and tests. The hardware paths still need device validation.

- [x] A1. Batch textured, blended, scissored quads on V3D for eligible single-atlas draws.
- [x] A2. Premultiplied source-over (`GL_ONE`, `GL_ONE_MINUS_SRC_ALPHA`) in the hardware batch.
- [x] A3. Row length, pixel and row skips, A8 uploads and subimages.
- [x] A4. `cz_gl_begin_frame_wait` arbitrates GL frames, with an immediate busy result for other V3D users.
- [ ] A5. The caller can submit and sleep on a fence. The worker still uses bounded status checks. Even one FLDONE or FRDONE IRQ disrupted firmware mailbox calls on hardware.
  - [x] `v3d waits` exposes per-pass checks and sleep timing without enabling interrupts.
  - [x] `cz_gl_submit` and `cz_gl_fence_wait`, with destruction draining the worker.
- [x] A6. Cache eight 320 x 1024 RGB565 tiles within 8 MiB, update subrectangles and reject texture feedback. Page scrolling policy belongs to the caller.
- [x] B1. Dynamic payload and object budgets via `cz_gl_set_limits`, cleanup via `cz_gl_destroy`.
- [ ] B2. EL0 processes can share libcz code with private heaps. Browser bindings, host pointer confinement and GPU fault isolation remain open.
  - [x] Preflight GPU result buffers and every source row of a mip upload before submission.
  - [x] Buffer-only vertex/index mode, range checks, zero initialization, feedback rejection and `cz_gl_context_lost` after hardware faults.
- [x] B3. RGBA8 renderbuffers and texture targets up to 512 x 512, including alpha writes, blending and readback.
- [ ] B4. General GLSL ES 1.00 remains open. The shared compiler supports helpers, bounded loops, branches, numeric uniform arrays, varying arrays and per-fragment discard.
  - [x] Scalar bool uniforms with integer and float setters, reflection and normalized readback.
  - [x] Native linked coordinate, vertex and fragment programs for the [tested subset](modules/webgl.md#native-linked-programs), with CPU fallback.
  - [x] `glMaxShaderCompilerThreadsKHR` and `GL_COMPLETION_STATUS_KHR` for cooperative background compilation.
- [x] B5. Added all 19 listed entry points within the supported types and state model.
  - [x] `glGetActiveUniform`, `glGetActiveAttrib`, `glGetShaderPrecisionFormat`, `glDetachShader`, `glValidateProgram`.
  - [x] `glUniform1fv`, `glUniform2fv`, `glUniform3f`, `glUniform3fv`, `glUniform4f`, `glUniform1iv`, `glUniformMatrix3fv`, `glVertexAttrib4f`.
  - [x] `glBlendFuncSeparate`, `glBlendEquationSeparate`, `glBlendColor`, `glStencilFuncSeparate`, `glStencilOpSeparate`, `glStencilMaskSeparate`.
- [x] B6. Two texture samples multiplied using shared UVs in one draw.
- [x] B7. 128 buffers, 32 programs, 64 shaders and 64 named textures per context.
- [x] B8. Hardware stencil-only counting and inversion on the default target with the restrictions in the module guide.
- [x] B9. Opt-in four-sample MSAA for direct and single-atlas default-target rendering.
- [x] B10. `glReadPixels` waits for its own submitted frame without a global finish.

### Second orders: what `getContext("webgl")` still lacks

Written 2026-12-28 after comparing `gui/webgl` (810b29a) with the entry points of WebGL 1. The browser still paints on the CPU and returns null from `getContext("webgl")`.
Checkboxes here track the underlying C API only. For the future browser binding, these are ordered by how many pages need them. With C1, C6 and C8-C11
all 138 entry points of WebGL 1 are ordered or there. The binding converts LUMINANCE, 4444 and 5551 pictures to RGBA itself.

- [x] C1. `glUniform2i`, `3i`, `4i`, their `iv` forms and `glUniformMatrix2fv`. The ELF probe checks integer readback and the final pixel after a mat2 transform on QEMU and hardware.
- [x] C2. `gl_PointSize` and `gl_PointCoord` (1–64 px, upper-left origin, native sprite variant with CPU fallback). Intent: particles and point clouds, the usual second WebGL demo.
- [x] C3. Eight fragment sampler2D uniforms with independent UVs (level zero, native TMU reads within the shared 256 KiB atlas, CPU fallback). Intent: three.js materials with a colour, normal and light map.
- [x] C4. `GL_DEPTH_STENCIL` renderbuffers and `GL_DEPTH_STENCIL_ATTACHMENT`. Intent: WebGL 1 has no other way to ask for both on a framebuffer.
- [x] C5. Cube maps: `GL_TEXTURE_CUBE_MAP` and its six upload targets, `samplerCube`, `textureCube()`. Intent: sky boxes and reflections.
- [x] C6. `glCopyTexImage2D` and `glCopyTexSubImage2D`. Direct copies support post-processing without an intermediate readback buffer.
- [x] C7. `glDrawArraysInstanced`, `glDrawElementsInstanced`, `glVertexAttribDivisor` (ANGLE_instanced_arrays) and vertex array objects. Intent: libraries work without them, only slower.
- [x] C8. Software four-sample masks on the default target via `glSampleCoverage` (with `GL_SAMPLE_COVERAGE`, `GL_SAMPLE_ALPHA_TO_COVERAGE`). Intent: complete WebGL 1; only the driver can do it, and few pages ask.
- [x] C9. State queries: `glGetBooleanv`, `glGetBufferParameteriv`, `glGetFramebufferAttachmentParameteriv`, `glGetRenderbufferParameteriv`,
  `glGetTexParameteriv`, `glGetTexParameterfv`, `glGetUniformfv`, `glGetUniformiv`, `glGetVertexAttribfv`, `glGetVertexAttribiv`,
  `glGetVertexAttribPointerv`, `glGetAttachedShaders`, `glGetShaderSource`. Intent: the frontend holds this state already; a second copy in the binding
  would drift from it.
- [x] C10. `glIsBuffer`, `glIsFramebuffer`, `glIsProgram`, `glIsRenderbuffer`, `glIsShader`, `glIsTexture`. Intent: as C9, the frontend knows its live names.
- [x] C11. Small ones, low priority (the binding can stand in with a line each):
  - `glVertexAttrib1f`, `2f`, `3f`, `1fv`, `2fv`, `3fv`, `4fv`. Intent: thin wrappers of `glVertexAttrib4f`, with 0, 0, 1 for what is missing.
  - `glTexParameterf`, `glHint`. Intent: checked arguments and the right error; `glHint` may do nothing else.
  - `glCompressedTexImage2D`, `glCompressedTexSubImage2D`. Intent: `GL_INVALID_ENUM` and no formats in `GL_COMPRESSED_TEXTURE_FORMATS`; no decoder is wanted.

Third orders, found 2026-12-28 while binding `getContext("webgl")` to the C API (`lib/web/gl.c`). C12 is a fault, the others are limits that pages meet.

- [x] C12. **Fault: targets whose width is no multiple of 8 pixels.** `cz_gl_create(150, 110)` and native draws on the device: the cube is missing and the heap is damaged
  (data abort in `sg_free_binary` at `cz_gl_destroy`). 152x110 is fine. Presumably the tile store writes rows of whole 16 bytes, beyond the end of the output and depth planes.
  Hardware guard test: 150×110 and 152×110 wrote the same extent, 33,440 bytes of RGB565 and 66,880 bytes of Z/S or RGBA8. CPU coverage on unaligned targets passed repeated cube lifecycles. Keeping the browser aligned to eight pixels preserves native acceleration.
- [x] C13. `cz_gl_resize(ctx, w, h)`, keeping objects and state. Intent: pages set `canvas.width` on every resize of the window; the binding can only stretch the old picture.
- [x] C14. `cz_gl_create_rgba` and `cz_gl_output_rgba` select a default target with alpha (RGBA8, premultiplied) on the native path. Intent: WebGL canvases are transparent by default and lie over the page.
- [x] C15. Retain colour across native draws without depth testing and support face culling. Depth reload still falls back. Intent: a scene with two objects, or `CULL_FACE` as three.js sets it, falls back to one pass per triangle.
- [x] C16. Shader sources up to 64 KiB with existing token and IR limits. Intent: three.js writes 10-60 KB of source, mostly unused by the program.
- [x] C17. Programmable default targets up to 512×512. Intent: `gl_FragCoord` in the pixels of the canvas, and pages scrolled past a large canvas.

Fourth orders, found 2026-12-29 when the browser binding used C1-C17 and opened six samples of webglfundamentals.org on the device (canvases of 320x300,
one context each). All six pages draw one to six objects a frame with `CULL_FACE` and `DEPTH_TEST`; five run without an error, at 200-700 ms a frame, because
each leaves the native path. Ordered by how many pages need them.

- [x] C18. Native draws with a texture set above 256 KiB. Intent: one 320x240 RGBA picture is 300 KiB already and sends the whole draw to the CPU (229 ms a frame for 32 triangles).
- [x] C19. Depth reload on native draws. Intent: the second object of a frame with a depth test falls to one pass per triangle; almost every 3D page has more than one object.
- [x] C20. Native draws into texture framebuffers. Intent: shadow maps, render to texture (552 ms a frame for two passes of three cubes) and all post-processing.
- [x] C21. Mipmaps, and unequal minification and magnification filters, on the native path. Intent: `LINEAR_MIPMAP_LINEAR` with `LINEAR` is what three.js sets when a page says nothing.
- [x] C22. More than 8 MiB of payload, for example up to 64 MiB as `cz_gl_set_limits` allows. Intent: a cube map of six 512x512 faces with `glGenerateMipmap` needs 8 MiB alone;
  the last level fails with `GL_OUT_OF_MEMORY` and the cube is black. The device has 380 MiB free.
- [x] C23. `attribute mat2`, `mat3` and `mat4`, which take one location for each column. Intent: `instanceMatrix` of three.js and every sample of instancing; the shader is refused today
  ("an attribute or varying must be float or vec2..4").
- [x] C24. Cube maps on the native path. Intent: skyboxes and reflections (195 ms a frame for one cube, 711 ms with a skybox behind it).
- [x] C25. Native blending and part viewports. Intent: transparent objects, and pages that draw several views on one canvas.
- [x] C27. Shaders with more than 64 floats of uniforms (`SL_MAX_UNIFORMS`); WebGL 1 promises 128 vectors for a vertex shader and 16 for a fragment shader, 512 and 64 floats.
  Intent: every lit material of three.js is above it (cubictime.ru, r72: "more than 64 floats of uniforms", nothing is drawn).
- [x] C28. `uniform sampler2D name[N]`, indexed by constants and loop counters, with `glUniform1iv`. Intent: the sprite batch of Pixi.js 4 and later is such a shader and is
  compiled first, so no page with Pixi.js starts ("no arrays of samplers", fannymyard-design.com).
- [x] C29. `OES_standard_derivatives` (`dFdx`, `dFdy`, `fwidth`), then `OES_texture_float` and `OES_texture_half_float`. Intent: three.js asks for all of them at its start;
  flat shading, normal maps and anti-aliased lines need the first, particle simulations the others.
- [x] C26. WebGL 2 (listed GL-side features): GLSL ES 3.00 (`in`, `out`, `layout(location)`, `texture()`, `uint`, uniform blocks), `glTexStorage2D`, `glDrawBuffers`, samplers, 3D textures, transform feedback.
  Intent: three.js since r163 needs `getContext("webgl2")` and draws nothing without it. The check covers the named API families only.

GL-side status for the fourth orders (2026-12-29). The timings above
describe the original browser report. The checks refer to the C API and
offscreen probes, with the [profile limits](modules/webgl.md) below.

- For kernel route checks, run `webgltest native`, `wide`, `zs` and `es`. Compare automatic scalar draw counts separately from forced references. These probes do not establish full browser coverage.
- C18–C25. Run `webgltest texnative`, `passes`, `budget` and `es`.
  Native source-over supports straight and premultiplied inputs with an
  unconditional fragment output. Use aligned RGBA texture targets. Explicitly
  request a larger kernel context budget before loading a 512-pixel cube.
- C26. Run `webgltest es`, `storage`, `uint`, `mrt` and `formats`. These cover
  std140 reflection, feedback pause/resume, unsigned arithmetic, four colour
  attachments and filtered volume and array textures. The browser bridge is
  a separate patch. Full WebGL 2 conformance and three.js remain unverified.
- C27–C29. Run `webgltest uniforms`, `samplers`, `derivatives` and `float`.
  Run `webgltest native` for QPU coverage of draw-uniform indexing,
  derivatives, lossless nearest float sampling, integer operations,
  variable division, HDR, per-vertex array selection and uniform volume/array slices. Use
  `webgltest mrt` to compare four colour passes with software.
  See the module profile for scalar fallbacks.
  Sampler arrays support constant and unrolled-loop indexing.

Fifth orders, found 2026-12-29 after the browser took over C18-C29 and `docs/requests/c26-browser.patch` (QEMU; `getContext("webgl2")` now answers). Six samples of
webglfundamentals.org and cubictime.ru (three.js r72) draw. The current three.js starts and stops at C30: its first program does not compile. The others are from a page that tries
each GLSL function and format once, so they are what the next program will miss. Ordered by how many pages need them.

- [x] C30. `lessThan`, `lessThanEqual`, `greaterThan`, `greaterThanEqual`, `equal`, `notEqual`, `bvec2/3/4`, `any`, `all`, `not`, and `mix` with a `bvec`; most of them are in GLSL ES 1.00 too.
  Intent: the sRGB output of three.js is `mix(a, b, vec3(lessThanEqual(...)))`, at the end of every material: no page with a current three.js draws anything without it (threejs.org/examples, `webgl_geometry_cube`).
- [x] C31. `SRGB8_ALPHA8` and `SRGB8` in `glTexImage2D` and `glTexStorage2D`, decoded when sampled. Intent: every colour texture of a current three.js; today the texture stays empty.
- [x] C32. Structures as uniforms and arrays of them (`uniform L lights[2]`, set by `lights[1].color`), also inside uniform blocks. Intent: all lights of three.js ("unsupported GLSL uniform type").
- [ ] C33. `gl_FrontFacing`, then `flat` varyings and `gl_FragDepth`. Intent: normals of every lit or double-sided material of three.js use the first.
- [ ] C34. `inverse`, `determinant`, `outerProduct`, `matrixCompMult`, matrices that are not square with `glUniformMatrix2x3fv` and its five relatives. Intent: normal matrices, skinning and instancing helpers.
- [ ] C35. Rendering into `RGBA16F` (then `R11F_G11F_B10F`, `RGBA32F`), for `EXT_color_buffer_float` and `EXT_color_buffer_half_float`. Intent: bloom and every other post-processing chain; casadisolare.com asks for it.
- [ ] C36. Depth textures (`DEPTH_COMPONENT16/24/32F`, `DEPTH24_STENCIL8`) as attachments and samplers, with `sampler2DShadow` and `samplerCubeShadow`. Intent: shadows of a current three.js, depth of field.
- [ ] C37. `glClearBufferfv/iv/uiv/fi`, `glVertexAttribIPointer` and `glVertexAttribI4*`, `glFramebufferTextureLayer`, `glCopyBufferSubData`, `glCopyTexSubImage3D`, `glRenderbufferStorageMultisample`
  (`GL_MAX_SAMPLES` is reported as 0 until then), `glGetFragDataLocation`, `glGetInternalformativ`, queries (`GL_ANY_SAMPLES_PASSED`). Intent: a script that calls one of them stops with a TypeError; the browser does not imitate them.
- [ ] C38. Integer textures (`RGBA8UI`, `R32UI`, `RGBA32UI`, ...) with `usampler2D` and `isampler2D`, and `RGB10_A2`. Intent: batched and skinned meshes of three.js, data textures.
- [ ] C39. The rest of GLSL ES 3.00: `switch`, `textureGrad`, `textureOffset`, `textureProj`, `texture` with a bias, `isnan`, `isinf`, `modf`, `roundEven`, `asinh`, `acosh`, `atanh`,
  `floatBitsToInt` and its relatives, `packHalf2x16` and its relatives. Intent: rare each, but one of them refuses a whole program.
- [x] C40. Native draws whose vertex shader uses three `mat4` uniforms (found on the device, build 2e9e1069ea588ef9; as urgent as C30). A cube of 12 triangles, 320x300, cube map of 64x64:
  `gl_Position = A * B * p` takes 6.8 ms a frame, `A * B * C * p` 609 ms, on the CPU; `A * B * p` with `mat3(C) * n` in a varying is native too. Cube maps are not the reason: 512x512 with mipmaps and
  `reflect` takes 7.5 ms with a simple vertex shader. Intent: `projection * view * world * position` is how most hand-written pages do it (the environment map and skybox samples: 290-340 ms a frame).
- [x] C41. Many small draws in a frame. cubictime.ru (three.js r72) makes about 430 draws of one or two triangles a frame and takes 3 s for it, 7 ms a draw, whatever path they take.
  Intent: pages that do not merge their objects. Say which of the conditions they miss, or let consecutive draws with the same program and target share one submission.
- [ ] C42. A varying that the fragment shader declares and never reads, with no output of that name in the vertex shader (found in QEMU with 444c169). `in vec2 a;` alone, or read only in a function that
  nobody calls or behind `if (false)`, fails with "fragment varying has no vertex output"; GLSL ES asks for the output only if the input is used. Intent: after C30 this is where the
  current three.js stops (threejs.org/examples, `webgl_geometry_cube`, MeshBasicMaterial): it comes before C33, which then stops MeshLambertMaterial with "gl_FrontFacing is not declared".
- [x] C43. Batches (C41) that outlive `glBindBuffer` + `glVertexAttribPointer`, so that draws of different objects share one submission. cubictime.ru (three.js r72), 512x255, on the device:
  640 draws, 330 `glBindBuffer`, 96 `glVertexAttribPointer`, 1 clear a frame. Traced 2026-12-30: `glBindBuffer` ended a batch 108 times a frame, 76 of them with the buffer that was bound already.
  `lib/web` now drops those (V3D busy 75 -> 24 ms a frame). What is left for this order: 32 real changes of the buffer a frame, all of the same layout, 22 ms of the V3D. The scripts are the
  longer part now, so less urgent than first written. Cheap by itself: `glBindBuffer(GL_ARRAY_BUFFER)` of what is bound need not submit, and neither need the call as such, as it changes no pointer. Intent: pages with one buffer for each object, as three.js makes them; a shader record of its own for each range would do. Next to it: render only the tiles that the binner
  has something in, when a pass has to keep the rest.
- [x] C44. `GL_MULTISAMPLE` at speed on an RGB565 surface larger than the panel, with the batches of C41/C43, for `antialias: true` of WebGL (the default of a context; three.js asks for it often).
  Traced 2026-12-30 on the device with cubictime.ru at 512x255: enabled once after `cz_gl_create`, the picture is right (the gaps of 0.18 pixels between its boxes become faint lines; with one sample they are
  scattered dark dots, which an exact renderer shows at the same places), but a frame takes 7700 ms of GL instead of 17.7. `gl_native.inc` keeps the samples apart (`retained`) for every surface above 320x170 and
  `gl_c43.inc` leaves out `msaa4`, so each of about 640 draws goes alone, once for each sample. What is asked: one clear, compatible opaque draws with depth and one resolve in a single 4x pass when the frame fits
  one submission; falling back to one sample, or an error the caller can see, where it does not. Then `lib/web` sets it from the context's attributes. RGBA8 surfaces (`alpha: true`) second.
  The hardware path is there (`msaa4`, 32-pixel tiles, resolved as they are stored): `v3d.c` refuses it for a frame wider than 320 or higher than 170, and GL then does the four samples itself.

C44 verified on hardware. RGB565 and RGBA8 opaque batches on the default
surface can resolve once up to 512x512. The 512x255 clock with preservation
disabled took 12.555 ms at 1x and 12.822 ms at 4x (44 pairs, one submission).
The site itself requests preservation and currently receives 1x. See HW_BRINGUP
for the separate retained-sample baseline and performance counters.

C43 driver verification on the GL branch with the same browser before and after:
`webgltest matrix` small-vbo (430 draws across 86 groups) went from 86 submissions to one.
cubictime.ru at 320x147 went from 109 submissions to three for 654 draws. This run
uses the GL branch's original Web binding code. The separate idea of skipping empty
tiles remains open.

C40/C41 driver verification: see `webgltest matrix`. Both alternating
colours and per-object transforms plus colour now take one submission
for 430 compatible draws. On cubictime.ru the average GL time fell from
211.1 to 50.8 ms per frame. Canvas updates still averaged 2.34 fps.
See HW_BRINGUP for measurement boundaries and remaining costs.

### Original requests and acceptance checks

Written 2026-12-28 for `lib/web` (branch `claude/angry-herschel-82c6b7`). Two customers: **A**, the page
itself (a kernel C caller; today the CPU paints all of it, again for every scroll step), and **B**, the page's
`<canvas>` (2D: drawn on the CPU since 2026-12-28, every pixel of it in `lib/web/blood/surface.blood`, whose inside is to be
exchanged for B1-B10 when they exist; WebGL 1: `getContext()` answers null). A comes first. Whether the V3D beats the CPU
on a page full of text has not been measured, so A1-A4 are worth one small experiment before the rest.

The Web app gets no V3D, QPU or DMA code of its own: it uses this API or keeps painting on the CPU.
Where main has a path already (the hints below), extend that one, so that there is one of each.

Most names exist here already. For those the order is about the path, the limits or the lifetime.

```c
/* ---- A. The page ---------------------------------------------------------------------------------------- */

/* A1. Textured, blended, scissored quads without the CPU resolve.
 * Intent: a page is some hundred such quads (glyphs, boxes, pictures). The hybrid path makes a coverage pass
 * per triangle and resolves on the CPU, which cannot be faster than painting on the CPU at once.
 * Hint: main has this path already: cz_v3d_gl_fx_t (texture, blend, clip rectangle, colour mask) in cz/v3d.h
 * and cz/v3d_tex.h. This branch does not contain them; a merge may be most of the work. */
glDrawElements(GL_TRIANGLES, n, GL_UNSIGNED_SHORT, 0);   /* one texture, one blend state: one hardware batch */

/* A2. Premultiplied alpha as a hardware blend state.
 * Intent: the renderer's pictures and layers are premultiplied; un-multiplying costs the CPU and loses bits. */
glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

/* A3. Upload a rectangle out of a larger picture, and one-byte textures.
 * Intent: only the changed part of a tile or glyph atlas is sent, without a copy to pack its rows. An A8
 * atlas is a quarter of the memory; the vertex colour gives the text its colour. */
glPixelStorei(GL_UNPACK_ROW_LENGTH, pixels);             /* also GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SKIP_ROWS */
glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, w, h, 0, GL_ALPHA, GL_UNSIGNED_BYTE, px);
glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_ALPHA, GL_UNSIGNED_BYTE, px);

/* A4. Several contexts, switched between frames, and a clear answer when the V3D is taken.
 * Intent: ZClaw, a sketch and a page must not see each other's state. "Busy" lets the page paint on the CPU. */
int cz_gl_begin_frame_wait(cz_gl_ctx_t *ctx, int timeout_ms);        /* 0, -CZ_EBUSY, -CZ_EIO */

/* A5. Submit and go on; wait asleep.
 * Intent: the page's scripts and layout run on while the V3D draws. No polling: the completion wakes a thread. */
cz_gl_fence_t cz_gl_submit(cz_gl_ctx_t *ctx);            /* what glFenceSync() would give */
int cz_gl_fence_wait(cz_gl_fence_t f, int timeout_ms);

/* A6. Scrolling by moving what is there.
 * Intent: a scroll step draws one screen from cached tiles and paints only the strip that came into view.
 * 320 x 1024 textures, 8 to 16 of them alive, are enough; no texture may be read while it is written. */

/* ---- B. <canvas> and WebGL 1 ----------------------------------------------------------------------------- */

/* B1. Everything a context owns, released in one call, and a limit on it.
 * Intent: a page that is left, or stopped in the middle, cannot clean up. It must not eat the heap either. */
void cz_gl_set_limits(cz_gl_ctx_t *ctx, size_t bytes, u32 objects);  /* above: GL_OUT_OF_MEMORY */
void cz_gl_destroy(cz_gl_ctx_t *ctx);                    /* also textures, buffers, programs, jobs under way */

/* B2. Calls from strangers.
 * Intent: a site chooses every argument and every shader, and this runs in the kernel. Offsets, index ranges,
 * sizes (overflow too) and shader length must end in glGetError(), never in a fault. No client pointers are
 * needed: WebGL has buffers only. Uninitialised texture and buffer memory must read as zero. */
/* A shader that hangs the V3D costs its own context only: reset, then report it here (webglcontextlost). */
int cz_gl_context_lost(cz_gl_ctx_t *ctx);

/* B3. A target with alpha.
 * Intent: a canvas lies over the page and is transparent at first, and 2D's globalAlpha and layers need the
 * alpha drawn so far. An RGB565 target, whose alpha reads as one, cannot do either. */
glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA4, w, h);  /* or GL_RGBA8; as a texture attachment too */
/* Larger than the screen: a canvas is 300 x 150 by default, but pages ask for 512 x 512 and scale it. */
glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &n);             /* 512 or more */

/* B4. Real GLSL ES 1.00.
 * Exercise both stages through lib/tgl. Compare eligible linked QPU programs with the reference evaluator. */
glCompileShader(shader);                                 /* for, if, functions, discard, varyings, precision */
/* Intent: compiling must not stop the page; the caller asks again later. */
glGetShaderiv(shader, GL_COMPLETION_STATUS_KHR, &ready);

/* B5. The calls WebGL libraries make before the first triangle.
 * Intent: without them three.js, PixiJS and the like give up at start-up, whatever the driver could draw. */
glGetActiveUniform(program, i, size, &len, &count, &type, name);
glGetActiveAttrib(program, i, size, &len, &count, &type, name);
glGetShaderPrecisionFormat(shadertype, precisiontype, range, precision);
glDetachShader(program, shader);
glValidateProgram(program);
glUniform1fv(loc, n, v); glUniform2fv(loc, n, v); glUniform3f(loc, x, y, z); glUniform3fv(loc, n, v);
glUniform4f(loc, x, y, z, w); glUniform1iv(loc, n, v); glUniformMatrix3fv(loc, n, 0, m);
glVertexAttrib4f(index, x, y, z, w);                     /* the value of an attribute without an array */
glBlendFuncSeparate(srgb, drgb, sa, da); glBlendEquationSeparate(rgb, a); glBlendColor(r, g, b, a);
glStencilFuncSeparate(face, func, ref, mask); glStencilOpSeparate(face, sf, zf, zp); glStencilMaskSeparate(face, mask);

/* B6. Two or more textures in one draw.
 * Intent: a picture and its mask, or lightmaps. webgltest materials exercises eight independent bindings. */

/* B7. Higher object limits, per context.
 * Intent: a small three.js scene has 20-60 buffers and 10-30 programs. 32, 8 and 16 textures end early.
 * 128 buffers, 32 programs, 64 textures would do; memory is what B1 limits. */

/* B8. Stencil in hardware.
 * Intent: canvas 2D's clip() and fill() of any path: count the windings in the stencil, then draw one quad.
 * It decides whether a chart or an icon drawn on a canvas is cheap. */
glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);

/* B9. Smooth edges.
 * Intent: 2D shapes on a 320 x 170 screen look broken without it. Four samples in the tile are enough. */
glGetIntegerv(GL_SAMPLES, &n);                           /* 4 */

/* B10. Read back without a stop of everything.
 * Intent: getImageData() and toDataURL(). Rare, so a slow glReadPixels() is fine if it sleeps while it waits. */
```

Not needed for the Web app: display lists, fixed-function lighting, fog, line stipple, compute (SSBO).

First check for A: 400 glyph quads of 8 x 12 pixels from one A8 atlas over a 320 x 146 background tile, against the
CPU's time for the same picture, upload and LCD transfer reported apart. First check for B: a page with one
textured, turning cube in plain WebGL, opened and left 50 times; the free heap must be the same afterwards.

## Compute experiments

The [ES 3.1](https://registry.khronos.org/OpenGL/specs/es/3.1/es_spec_3.1.pdf)
experiment is separate from the graphics profiles.

- [x] Bind indexed SSBOs with `glBindBufferBase` and `GL_SHADER_STORAGE_BUFFER`.
- [x] Dispatch bounded 1D kernels with `glDispatchCompute` (FP32 arithmetic,
  min/max, scaled addition and unsigned bitwise operations).
- [x] Handle `glMemoryBarrier` for the supported synchronous path.
- [x] Read results with `glGetBufferSubData`.

The [two-slot scheduler](modules/webgl.md)
runs behind dispatch. Hardware timing of pipelined output checks is pending.

Related work: [experiment plan](V3D_LAB_PLAN.md), [V3D Lab](modules/v3d-lab.md),
[QPU Lab](modules/qpu-lab.md) and [profiling](modules/v3d-profiler.md).

### Composition and frame overhead

- [x] DrawArrays and DrawElements feed conservative colour-key bounds on tracked RGB565 outputs. Unknown transforms can use full coverage.
- [x] glBlitFramebuffer with separate READ and DRAW bindings for single-sample colour copies. Depth, stencil, MSAA and same-image copies remain open.
- [x] Coalesce full glClear calls and defer default RGB565 colour independently of depth and stencil.
- [x] glInvalidateFramebuffer can elide dead queued draws and avoid retained colour loads on the default target. User FBO discard remains a hint.

### Streaming, synchronization and clip windows

- [x] glMapBufferRange streaming hints, glFlushMappedBufferRange and mapping queries.
- [x] glFenceSync, glClientWaitSync, glWaitSync, glGetSynciv, glIsSync and glDeleteSync for programmable contexts.
- [x] glScissor on eligible linked V3D draws, skipping unrelated tiles on retained colour passes.

### Pixel-space rendering exercise

- [x] Route immediate and indexed GL_TRIANGLES under a pixel-space orthographic projection
  through the linked pipeline for compatible layers, including ELF clients.
  Keep batching, subpixel conversion and retained submissions inside GL.
  Creation and color-key presentation are platform surface glue in cz/gl.h.
  They do not extend the WebGL interface.
