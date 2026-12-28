# V3D Lab motion scenes

Each generator in `apps/v3d_lab/motion.c` writes one triangle list directly
into the shared 1,536-vertex NV buffer. Start with a zero count and depth
enabled. The CPU computes the geometry and lighting. V3D does the viewport
clipping, depth comparisons and Gouraud interpolation. All periods divide
360 frames.

| Single-frame command | Vertices | Device check |
|---|---:|---|
| `v3dlab particles 45 1` | 1,440 | 480 narrow streaks fan out from a moving point. Depth is disabled. Watch for wrapping at the viewport edges. |
| `v3dlab cloth 90 1` | 1,440 | A red and cream checkerboard bends in two waves. Inspect the shared edges for gaps. |
| `v3dlab city 120 1` | 1,536 | Near towers obscure distant roofs. Pink signs use a depth bias to stay on top of the purple walls. |
| `v3dlab torus 90 1` | 1,440 | The ring turns edge-on at 90 degrees. Compare with frame 0 and check both seams as it rotates. |
| `v3dlab eclipse 0 1` | 1,152 | A dark disk occludes the center of the sun. Compare with frame 90 to see the disk move right. |

Check each count, finite inputs and colour/depth ranges on the host.
Individual triangles can extend outside the screen or become subpixel in
size. QEMU does not emulate rasterization. Device checks are pending.
