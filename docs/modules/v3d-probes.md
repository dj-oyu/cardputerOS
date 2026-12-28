# V3D lab diagnostics

The scene builders in `apps/v3d_lab/probes.c` emit screen-space NV triangles
for the Gouraud shader. Each call expects a fresh scene with depth testing
enabled. The largest stream uses 462 vertices. The period is 360 frames.

| Device command | Expected image and check |
|---|---|
| `v3dlab tiles 144` | The white crosshair follows x=128 and y=68 without breaks. Each 64×64 tile shows a four-bit number, gold for one and navy for zero, most significant bit first. Read 1–15 in row order. The bottom row is 42 pixels high. Try frame 359 to check the last column and row. |
| `v3dlab depth 90` | Both bars split at x=160 under the white marks, cyan on the left and orange on the right. The two planes are submitted in reverse order in the lower bar. A solid bar or mismatched splits suggest a depth compare, depth write or interpolation problem. |
| `v3dlab overdraw 288` | Five mint bars over navy. Pink indicates that a hidden layer is visible. Compare frames 0, 72, 144, 216 and 288 for 1, 2, 4, 8 and 16 full-screen layers respectively. One more bar lights at each step. |

In `overdraw`, layers advance towards the camera so every depth test should
pass. The five indicator rectangles have fixed geometry. Compare repeated
submit timings at each level after warmup. Binning and vertex traffic also
increase with the layer count, so the result measures combined rendering cost.

These are expected results pending hardware verification. QEMU lacks V3D.
