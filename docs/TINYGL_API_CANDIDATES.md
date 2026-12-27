# TinyGL OpenGL API candidates

**Working notes for driver experiments.** Add, split, reorder or delete rows
as the driver changes. A row is a hypothesis about usefulness. It conveys
no support guarantee, delivery commitment or conformance claim.

For available C declarations see [gl.h](../include/cz/gl.h). Check actual
behaviour in [gl_frontend.c](../gui/tinygl/gl_frontend.c), the
[V3D driver](../drivers/vc/v3d.c) and [tests](../tests/host/v3d/).
Keep this file out of capability discovery, code generation and agent
prompts that describe what the device can run.

## How to use this list

Prefer a small set of calls that lets an agent finish a familiar program
without knowing the board. Pick one workload, test the relevant driver
path, then revise the row. Record a useful finding beside the experiment.
Drop a candidate if another standard call covers the use case or if its
cost outweighs the benefit. Once implemented, move support details to the
header, module guide and tests, then remove the row. No historical ledger
or synchronized status table is needed.

Use desktop OpenGL 1.x conventions for the existing immediate-mode path.
Keep [OpenGL ES 2.0](https://registry.khronos.org/OpenGL/specs/es/2.0/es_full_spec_2.0.pdf)
and GLSL ES 1.00 examples separate. Shared names below refer to the
behaviour of the selected profile. Preserve standard arguments, tokens,
state lifetime and error behaviour. Keep DMA, QPU instructions, built-in
shader IDs and hardware counters behind the driver.

## Revisit existing behaviour first

These names already occur in the frontend. Check these cases when working
on the corresponding driver path.

| Existing calls | Why revisit | Smallest revealing test |
|---|---|---|
| glBegin, glEnd, glEnable, glDisable | The frontend holds one primitive mode and one final depth/cull state for the whole stream. | Draw two independent strips and a triangle with different state. Look for connectors and state leaking backwards. |
| glClear, glClearColor | The mask is ignored and a frame with no vertices skips submission. | Clear colour alone, depth alone and both. Include a clear-only frame and a clear between draws. |
| glVertex3f, glFrustum | Dropping an individual vertex with nonpositive W can change later primitive grouping. | Move one triangle across the near plane. An unrelated triangle must stay intact. |
| glViewport, glOrtho | GL window coordinates and the LCD have different origins. | Label four corners and use an offset viewport. Compare to readback once available. |
| glNormal3f, glLightfv | Nonuniform scaling needs the correct normal transform. | Compare an oblique face before and after scaling with a directional light. |

## First candidates to try

The order is provisional. Each row can be taken independently when its
driver prerequisites are ready.

| Use case | Candidate calls or tokens | Driver experiment or reason to defer |
|---|---|---|
| Let generated code diagnose mistakes | glGetError, glGetString, glGetIntegerv, glGetFloatv, glIsEnabled | Try an invalid enum, matrix stack underflow and a legal draw. Report only real limits. Avoid advertising an unimplemented GL version. |
| Draw 2D overlays and imported transforms in immediate mode | glVertex3fv, glColor3fv, glLoadMatrixf, glMultMatrixf | Compare a column-major transform against the existing translate/rotate sequence. |
| Control occlusion and face orientation | glDepthFunc, glDepthMask, glDepthRange, glClearDepth, glFrontFace, glCullFace, glPolygonOffset | Use depth, zfight, winding and reject. Check a depth-tested overlay with writes disabled. ES uses glDepthRangef and glClearDepthf. |
| Clip UI and preserve channels | glScissor, GL_SCISSOR_TEST, glColorMask | Test a clipped clear crossing a tile boundary. Preserve pixels outside the box and masked channels. |
| Draw textured sprites and cubes | glGenTextures, glBindTexture, glDeleteTextures, glTexImage2D, glTexParameteri, glPixelStorei | Upload an asymmetric 2×2 image and an odd-width RGB image. Check unpack alignment, filtering, wrap and resource reuse. TMU word reads alone do not demonstrate texture sampling. |
| Feed fixed-function texture coordinates | glTexCoord2f, glTexCoord2fv, glTexEnvi, GL_TEXTURE_2D | Compare replacement and modulation on a receding quad. Verify perspective correction and a texture switch within one frame. |
| Composite translucent layers | glColor4f, glColor4ub, GL_BLEND, glBlendFunc, glBlendEquation | Carry alpha through the pipeline. Compare source-over and additive particles in both draw orders on RGB565. Keep glColor4f and glColor4ub on the desktop path. |
| Reuse geometry | glDrawArrays, glDrawElements, GL_UNSIGNED_SHORT | Compare listquad, strip and fan, then an indexed cloth grid. Validate offsets, counts, index bounds and repeated draws. |
| Supply desktop client arrays | glEnableClientState, glDisableClientState, glVertexPointer, glColorPointer, glNormalPointer, glTexCoordPointer | Start with interleaved positions and colours. Check stride, array lifetime and changes after submission. |
| Verify the result from generated code | glReadPixels, GL_PACK_ALIGNMENT | Read a small odd-width rectangle. Check origin, row padding, format conversion and completion. |

## Reconsider as the backend grows

| Workload or dependency | Candidate calls or tokens | Evidence worth collecting |
|---|---|---|
| Frequent texture updates | glTexSubImage2D, glActiveTexture, glGenerateMipmap (ES 2.0) | Change one atlas region without disturbing neighbours. Add units or mip levels only after sampler and memory tests. |
| Persistent mesh storage | glGenBuffers, glBindBuffer, glBufferData, glBufferSubData, glDeleteBuffers | Compare CPU staging with repeated draws from an existing buffer. Exercise reallocation and deletion while bound. |
| Lines, points and simple plots | GL_LINES, GL_LINE_STRIP, GL_POINTS, glLineWidth, glPointSize (desktop) | Compare clipping, endpoints and supported widths. Check whether ordinary triangle geometry is sufficient for the intended demos. |
| Fixed-function shading | glShadeModel, glMaterialfv, glColorMaterial, glFogf, glFogfv, GL_NORMALIZE | Try flat faces, fogged terrain and lit meshes. Remove variants that duplicate a cheaper programmable path without helping existing apps. |
| Masks and shadows | GL_STENCIL_TEST, glStencilFunc, glStencilOp, glStencilMask, glClearStencil | Demonstrate a masked portal with independent depth and stencil clears before relying on stencil storage. |
| Offscreen passes (ES 2.0) | glGenFramebuffers, glBindFramebuffer, glFramebufferTexture2D, glCheckFramebufferStatus, glDeleteFramebuffers | Render to a texture, then sample it in a second pass. Verify incomplete attachments, orientation and cache visibility. |
| Offscreen depth (ES 2.0) | glGenRenderbuffers, glBindRenderbuffer, glRenderbufferStorage, glFramebufferRenderbuffer, glDeleteRenderbuffers | Confirm size matching, allocation limits and cleanup across repeated resize cycles. |
| Antialiasing and synchronization | glGetIntegerv with GL_SAMPLES and GL_SAMPLE_BUFFERS, glFlush, glFinish | Query the actual target. Compare coverage and tile storage. Revisit synchronization when submission becomes asynchronous. |

## Programmable graphics as a separate ES 2.0 subset

A useful first program is a full-screen animated effect with one time
uniform. The lab's preassembled effects provide image references. They do
not establish GLSL compilation support.

| Capability | Candidate calls | First check |
|---|---|---|
| Compile and diagnose GLSL ES | glCreateShader, glShaderSource, glCompileShader, glGetShaderiv, glGetShaderInfoLog, glDeleteShader | Accept a minimal shader and reject an unsupported expression with a useful log. |
| Link and switch programs | glCreateProgram, glAttachShader, glLinkProgram, glGetProgramiv, glGetProgramInfoLog, glUseProgram, glDeleteProgram | Reject mismatched varyings. Alternate two linked programs in one frame. |
| Supply vertex attributes | glGetAttribLocation, glBindAttribLocation, glVertexAttribPointer, glEnableVertexAttribArray, glDisableVertexAttribArray | Draw interleaved position and UV data through glDrawArrays and glDrawElements. |
| Animate and sample textures | glGetUniformLocation, glUniform1f, glUniform1i, glUniform2f, glUniform4fv, glUniformMatrix4fv | Check per-program state, inactive locations, a sampler and a changing matrix. |

## Parked compute ideas

Revisit [ES 3.1](https://registry.khronos.org/OpenGL/specs/es/3.1/es_spec_3.1.pdf)
compute vocabulary only if the on-device runner can validate shader input,
buffer access and synchronization. Start with glBindBufferBase,
GL_SHADER_STORAGE_BUFFER, glDispatchCompute and glMemoryBarrier. A vector
addition followed by a verified readback would exercise the whole chain.
The current fixed QPU jobs serve as references. Keep this experiment
separate from both graphics profiles.

Related work: [experiment plan](V3D_LAB_PLAN.md), [V3D Lab](modules/v3d-lab.md),
[QPU Lab](modules/qpu-lab.md) and [profiling](modules/v3d-profiler.md).
