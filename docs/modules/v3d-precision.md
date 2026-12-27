# V3D precision probes

`apps/v3d_lab/precision.c` emits 12.4 screen coordinates directly to the
NV triangle stream. These predictions await real hardware. Compare the
RGB565 buffer before display scaling. QEMU cannot exercise V3D.

| Device command | What to inspect |
|---|---|
| `v3dlab subpixel 0` | Each cyan comb shifts right by 1/16 pixel per row beside a fixed gold reference. At one sample per pixel, expect a one-pixel step at the coverage threshold. Frame 180 adds half a pixel to every comb. |
| `v3dlab zfight 0` | Both rows start with equal Z, then increase the separation from 2⁻²⁵ to 2⁻¹⁸ by powers of two. The top row draws teal first and orange second. The bottom reverses the order. With LEQUAL the first column should be orange over teal, the lower row entirely teal. Record the first column where both rows are teal. This measures distinguishable depth at Z=0.25, including setup and rounding. |
| `v3dlab seams 0` | A 16×8 mosaic has a magenta outer margin. Any magenta inside suggests a crack. Compare frame 180, which reverses triangle order at identical coordinates. Changes along diagonal edges suggest double coverage. Repeat with frames 90 and 270 for a half-pixel offset. |
| `v3dlab perspective 0` | The three blue-to-red ramps use left/right reciprocal W pairs (1,1), (1,¼), (¼,1). Red and blue should balance near the white marks at x=160, 244 and 76. Identical ramps suggest affine interpolation. The two triangles in each ramp should meet smoothly. |
| `v3dlab clip 0` | Expect a continuous eight-pixel border with teal above, yellow below, blue left and coral right. Frame 180 expands it to 38 pixels. Four fully offscreen magenta controls should be invisible. This tests the screen clip window only. |

Vertex counts in table order are 1440, 216, 768, 36 and 48. Each builder
expects a fresh scene with depth enabled. Only `clip` submits out-of-window
coordinates, from −32 to 352 horizontally and −32 to 202 vertically.
