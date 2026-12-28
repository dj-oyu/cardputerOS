# V3D Lab

Run `v3dlab list` for the catalogue and `v3dlab NAME [start [count]]` to draw.
Start defaults to 0 and ranges from 0 to 359. Count defaults to 1 and ranges
from 1 to 360. The index wraps at 360. Use the serial console to avoid a
terminal redraw. Run alone with the V3D bench and other V3D commands stopped.
The driver has one shared vertex buffer. The lab guards against a second
lab invocation and yields between frames. There is no recurring idle timer.

The CPU fills the NV buffer. Each frame uses one binning and one rendering
pass. The output is a 320×170 RGB565 DMA surface. The five full-screen
effects share two signed varyings and a single float phase. The driver
accepts four-vertex strips and fans, retains triples for lists, and uses
ALWAYS with depth writes off when depth testing is disabled.

The three timings are integer means in microseconds. build_us covers vertex
and frame setup. submit_us is the driver's elapsed time around the two
passes including waits. present_us covers blit and present calls. These
measurements omit some setup, scheduling and logging. They cannot establish
physical panel refresh rate. Vertex count, frame counters and error bits
describe the last frame. The original device reported ERRSTAT 0x1000 even
on completed renders.

## Checks

* Compare listquad, strip and fan at identical indices. Expect the same
  rotating gradient square, using six, four and four vertices. Winding
  draws opposite-facing triangles with back-face culling. Only one should
  survive. Reject reverses the full-screen layers from overdraw and retains
  the indicator bars. Use the [comparison matrix](../V3D_LAB_PLAN.md).
* See [geometry](v3d-geometry.md), [motion](v3d-motion.md),
  [diagnostics](v3d-probes.md), [precision](v3d-precision.md),
  [rings](v3d-lab-shader.md) and [other effects](v3d-fx.md).
* The V3D host suite checks all 360 indices per experiment, validates
  submitted control-list state and simulates all five effect programs on a
  33×17 grid at three phases. The integration test shell.v3dlab checks
  discovery, input errors and the unavailable path. QEMU has no V3D.
  Hardware image checks and all hardware performance measurements are pending.

See the [V3D hardware profiler](v3d-profiler.md) for counter groups and measurement boundaries.
