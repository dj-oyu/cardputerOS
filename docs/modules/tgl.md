# tgl: TinyGL sketches, built and run on the device

`lib/tgl` (`include/cz/tgl.h`) compiles one C file and runs it against TinyGL and the V3D, all on the
device. zcode uses it for F5 / Ctrl+Enter, the shell has `tgl`, and scripts have `tglRun()`. For the
keys and the metrics, see [USAGE](../USAGE.md#tinygl-sketches).

```c
void setup(void) { glEnable(GL_DEPTH_TEST); }       /* optional, once; init() is the same */
void draw(float t) { ... }                          /* every frame, t in seconds; display() too */
```

or an ordinary GLUT program, with `main()`, `glutDisplayFunc()` and `glutMainLoop()`.

`examples/tinygl` has `cube.c`, `waves.c`, `torus.c`, `shader.c` (a fragment shader of its own), `ink.c` (shaders
that read what the one before drew), `moon.c` (a moon and its picture on water, from eleven numbers) and `v3dbench.c`. The last one is the V3D benchmark
(`apps/v3dbench`) in the VM: its scene functions are copied unchanged, and a short prelude supplies the kernel's
types and calls. Left/Right change the scene, Up/Down zoom, and `#define SCENE` picks the first one for `tgl run`.
Scene 7 is its `stress`. After a change to the app's scenes, copy them over: the host suite compares the two files.

## Language

C in one file: all integer types, `float`, `bool`, pointers, arrays, structs, unions, function pointers, `typedef`,
`enum`, compound literals and designated initialisers, all operators and statements, `#define` with and without
arguments, `#if` and `#ifdef`. `double` is `float` and `long long` is 32 bits. `#include` lines are ignored: the functions of
`math.h`, `stdlib.h`, `string.h`, `stdio.h` (`printf`, `sprintf`) and `time.h` that need no files are there.
There are no bit fields and no variable-length arrays.

`tgl api` prints every function and constant: `gl*`, `glu*`, `glut*`, the C library, and
`tglTime tglDelta tglFrame tglWidth tglHeight tglKey tglFps tglShader tglFragmentShader tglCompileAsync tglShaderReady tglTarget tglTexture tglPass tglTargetPixel`. C++'s raw strings, `R"(...)"`, are accepted for shader texts.

## OpenGL 1.x

The aim: a program written for a PC with OpenGL 1.x, GLU and GLUT runs unchanged. There are

* `glBegin` with all ten primitives, vertex arrays, display lists, the attribute and matrix stacks (32 deep), `glGet*`;
* eight lights (directional, positional, spot), materials, `GL_COLOR_MATERIAL`, two sides, flat and smooth shading;
* blending with all factors and equations, alpha test, depth functions and masks, colour mask, scissor, polygon offset
  and modes, line width and stipple, point size, fog;
* 2D textures up to 1024 x 1024 with mipmaps, wrapping, all environment modes and generated coordinates;
* GLU's camera functions, quadrics, `gluProject` and `gluBuild2DMipmaps`;
* GLUT's callbacks, timers, keys, solid and wire shapes with the teapot, bitmap and stroke text.

What is missing ends the build with a line and what to use instead (`tgl_hint()`): everything of OpenGL 2 and later (for
shaders see [Shaders](#shaders)), buffer objects, the stencil and accumulation buffers, `glReadPixels`, `glDrawPixels`, `glBitmap`, selection,
evaluators, NURBS, clip planes, 1D and 3D textures, several textures at a time.

What differs from a PC:

* Normals always get length 1, as with `GL_NORMALIZE`. Line, point and polygon smoothing have hard edges
  (a smooth point is round).
* Without `glutReshapeFunc()` the window has the size the program asked for (300 x 300 by default), scaled to fit the middle
  of the screen. With it the window is 320 x 170.
* All text is one of two bitmap fonts; stroke text has the shapes of the small one.
* GLUT's timers and `GLUT_ELAPSED_TIME` follow the sketch's time, which stops in a pause.

**Cost.** Triangles and quads that are unlit, or lit by a directional `GL_LIGHT0` alone without specular or
emission, go to the vertex shaders of the V3D as they are. Everything else (more lights, positional and spot lights,
specular, flat shading, textures, blending, fog, polygon modes) is lit on the CPU for every vertex, and lines and points
become quads there. The pixels are always the V3D's. A frame holds at most 2048 draws; consecutive primitives with the
same state share one.

`gl1.c` keeps the state of OpenGL and corrects TinyGL's own front end for sketches only, so that existing C code such as
`v3dbench` keeps its picture: there `glRotatef` turns the other way, `GL_POSITION` is the direction the light travels,
`glViewport` counts y from the top, and `glColor` always colours lit faces.

What TinyGL draws itself costs the CPU little: between `glBegin` and `glEnd` the normal and the colour are written once,
where TinyGL reads them (`now`, while `quick`), and a matrix call (`moved`) leaves the rest of the state as it was
(`known`). Any other state call has `prepare()` work everything out again at the next `glBegin`.

## How it works

| File | Part |
|---|---|
| `compile.c` | one pass from source to stack code, an intermediate form |
| `lower.c` | stack code to register code |
| `jit.c` | register code to AArch64 machine code, which is what runs |
| `vm.c` | the interpreter: `tgl run --vm`, and where there is no memory for machine code |
| `api.c`, `natives.h`, `glconst.h` | the lists of functions and constants, and the hints for missing ones |
| `gl1.c` | OpenGL 1.x: state, lights, lines, display lists, vertex arrays, textures |
| `glut.c`, `teapot.h` | GLUT and GLU's shapes; the teapot's data are freeglut's (`LICENSE-freeglut.txt`) |
| `target.c` | targets of shaders: `tglTarget`, `tglTexture`, `tglPass`, `tglTargetPixel` |
| `clib.c` | the C library's functions |
| `run.c` | one running sketch: GL context, frames, metrics |
| `wire.c` | the picture where there is no V3D |
| `preview.c` | the full-screen preview with the metrics panel |
| `report.c` | `tgl` and the JSON report |

**Register code.** An instruction is 64 bits: an opcode and three 16-bit operands. The registers are the
32-bit words of the function's frame, local variables first and temporaries after them, so `a = b * 2 + c`
is two instructions. `lower.c` also

* writes a result straight into the variable it is assigned to;
* makes one instruction of a comparison and its jump, and repeats a short loop test at the loop's end, so
  that a turn has one jump;
* drops the pointer check, but never the index check, of an access to an array whose place is known.

On a PC, the frames of `torus.c` and `waves.c` take about half the time they took with the interpreter for
stack code (`tests/host/tgl/run.sh` prints both).

**Machine code.** `jit.c` translates the register code when a sketch is opened. A frame word whose address the sketch
never takes lives in a machine register for as long as its value is needed; which one is decided per function, words
used in inner loops first. All checks below stay, except that an index is not checked twice while it has not
changed. Return addresses and saved registers are kept outside the sketch's memory. Results are the interpreter's
bit for bit, so multiply and add are not fused. Two things that C leaves undefined differ: a pointer that has left its
variable does not find the neighbouring variables, and a word that straddles the end of the sketch's memory
reads spare bytes instead of stopping the sketch.

Instructions for the C part of one frame of `v3dbench.c`, GL calls included, counted by QEMU:

| Scene | gcc -O2 | machine code | interpreter |
|---|---|---|---|
| 1 cube | 4,250 | 8,600 (2.0x) | 26,900 (6.3x) |
| 2 nine cubes | 36,350 | 59,000 (1.6x) | 192,350 (5.3x) |
| 3 torus | 237,800 | 345,900 (1.5x) | 1,320,700 (5.6x) |
| 4 torus, 672 triangles | 556,150 | 799,050 (1.4x) | 3,073,700 (5.5x) |
| 7 stress, 3000 triangles | 1,302,400 | 2,189,100 (1.7x) | 10,562,100 (8.1x) |

These are not times; for those of the device see `tgltest`, below. Opening `v3dbench.c` takes 11.1 million
instructions instead of 7.5 million.

**Checks.** A sketch cannot reach memory outside its own block. Array indices, pointers, integer division,
the call depth and the time per call (2 s) are checked, and so are the arguments and the order of GL calls. A
violation ends the run with a line and a message. The interpreter polls about every 512 loop turns and calls;
that is where it yields and where Esc or Ctrl+C stops it.

**The V3D.** On the device a sketch goes the way of `v3dbench` scenes 1-4: `cz_gl_create`, the gl calls,
`cz_gl_end_frame`, `cz_v3d_submit_frame`. The vertex work runs on the QPUs, and only the sketch's C code runs
on the CPU. The metrics come from there too:

* *V3D busy*: time of the binning and rendering passes over wall time, for the last second;
* *QPU load*: 1 - idle cycles (performance event 13) / (QPUs x clock x render time);
* *bin*, *render*: the two passes of the last frame.

QEMU has no V3D. There a recorder context (`cz_gl_create_recorder`) keeps the same vertices, matrices and
draws, and `wire.c` draws the edges. The metrics of the V3D are then empty (`null`).

There is one V3D: only one sketch runs at a time, and a second one is refused as busy.

## Shaders

```c
int id = tglFragmentShader(R"(
uniform float zoom;
void mainImage(out vec4 color, in vec2 at) { color = vec4(fract(at / iResolution.xy * zoom), .5 + .5 * sin(iTime), 1.); }
)");
float u[] = { 3 };
tglShader(id, u, 1);            /* the whole picture; u: all uniforms' floats, in the order of their declarations */
```

`tglFragmentShader()` compiles the text to QPU instructions, and the V3D's 12 QPUs compute every pixel; the CPU only passes the
uniforms. The same text gives the same id, so it may be called in every frame; a sketch has up to 8. A mistake stops the
sketch at its line in the C file, when the text is one `R"(...)"` (else at the call, with `shader line L:C: ...`). Without a V3D (QEMU) the CPU computes the same operations, in blocks of up to
8 x 8 pixels when the shader is long.

For a later frame, call `int tglCompileAsync(const char *glsl)` once and keep
the returned shader ID. The source is copied before the call returns. During
draw, check `int tglShaderReady(int id)` once per frame. It returns zero while
the job is queued or compiling and one when usable by `tglPass` or `tglShader`.
Keep drawing the current picture until then. A failed job raises the shader
diagnostic at the readiness check. Do not spin on readiness.

Both APIs share eight slots per sketch. Calling `tglFragmentShader` with the
same source reuses the ID and waits for the compiler to drain if necessary.
One cooperative compiler thread runs queued jobs in order. Closing a sketch
joins the current job and discards outstanding sources. On device, background
packing for programs of at least 256 words uses one quiet compute unit with
private scheduler scratch (about 1.05 MiB of extra static storage). Large
programs can occupy that worker for longer than the pool's 5 ms guideline.
The synchronous path and small programs use the driver packer.


*Language*: the fragment part of GLSL ES 1.00, or 3.00 with one `out vec4`. `void main()` with `gl_FragColor`, or Shadertoy's `mainImage()`;
`gl_FragCoord iResolution iTime iTimeDelta iFrame`, `iMouse` (always 0); `float int bool vec* ivec* bvec* mat2..4` with swizzles; the usual
built-in functions; functions with `in`, `out`, `inout` and overloads; `#define`, `#if` with expressions, `#elif`; `if`, `?:`, `break`,
`continue`, `return`, `discard` (the pixel is black, in a target 0 0 0 0); `& | ^ ~ << >>` with constant shifts.

* Loops: `for`, `while` and `do`. With constant bounds and one step a `for` loop has up to 1024 rounds; every other loop is ended after
  128, which keeps the time of a pixel known.
* Arrays of one dimension with up to 64 elements: local, global, `const` and uniform, `T[](...)`, `{...}`, `.length()`. An index known
  only at run time costs a comparison for every element. An array is no parameter and no field.
* Structures of up to 16 fields and 32 numbers, as variables, parameters and results.

Missing, each with its own message: `switch`, derivatives (`fwidth`), 32-bit integers, input from a vertex shader.

*Limits*: 100,000 instructions for a pixel at worst (0.4 s a picture on the device; the driver gives up after 0.9 s), 4096 instruction words, 64 floats of uniforms, and
as many values at a time as fit into 62 registers: there is no memory to put more into.

*Numbers* (measured, run 63): sums and products are cut off towards zero; `1/x`, `inversesqrt`, `exp2`, `log2` and what is made of
them (`/`, `sqrt`, `pow`, `atan`) have about 13 bits. Division and `%` of integers are exact, integers have 24 bits. What GLSL leaves
undefined (overflow, `sqrt` of a negative number) gives other results on the CPU.

*How*: `shader.c` reads the text once and makes a list of scalar operations; functions are inlined, short loops unrolled, and conditions
become masks, with a branch where skipping is worth it. `shader_tidy.c` then
moves work out of the pixel: what depends on the time and the uniforms only is computed once a frame on the CPU and comes in as up to 48
more uniforms, and what does not change in a loop moves in front of it. `shader_qpu.c` asks it for less when the 62 registers do not
suffice. Three balls that bounce by `iTime` became 1.7 times as fast. `shader_qpu.c` assigns registers and `cz_v3d_pack()` puts two operations into an instruction.
It runs on a thread of its own with a 192 KiB stack.
A loop is compiled once on trial, to see which variables it changes, and then either written out or built as a real loop; an array
element counts as changed whenever the array is written with an index that is not a literal.
Long programs check the actual expansion against the estimated budget. Two-trip inner loops
with an induction variable get 25% extra budget to allow constant folding. Texture loops
still require a static trip count and full expansion.

After hoisting, the compiler shares single-definition expressions within straight-line blocks.
Repeated sampler and coordinate pairs reuse previously extracted channels when available.
This never extends the lifetime of the packed TMU result in r4. Register pressure can cause
a retry without sharing. The scheduler prioritizes the TMU0 S address chain and preserves
uniform order and the result-load boundary. Branchless linked fragment shaders with a matching
unconditional tail signal the scoreboard wait on depth and thread end on colour. Both end
delay slots remain intact. See the [device comparison](../BENCHMARK.md).

For fullscreen shaders the compiler can guard a long arithmetic tail after a conditional
return. It skips the tail only when no lane is active and keeps texture operations outside
this transformation. This can increase static code size while reducing instruction fetches.
For programs with at least 512 IR operations the emitter also looks back up to 16 words
within the current block for a literal still live in r3 and uses small immediate moves.
On blocks of 6 to 160 operations the scheduler tries a third placement that favors
multiplication, retaining it only when shorter. Input FIFO reads stay before the first
branch even when its delay slots would otherwise be available.

On a straight-line TMU0 stream the scheduler may issue one independent
successor before the current result load. It scans up to 32 words, checks both
write ports and r4 dependencies, and stops at control flow or FIFO boundaries.
The simulator checks the two-result FIFO and rejects incomplete lookups.
For fullscreen programs the emitter also folds thread end into the standalone
colour write if all branch targets and delay slots remain valid. The scoreboard
is acquired on depth and released in the second delay slot.

The fragment simulator in `tests/host/tgl/test_shader.c` checks the path length and pixel
results with all, half and none of the lanes returning early. The V3D packer tests cover
read-port conflicts and FIFO ordering at branches.

*Safety*: the V3D has no memory protection, and a program can hang it. No operation of the list writes memory or reads any
but the uniforms, and every loop's rounds are known and counted in the limit above. `cz_v3d_user_shader()` checks the finished
instructions again (`drivers/vc/v3d_user_shader.h`) and refuses memory addresses, semaphores, branches out of the program and too many uniform reads.

### Targets: a shader reads what another one drew

```c
int a = tglTarget(64, 64), b = tglTarget(64, 64);       /* once, in setup(); empty: every byte is 0 */
tglTexture(0, a, GL_NEAREST);           /* the first sampler2D of a shader, or iChannel0, is a */
tglPass(b, id, u, 1);                   /* draws the shader into b; b is ready when it returns  */
tglTexture(0, b, GL_LINEAR);
tglShader(show, 0, 0);                  /* the picture of the frame reads b                     */
```

| | |
|---|---|
| Format | RGBA, 8 bits each, 0..1. The bytes are plain numbers: no gamma, no dither, alpha is a fourth number and multiplies nothing |
| Size | width and height are multiples of 32, up to 320 x 192. 64 x 64 takes 16 KB |
| Number | 8 for a sketch; the driver has 128 for everything, `glTexImage2D` included |
| Reading | `texture(s, uv)` (`texture2D`), `texelFetch(s, p, 0)`, `textureSize(s, 0)`; `GL_NEAREST` or `GL_LINEAR`; outside is the edge. 4 textures, 64 reads in a program |
| Place | `gl_FragCoord` is (.5, .5) in the first pixel of row 0, and `texelFetch(s, ivec2(gl_FragCoord.xy), 0)` in another target is the same pixel. On the screen `gl_FragCoord.y` goes up, so a shader that shows a target turns y once: `1. - y` |
| Rounding | a shader that reads a texture stores the nearest byte in a target; one that does not, and every picture for the screen, may store one step more (see below) |

`sampler2D` is a uniform or a parameter. The uniforms take the units 0 to 3 in the order of their declarations; without a declaration there are
`iChannel0` to `iChannel3`. A texture stays bound until the next `tglTexture()` of its unit (0: none), and `tglShader()` uses what is
bound when it is called. A loop with a read in it is always written out, so its rounds must be known. Lookups of a branch
happen for every pixel. `tglTargetPixel(target, x, y)` gives one pixel as `0xAABBGGRR`, for tests: the CPU reads slowly there, and no frame needs it.

An error at its line stops the sketch: a shader that reads the target it draws into, a unit without a texture, a size that does not fit, a
ninth target, a number that is no target of this sketch, a pass between `glBegin` and `glEnd`, or a V3D that did not finish.

*Who owns what*: a target belongs to its sketch. The sketch has a number of its own (1 to 8), `target.c` the driver's id, and only the
driver knows the address: it checks that the program reads the coordinates and the two words of each lookup in step, and adds
those words itself, behind the program's uniforms. A pass is over when `tglPass()` returns; after 0.9 s the driver resets the V3D first. So nothing runs any more
when the sketch ends and its targets are freed.

*Cost*: every pass is a job of its own: two lists, two starts of the V3D (binning, rendering) and a wait for each. A frame with passes does not go
through the DMA chain (`tgl.direct`); its picture is sent without a copy like that of any other sketch (below). A pass over 64 x 64 takes about 0.1 ms, a picture of the screen from it 0.43 ms (run 71).
Sketches without targets run the same instructions as before.

* The driver keeps the last 4 programs in the V3D's memory and knows them again by 64 bits of hash over their words, so a step and a picture that take
  turns in every frame are checked and copied once (`cz_v3d_user_loads()` counts). A program that is found runs as it was checked then; the V3D drops
  its instruction cache before every job, so a program that takes another one's place is read anew.
* What is not done for a pass any more: clearing both 4 KiB lists (only what an older, longer list left behind is cleared), and walking 69 KiB of tile
  memory and the picture line by line through the CPU's cache, which does not hold memory of `cz_dma_alloc()`.
* Nothing of a frame runs in the interpreter (`"machine_code":true` in `tgl run`): `setup()` and `draw()` are entered as machine code, GLUT's
  callbacks are called from there, and `tglPass()` is called like any other native function, through one checked call. One call for several steps
  would save that call and nothing of the job, so there is none.

`tests/device/passbench.c` measures all of this on the device, and runs on a kernel before and after a change (see Tests).

*Rounding* (measured, run 70): the QPU makes a byte of `v` as `floor(256 v + .5 - floor(4 v) / 4)`, up to a quarter of a step too
much. In a picture made from the one before it that adds up: the ink of `ink.c` had gained 6 to 17% after 64 steps and was off by up to 34 of 255. So
a shader that reads a texture rounds by itself, 7 operations for each channel. Then 65 copies change no byte, and
the ink is within 1 of 255 of the same steps in C, after 1, 8 and 64 steps. The screen keeps 5 or 6 bits of a channel and nothing reads it again, so such
a shader has a second program without the rounding for `tglShader()` (`sl_code()`): the picture of `ink.c` takes 75 instructions for 16 pixels instead of 94.

### From JavaScript (a proposal; nothing of this exists)

For a scene in JS that keeps drawing its text and figures in 2D over a shader's background (304 x 108 in a chat, for example):

```ts
const fx = gpu.open();                                  // throws where there is no V3D: keep the 2D way
const step = fx.shader(glsl);                           // compiled once; an error has line and message
const a = fx.target(64, 64), b = fx.target(64, 64);
fx.pass(b, step, { uniforms: f32, textures: [a], filter: "nearest" });
fx.draw(canvas, show, { x, y, w, h, uniforms: f32, textures: [b] });    // RGB565 into an OffscreenCanvas; 2D goes on top
fx.close();                                             // also when the VM ends
```

* The handles are objects of one VM, checked there; no numbers, no addresses. Targets count towards the VM's memory.
* `draw()` writes only its rectangle, before the 2D of the frame, so nothing overwrites text or figures. The driver can do that today
  (`cz_v3d_pass_t` with `target` 0 takes any `out_rgb565` and size up to the screen's; only 320 x 170 has been tried); the way into the canvas is missing.
* The V3D is one: while a sketch or an app has it, `open()` fails with "busy". Passes should wait on the pool's side, not in the VM's thread.
* Fixed steps are the caller's: count them from the time, as `ink.c` does, and draw once.

**The driver's own.** `tglShader(shader, uniforms, count)` also takes one of the V3D driver's two ray tracers
(`CZ_V3D_FS_RAYTRACE` = 2, `CZ_V3D_FS_RAYTRACE_HEAVY` = 3; uniform layouts in `include/cz/v3d.h`) and covers any
triangles of the frame. Values must be finite, and the heavy tracer's loop counts are checked: 12 spheres, 8 samples,
12 bounces and 64 fog steps at most. It returns a negative number without a V3D, and the picture is then empty.

## Pictures without a copy (`tgl_run_show()`)

The V3D leaves a finished RGB565 picture in DMA memory. Through the frame buffer it went four times over the CPU: copied, compared with the last one,
kept, its bytes swapped. The preview without metrics (Tab) and `tgl show --live` send it from where it is (`cz_gfx_direct()`; the panel swaps the
bytes, [display](display.md)). It works for every sketch the V3D draws, with shaders and passes too, and needs no setting.

* There are two pictures, 109 KB each: the V3D draws one while SPI sends the other (14 ms). The second is allocated when it is first needed; without memory
  for it, frames are copied as before. `tgl_run_pixels()` stays the last picture.
* A frame in which a GLUT sketch drew nothing is not sent again. Otherwise the whole picture is sent, also when little of it changed: SPI is busy for 14 ms
  of every frame, and no sketch gets above 71 frames a second.
* With metrics, paused, or while a toast or the volume is on the screen, frames are copied.
* On the device (run 72, 30 frames a second) a frame of `moon.c` costs the CPU 0.07 ms instead of 1.36 ms, `cube.c` 0.07 instead of 1.38 and `ink.c` 1.59 instead
  of 2.75, of which 1.52 are its `draw()`. `tests/device/passlive.czb` measures it. `tests/device/bars.c` is for the eye: `--live` and `--copy` must look the same.

## Frames without the CPU (`tgl.direct`)

Most sketches send the same vertices every frame and move them with matrices. With `tgl.direct=1` in the settings, the
preview without metrics (Tab) hands such a sketch to the DMA chain (`cz/v3d_chain.h`, [v3d-tinygl](v3d-tinygl.md)):
`direct.c` compares each frame's vertices, draws and clear colour with the last one, and after 4 equal frames opens a
stream of 2 rows. From then on a frame costs the CPU `draw()`, the comparison and a table row; starting the V3D,
waiting for it and sending the picture are the DMA's, and the three CPU passes over the pixels (blit, compare,
byte swap) are gone. A frame that differs goes the ordinary way at once, and the chain comes back after 4 times as
many equal frames as before. It also ends for a pause, the metrics, `tglShader()`, an empty picture or the display
going off. If it hangs, the sketch goes on without it.

On the device the cube and `torus.c` ran at 70 fps this way (run 59, 62.5 MHz SPI), the most the SPI clock allows. It is off by default: long runs and the
heat have not been checked. A key press shows up to three frames later, and
volume and other overlays are not visible meanwhile. `tgl show` runs a sketch this way over the current app and prints
the frame rate and the CPU's idle time; `--fast` ignores `tglFps()`. `tgl show --live` shows any sketch frame by frame instead, as the
preview does without its metrics, and prints what a frame cost the CPU; `--copy` does so through the frame buffer, as with metrics.

## Shell and scripts

```
tgl check FILE.c
tgl run FILE.c [--frames 1..3600] [--shot FILE.png]
tgl show FILE.c [SECONDS] [--fast] [--live|--copy]
tgl api [TEXT]
```

`tgl run` prints one line of JSON: `ok`, the `error` with line and message, the metrics, the number of
`pixels` that differ from the top left one (0: an empty picture), and what the sketch printed. The exit status is 1
after an error. Of the times, `script_us` is `draw()` without its passes and `gpu_us` the V3D's binning and rendering, both as the mean of all
frames; `bin_us` and `render_us` are the last frame's, all its passes together. Reading a target back (`tglTargetPixel()`) and C code that
computes the same as a shader, as in `ink.c`, count as script.

`tgl show` needs the real V3D; see above.

With `--oxide`, `tglRun(source, {frames, shot})` returns the same object and `tglApi()` the declarations
(`lib/node/runtime.d.ts`; `op 16` in `lib/oxide/shell.c`).

`examples/zclaw/gl.mjs` lets a ZeroClaw agent write sketches. It sends the task, the language rules and
the API list to the webhook of `/sd/zclaw/config.json`, runs the answer on the device, and sends compiler errors, an
empty picture, dropped vertices or a slow frame back, up to three times. It never overwrites a file.

The development agent of ZClaw (`examples/zclaw/agent.mjs`) has the same loop as tools, in a czgit worktree:
`gl_api`, `edit_file` on a `.c` file, which also runs the sketch, and `run_sketch`. It gets the last frame as a 40x17 character picture and,
with `"images":true` in `/sd/zclaw/inference.json`, as a PNG. The rules and the judgement of a run are shared in
`examples/zclaw/sketch.mjs`. See [examples/zclaw/README.md](../../examples/zclaw/README.md).

## Tests

* On the device, `tests/device/passbench.czb` (with `passbench.c`, and `passbench.py` for the table) times frames with passes: one program
  again and again against two in turn, 1, 4 and 16 steps, 64 x 64 and 320 x 192, and the picture of the screen; for each the frame, a pass, the V3D's
  own time and the CPU's. The sketch times itself with `clock()`, so the same files compare two kernels. `tests/device/passlive.czb` plays `ink.c`,
  `moon.c` and `cube.c` to the panel with `tgl show --live`.
* `sh tests/host/tgl/run.sh`: the language and its errors; OpenGL's directions; 3000 random programs and 9000
  damaged sources in the register code and in the stack interpreter it replaced (`stackvm.c`), which must agree on
  errors, output, variables and vertices; the examples against the same source compiled by the host compiler, bit
  for bit; `v3dbench.c` against the app itself, compiled for the host: the same vertices, matrices and shader inputs
  (the light vector alone differs, by its length); and the examples through `drivers/vc/v3d.c` with mocked registers, with its vertex shaders on the
  QPU simulator.
* The same run draws the 32 programs of `tests/host/tgl/gl` and compares the pictures with Mesa's: 16 as an AI writes them
  (gears, teapot, solar system, particles, a textured tunnel ...) and 16 `t_*` with one feature each. `softgpu.c` stands in for the V3D there,
  with the formulas of its shaders and the measured rounding of its tile store. `expected.bin` holds Mesa's pictures,
  4 x 4 smaller; after a change to a program, `gl/mesa/make.sh` draws them again (Linux with EGL).
* `test_shader.c` (same run): GLSL snippets against the same formulas in C; error messages; what the driver must refuse; random and
  damaged shaders. The QPU instructions run on the simulator and must give the picture of `shader_cpu.c`, with exact arithmetic, with the V3D's
  rounding, and with rough functions; the pixel coordinates come in as badly as the V3D interpolates them.
  Loops written out, and the operations as `shader_tidy.c` rearranges them, must give the picture of real loops.
* `glsl_oracle.py OUT FILE...` (same run, with GNU's g++): the same GLSL compiled as C++ through `glsl.hpp`, which shares no code with
  `shader.c`, and compared pixel by pixel. It takes `test_shader --dump` files and sketches. All other tests compare what `shader.c`
  made with itself: a `return` that did not protect an `out` parameter passed them all.
* `tests/host/tgl/sketch.c` is `tglRun` as a PC program (`sketch -n 30 -o OUT.png < FILE.c`), with the time a shader would take on the V3D
  estimated from the operations that really run. `examples/zclaw/dogfood.mjs` runs ZClaw's agent on it, against any inference server.
* `tests/device/shader.czb` with `tgltest shaders 0 0 FILE` (a `-D CZ_SELFTEST_TGL` kernel): the same shaders on the real V3D against
  `shader_cpu.c` with the V3D's rounding. `test_shader --dump SET COUNT` writes random ones, with `//---` lines between them. Of 57, 51
  differ in at most 2% of the pixels; the others blow up the 13 bits or overflow (run 63).
* Targets (same run): `test_shader.c` draws constants, the four corners, 96 x 32, clamped and summed reads and 64 steps of `ink.c` on the QPU
  simulator and on the CPU, and changes a good program until the driver must refuse it; `test_tgl.c` has the errors and opens and closes 20
  times; `test_gpu.c` checks the lists of a pass, what `cz_v3d_user_pass()` refuses, and a hang.
* `tests/device/target.czb`: the same on the V3D. `target.c` there checks every pixel by itself, in QEMU too.
* `test_tgl --random` also draws 400 random OpenGL programs in four ways, as they are, with a state call before every
  `glBegin`, and recorded into a display list and run or called: the triangles must be the same bit for bit.
* The same run (`test_gpu.c`) lets the examples use a played DMA chain: every frame must reach it or the V3D with the
  matrices and vertices of the ordinary path, through changes, refusals and a hang.
* `python3 tests/integration/tgl_jit.py -B build/tgljit` (a `-D CZ_SELFTEST_TGL` kernel): the machine code against the
  interpreter inside QEMU: the language tests, 9000 random programs and 3600 damaged sources must agree on errors, output,
  variables and vertices. It also prints the table above.
* `tgltest parts [NAME]` (same kernel): what one thing costs, as gcc's code, machine code and in the VM: loops,
  arithmetic, branches, array and pointer access, calls, `sinf`, `glVertex3f`, matrices. One source text makes both the
  sketch and the C function, and their results must agree. A table line holds, per turn, time, cycles, instructions, cache and
  branch misses, and the cycles in which the pipeline waited, by cause (Cortex-A53 counters; the best of 8 runs of
  1000 turns). gcc folds the empty loop and inlines the call. The last three lines store the same vertices in the uncached
  memory the V3D reads, in cached memory, and in cached memory with a copy. `tgltest scenes` prints the same
  figures for a frame of each benchmark scene. QEMU counts neither misses nor waits: they are 0 there. With
  `czrun.py --qemu-arg=-icount --qemu-arg=shift=0,sleep=off` its times are the instructions (1 ns each) and repeat exactly,
  within 5% of the device's count: enough to see what a change does before it goes there.
* `tests/device/tglparts.czb`: both on the real device. Run 62 of `docs/HW_BRINGUP.md` has the figures: in CPU cycles
  machine code takes 1.8 to 2.4 times gcc's (3.3 for the 12 triangles of scene 1, where the state calls outweigh the
  vertices), the interpreter 2.3 to 4.2 times the machine code's. The largest single wait is for floating-point results;
  `glNormal3f` + `glColor3f` + `glVertex3f` take 146 cycles (77 from gcc's code), of which the store into the V3D's memory
  is about 20. Collecting vertices in cached memory first is slower (run 58).
* `python3 tests/integration/zcode_tinygl.py -B build/zcode`: `tgl` and the editor in QEMU (`CZ_ZCODE`).
* `python3 tests/integration/zclaw_tinygl.py -B build/zclaw`: `gl.mjs` against a mock webhook (`--oxide`).
* `python3 tests/integration/zclaw_sketch.py -B build/zclaw [--no-images]`: the ZClaw agent repairs a compile error
  and an empty picture against a mock inference server, then the sketch opens in zcode (`CZ_ZCLAW`). A real
  model on the real device: run 56 in [HW_BRINGUP.md](../HW_BRINGUP.md).
* `tests/device/dmachain.czb`: the chain on the real device (run 58).
* `tests/device/gl1.czb`: the 32 OpenGL programs on the real device, compared with the same pictures of Mesa. All 32 pass (run 60).
  15 of them are pixel for pixel what `softgpu.c` draws, the others differ from it in up to 61 pixels of 54,400.
* `tests/device/tinygl.czb`: the three examples and `v3dbench.c` on the V3D of the real device (runs 56 and 58).
  The V3D and QPU percentages have not been checked against another measurement.

## Reproducible shader generation

Nested arithmetic and select emitters build their rightmost operand first.
This fixes instruction numbering and constant order without reassociating
the shader's arithmetic. The pack writer zeros the IR alignment byte.
Run `sh tests/host/shcache/compilers.sh` with GCC and Clang installed to
compare the entire ZClaw table and compressed payload. The generated
assembly records the payload digest so incremental builds reassemble it
when the bytes referenced by .incbin change.

After selecting the usual per-frame expressions, a single add, subtract or
multiply can replace a single-use uniform when there is space in the
preparation and input tables. These extra entries use the closed flag in
the pre array to request VC4-style truncation on hardware. The software
renderer keeps its ordinary arithmetic. The shader host suite checks
both modes and the resulting uniform count.

## Compiled shader cache

The kernel keeps an in-memory LRU of up to 32 successful compilations and
4 MiB of entry payload, excluding allocator overhead. The key compares
all source bytes, length and program kind (vertex stage, fragment stage,
or complete screen-space QPU program). The background flag changes only
where packing runs. The VM, native filters and fullscreen GL share that
last kind. GL still links programs and charges the context for its own
copy. Each caller owns independent arrays and state. Eviction leaves
live programs intact. Allocation failure on lookup falls back to compilation.
The RAM entries are lost on reboot. With `-D CZ_SHADER_PACK` the kernel
also carries compressed, precompiled entries for the ZClaw assets. A RAM
miss looks up the exact source and program kind in this read-only table.
A match is inflated on demand and promoted into the ordinary LRU. A
source edit, absent entry or failed allocation falls back to compilation.
Executable data is never imported from diagnostic files. See
[shader cache inspection](shcache.md) for the build and hardware checks.

With CZ_FOX_BENCH, run `foxbench clear` once, then run the regular and
reverse foxbench batches with separate log directories. Counters are
cumulative across both paths until cleared. Keep priming logs separate
when summarizing reuse with tools/foxbench.py. Its CSV phase `cold` means
frame zero in a fresh VM even when compilation hits the cache.

### Fullscreen uniform branches

The QPU compiler records up to two distinct sign tests in if statements
on a user uniform or its difference from a literal. For programs with at
least two texture lookups and at most 512 raw instructions, it recompiles
up to four constant masks at compile time. Only variants with fewer
lookups and at least one surviving lookup are retained, to preserve
target rounding. Each carries its own input stream and lookup order.
Selection precedes input preparation in sketch passes, GPU filters and
the private fullscreen GL path. Ordinary linked stages and CPU previews
are unchanged. Missing variants, nonfinite inputs, subnormals, negative
zero and potentially tiny differences use the generic program.
No draw-time compilation or per-value cache entries are needed.
