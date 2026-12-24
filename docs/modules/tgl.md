# tgl: TinyGL sketches, built and run on the device

`lib/tgl` (`include/cz/tgl.h`) compiles one C file and runs it against TinyGL and the V3D, all on the
device. zcode uses it for F5 / Ctrl+Enter, the shell has `tgl`, and scripts have `tglRun()`. For the
keys and the metrics, see [USAGE](../USAGE.md#tinygl-sketches).

```c
void setup(void) { glEnable(GL_DEPTH_TEST); }       /* optional, once; init() is the same */
void draw(float t) { ... }                          /* every frame, t in seconds; display() too */
```

`examples/tinygl` has `cube.c`, `waves.c`, `torus.c` and `v3dbench.c`. The last one is the V3D benchmark
(`userapps/v3d_bench`) in the VM: its scene functions are copied unchanged, and a short prelude supplies the kernel's
types and calls. Left/Right change the scene, Up/Down zoom, and `#define SCENE` picks the first one for `tgl run`.
Scene 7 is `v3dbench stress`. After a change to the app's scenes, copy them over: the host suite compares the two files.

## Language

A C subset, one file: `int`, `unsigned`, `short`, `char`, `float`, `bool`, pointers, arrays, structs,
`typedef`, `enum`, all of C's operators, `if for while do switch break continue return`, functions,
global and `static` variables with initialisers, and `#define` of constants. `double` is `float`.
There are no unions, bit fields, function pointers, `goto`, macros with arguments or `#if`.
`#include` lines are ignored.

`tgl api` prints every function and constant: `gl*`, `gluPerspective`, `gluLookAt`, the usual float
maths, `printf` (to the preview and the report), `rand`, `memcpy`, and
`tglTime tglDelta tglFrame tglWidth tglHeight tglKey tglFps`.

Sketches follow OpenGL 1.x. TinyGL's own front end differs in three places, and `api.c` corrects them for
sketches only, so that existing C code such as `v3dbench` keeps its picture: `glRotatef` turns the other way
there, `GL_POSITION` is the direction the light travels, and `glViewport` counts y from the top.

## How it works

| File | Part |
|---|---|
| `compile.c` | one pass from source to stack code, an intermediate form |
| `lower.c` | stack code to register code |
| `vm.c` | the interpreter |
| `api.c` | the functions a sketch can call |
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
stack code (`tests/host/tgl/run.sh` prints both). Against native code, the C part of `v3dbench.c`'s scenes takes 4 to 8 times
as long there (scene 4: 20 us native, 128 us in the VM). Not measured on the device.

**Checks.** A sketch cannot reach memory outside its own block. Array indices, pointers, integer division,
the call depth and the time per call (2 s) are checked, and so are the arguments and the order of GL calls. A
violation ends the run with a line and a message. The interpreter polls about every 512 loop turns and calls;
that is where it yields and where Esc or Ctrl+C stops it.

**The V3D.** On the device a sketch goes the way of `v3dbench` scenes 1-4: `cz_gl_create`, the gl calls,
`cz_gl_end_frame`, `cz_v3d_submit_frame`. The vertex work runs on the QPUs, and only the sketch's C code is
interpreted. The metrics come from there too:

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

## Shell and scripts

```
tgl check FILE.c
tgl run FILE.c [--frames 1..3600] [--shot FILE.png]
tgl api [TEXT]
```

`tgl run` prints one line of JSON: `ok`, the `error` with line and message, the metrics, the number of
`pixels` that differ from the top left one (0: an empty picture), and what the sketch printed. The exit status is 1
after an error.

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
* `python3 tests/integration/zcode_tinygl.py -B build/zcode`: `tgl` and the editor in QEMU (`CZ_ZCODE`).
* `python3 tests/integration/zclaw_tinygl.py -B build/zclaw`: `gl.mjs` against a mock webhook (`--oxide`).
* `python3 tests/integration/zclaw_sketch.py -B build/zclaw [--no-images]`: the ZClaw agent repairs a compile error
  and an empty picture against a mock inference server, then the sketch opens in zcode (`CZ_ZCLAW`). A real
  model on the real device: run 56 in [HW_BRINGUP.md](../HW_BRINGUP.md).
* `tests/device/tinygl.czb`: the real device. Passed on 2026-12-24 (run 56 in HW_BRINGUP.md).
  The V3D and QPU percentages have not been checked against another measurement.
