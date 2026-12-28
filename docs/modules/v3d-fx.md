# Full-screen V3D experiments

`drivers/vc/v3d_fx_shader.h` assembles four independent fragment programs with
the ray tracer's `qa_*` helpers. Call `v3d_fs_fx_build(out, index)` with room for
256 64-bit words. Zero means an invalid index or an instruction budget overrun.
The vertex and uniform layout matches [rings](v3d-lab-shader.md). The only
per-frame shader input that changes is the normalized phase, `frame / 360`.

| Index | Scene | QPU operation under test | Expected image |
|---|---|---|---|
| 0 | `plasma` | Float-to-int truncation and back for a periodic parabola | Counter-moving diagonal and radial waves warp three colour bands. |
| 1 | `checker` | Reciprocal SFU, integer XOR and AND | Orange and blue squares converge toward a violet horizon. Frames 0 and 180 swap square colours. |
| 2 | `julia` | Per-lane flags and conditional writes | A dark branching core surrounded by escape-time colour bands changes shape as the imaginary constant varies. |
| 3 | `lens` | Reciprocal square root SFU | A cyan lens bends diagonal stripes. Its centre moves from left to right between frames 0 and 180. |

The checker limits the denominator to at least 1/8. The lens computes
`h² / sqrt(max(h², 1/256))` for non-negative squared height. Both schedule
two independent instructions before reading r4. The Julia program unrolls
16 iterations and freezes each lane at radius two or greater. This bounds the
arithmetic even when nearby lanes continue iterating. All four use the same
scoreboard and thread termination sequence as the Gouraud program.

Use `sh tests/host/v3d/run.sh` for instruction simulation. Hardware checks
are pending. Compare frames 0, 90 and 180 on the panel, particularly across
the two triangles' shared diagonal. The simulator uses host floating point
for SFU operations, so boundary pixels may differ on the device.
