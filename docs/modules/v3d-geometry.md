# V3D Lab geometry scenes

`apps/v3d_lab/geometry.c` emits screen-space NV triangle lists directly into
the lab's vertex buffer. Start with zero vertices, triangle mode, depth enabled
and room for at least 1,536 vertices. The CPU builds two mesh rows at a time.
The GPU handles clipping to the viewport, interpolation, depth and tile stores.
The animation period is 360 frames at 320 × 170. Run
`v3dlab terrain 0 1`, `v3dlab tunnel 90 1` or `v3dlab ribbon 180 1`
to inspect a single frame.

| Scene | Vertices | Visual check |
|---|---:|---|
| terrain | 1,404 | Violet hills move across a striped sunset. The horizon hides the bottom of the sun where they overlap. |
| tunnel | 1,440 | Sixteen alternating facets surround a dark opening. Blue and pink highlights travel along the walls. The outer ring extends beyond the viewport. |
| ribbon | 1,512 | A highlight travels across six bands. At the central crossing the nearer loop should remain continuous. |

For host checks, compare counts and finite coordinates at frames 0, 90, 180,
270 and 359. Check the last frame against frame 0 for a smooth wrap on the
device. QEMU has no V3D rasterizer. Hardware rendering remains unverified.
