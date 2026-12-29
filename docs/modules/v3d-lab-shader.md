# Rings fragment shader

`drivers/vc/v3d_lab_shader.h` builds the `rings` experiment with the inline
assembler in `v3d_raytrace_shader.h`. Give `v3d_fs_lab_build(out)` space for
`V3D_FS_LAB_MAX_WORDS` 64-bit words. It returns the instruction count.

Cover the 320×170 target with two triangles. Set reciprocal W to 1 and supply
two varyings, X and Y spanning −1 to +1 across the screen. The single uniform
is the bit pattern of a float phase in [0, 1). The shader uses accumulators
for all arithmetic, consumes each varying's r5 offset on the following cycle,
and waits for the scoreboard before writing depth and colour. Both thread-end
delay slots are present. No textures or special function units are needed.

The ring coordinate is `q = 4 * ((320/170 * x)^2 + y^2) + 1 - phase`.
Increasing the phase moves the bands outward. At integer q the colour is
dark magenta, and at half-integer q it is white with blue shoulders. The
quadratic spacing makes rings closer together near the edges.

## Verification

Use `sh tests/host/v3d/run.sh` to check the driver and instruction stream.
The host mock and QEMU cannot validate QPU execution. On hardware compare
phases 0 and 0.5. The centre should change from magenta to white. At phase 0
the innermost white crest should sit about 30 pixels from the centre along
both axes. Check that bands cross the quad diagonal and tile edges without
seams. These visual checks are pending on real hardware.
