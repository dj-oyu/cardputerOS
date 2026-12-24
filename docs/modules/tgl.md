# tgl: TinyGL sketches, built and run on the device

`lib/tgl` (`include/cz/tgl.h`) compiles one C file and runs it against TinyGL and the V3D, all on the
device. zcode uses it for F5 / Ctrl+Enter, the shell has `tgl`, and scripts have `tglRun()`. For the
keys and the metrics, see [USAGE](../USAGE.md#tinygl-sketches).

```c
void setup(void) { glEnable(GL_DEPTH_TEST); }       /* optional, once; init() is the same */
void draw(float t) { ... }                          /* every frame, t in seconds; display() too */
```

or an ordinary GLUT program, with `main()`, `glutDisplayFunc()` and `glutMainLoop()`.

`examples/tinygl` has `cube.c`, `waves.c`, `torus.c` and `v3dbench.c`. The last one is the V3D benchmark
(`userapps/v3d_bench`) in the VM: its scene functions are copied unchanged, and a short prelude supplies the kernel's
types and calls. Left/Right change the scene, Up/Down zoom, and `#define SCENE` picks the first one for `tgl run`.
Scene 7 is `v3dbench stress`. After a change to the app's scenes, copy them over: the host suite compares the two files.

## Language

C in one file: all integer types, `float`, `bool`, pointers, arrays, structs, unions, function pointers, `typedef`,
`enum`, compound literals and designated initialisers, all operators and statements, `#define` with and without
arguments, `#if` and `#ifdef`. `double` is `float` and `long long` is 32 bits. `#include` lines are ignored: the functions of
`math.h`, `stdlib.h`, `string.h`, `stdio.h` (`printf`, `sprintf`) and `time.h` that need no files are there.
There are no bit fields and no variable-length arrays.

`tgl api` prints every function and constant: `gl*`, `glu*`, `glut*`, the C library, and
`tglTime tglDelta tglFrame tglWidth tglHeight tglKey tglFps tglShader`.

## OpenGL 1.x

The aim: a program written for a PC with OpenGL 1.x, GLU and GLUT runs unchanged. There are

* `glBegin` with all ten primitives, vertex arrays, display lists, the attribute and matrix stacks (32 deep), `glGet*`;
* eight lights (directional, positional, spot), materials, `GL_COLOR_MATERIAL`, two sides, flat and smooth shading;
* blending with all factors and equations, alpha test, depth functions and masks, colour mask, scissor, polygon offset
  and modes, line width and stipple, point size, fog;
* 2D textures up to 1024 x 1024 with mipmaps, wrapping, all environment modes and generated coordinates;
* GLU's camera functions, quadrics, `gluProject` and `gluBuild2DMipmaps`;
* GLUT's callbacks, timers, keys, solid and wire shapes with the teapot, bitmap and stroke text.

What is missing ends the build with a line and what to use instead (`tgl_hint()`): shaders and everything of OpenGL 2 and
later, buffer objects, the stencil and accumulation buffers, `glReadPixels`, `glDrawPixels`, `glBitmap`, selection,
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

**Shaders.** `tglShader(shader, uniforms, count)` draws the whole picture with one of the V3D driver's two ray tracers
(`CZ_V3D_FS_RAYTRACE` = 2, `CZ_V3D_FS_RAYTRACE_HEAVY` = 3; uniform layouts in `include/cz/v3d.h`) and covers any
triangles of the frame. Values must be finite, and the heavy tracer's loop counts are checked: 12 spheres, 8 samples,
12 bounces and 64 fog steps at most. It returns a negative number without a V3D, and the picture is then empty.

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
the frame rate and the CPU's idle time; `--fast` ignores `tglFps()`.

## Shell and scripts

```
tgl check FILE.c
tgl run FILE.c [--frames 1..3600] [--shot FILE.png]
tgl show FILE.c [SECONDS] [--fast]
tgl api [TEXT]
```

`tgl run` prints one line of JSON: `ok`, the `error` with line and message, the metrics, the number of
`pixels` that differ from the top left one (0: an empty picture), and what the sketch printed. The exit status is 1
after an error.

`tgl show` needs the real V3D; see above.

With `--oxide`, `tglRun(source, {frames, shot})` returns the same object and `tglApi()` the declarations
(`lib/node/runtime.d.ts`; `op 16` in `lib/oxide/shell.c`).

`examples/zclaw/gl.mjs` lets a ZeroClaw agent write sketches. It sends the task, the language rules and
the API list to the webhook of `/sd/zclaw/config.json`, runs the answer on the device, and sends compiler errors, an
empty picture, dropped vertices or a slow frame back, up to three times. It never overwrites a file.

The development agent of ZClaw (`examples/zclaw/agent.mjs`) has the same loop as tools, in a czgit worktree:
`gl_api`, `edit_file` on a `.c` file, and `run_sketch`. It gets the last frame as a 40x17 character picture and,
with `"images":true` in `/sd/zclaw/inference.json`, as a PNG. The rules and the judgement of a run are shared in
`examples/zclaw/sketch.mjs`. See [examples/zclaw/README.md](../../examples/zclaw/README.md).

## Tests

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
  figures for a frame of each benchmark scene. QEMU counts neither misses nor waits: they are 0 there.
* `tests/device/tglparts.czb`: both on the real device. Run 58 of `docs/HW_BRINGUP.md` has the figures: in CPU cycles
  machine code takes 1.5 to 2.1 times gcc's, the interpreter 3.2 to 4.9 times the machine code's. The largest
  single wait is for floating-point results; `glNormal3f` + `glColor3f` + `glVertex3f` take 211 cycles, of which the
  store into the V3D's memory is 22. Collecting vertices in cached memory first is slower (31).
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
