# Linked vertex programs on VideoCore IV

`sl_native_vertex` in [shader_vertex.c](../../lib/tgl/shader_vertex.c)
consumes the raw scalar operations retained by the shared stage compiler.
It builds a coordinate shader for binning and a vertex shader for rendering.
Both read eight FP32 attribute rows in declaration order. Each program has
its own uniform list. Expressions used only by varyings are removed from
the coordinate shader, so its list can be shorter.

Kernel stages address up to 512 scalar uniform slots. Reserved tokens start
at 512. A recognized array selection with a draw-wide uniform index uses
one input token per live result component. The driver resolves the index
at submission and checks the whole range before reading. A changed index
does not require another link. ELF keeps its separate 64-word validation.
For selectors that vary by vertex, a bounded TMU0 direct load reads the
chosen word from the original uniform array. The QPU checks the selector
before multiplying by the validated byte stride. Out-of-range and
non-integral selectors keep element zero as in the original select chain.
The host suite covers high slots, indexed selection and unsigned word
arithmetic in addition to matrix and sprite expressions.

The binner receives clip-space XYZW, packed signed 12.4 screen coordinates
relative to the viewport centre, normalized depth and reciprocal W. The
renderer receives the same last three rows followed by up to eight scalar
varyings. Both programs use full viewport dimensions and map NDC depth
to the interval from zero to one.

For point sprites, `sl_native_sprite` reserves the final two input rows
for signed corners and appends two upper-left-origin UVs to the output.
Both programs clamp size to 1–64 pixels, collapse out-of-bounds centres,
and offset clip X and Y by signed size times W divided by the respective
viewport dimension. The fragment stage receives the interpolated UVs.

The emitter handles straight-line arithmetic, matrix expressions lowered
to scalar operations, conditional selection and SFU operations. Loops,
branches remaining in the IR, texture reads, excessive register pressure
and programs exceeding 512 instructions per stage fall back to scalar
execution. The eight attribute slots count individual floats.

Run `sh tests/host/vsnative/run.sh` to compile actual GLSL programs,
execute the resulting machine code in the VC4 host model, and compare
the VPM rows for all 16 lanes with scalar evaluation. The model checks
instruction hazards but cannot measure GPU performance or reproduce all
hardware rounding. See [WebGL](webgl.md) for driver integration.
