#!/bin/sh
# TinyGL sketches (lib/tgl): the language, GL semantics, damaged sources; the
# register code against the stack interpreter it replaced (stackvm.c) and
# against native C (native.h); the way to the GPU with mocked registers.
set -e
cd "$(dirname "$0")/../../.."
OUT=build/tgl-host
mkdir -p $OUT
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
case $(uname) in Darwin) EXTRA= ;; *) EXTRA="-D_GNU_SOURCE -Dstrlcpy=shim_strlcpy -include tests/host/tgl/shim.h" ;; esac
FLAGS="-std=gnu11 -g -Wall -Wextra -Werror -Wno-unused-parameter -Iinclude"
SRC="tests/host/tgl/test_tgl.c tests/host/tgl/shim.c tests/host/tgl/ref.c tests/host/tgl/stackvm.c \
     lib/tgl/compile.c lib/tgl/lower.c lib/tgl/vm.c lib/tgl/jit.c lib/tgl/api.c lib/tgl/shader.c lib/tgl/shader_tidy.c lib/tgl/shader_cpu.c lib/tgl/shader_qpu.c lib/tgl/clib.c lib/tgl/gl1.c lib/tgl/glut.c gui/gfx/fonts/font_5x7.c gui/gfx/fonts/font_6x8.c gui/gfx/fonts/font_8x16.c lib/tgl/target.c lib/tgl/run.c lib/tgl/wire.c lib/tgl/report.c drivers/vc/v3d_tex.c \
     gui/tinygl/gl_frontend.c"
OBJ=
for s in examples/tinygl/*.c; do        # the sketches as ordinary C, floats only
    n=$(basename $s .c)
    [ $n = v3dbench ] && continue       # against the real app: bench_app.c
    case $n in shader|ink|moon) continue ;; esac    # their work is GLSL: test_shader.c
    $CC -std=gnu11 -O2 -w -ffp-contract=off -fsingle-precision-constant -Iinclude -Itests/host/tgl/include \
        $EXTRA -DSKETCH=$n -include tests/host/tgl/native.h -c $s -o $OUT/$n.o
    OBJ="$OBJ $OUT/$n.o"
done
# v3dbench.c carries the app's code unchanged, comments too
python3 - <<'PY'
sketch = open("examples/tinygl/v3dbench.c", encoding="utf-8").read()
mark = "// ---- apps/v3dbench/v3d_bench.c, unchanged ----\n"
app = open("apps/v3dbench/v3d_bench.c", encoding="utf-8").read()
copy = sketch.split(mark)[1].split("// ---- end ----")[0]
lines = [l for l in copy.split("\n") if l]
have = iter([l for l in app.split("\n") if l])
missing = [l for l in lines if l not in have]       # in order
assert len(lines) > 300 and not missing, missing[:3]
PY
all() { for p in $PIDS; do wait $p; done; PIDS=; }      # one failure fails the suite
PIDS=
$CC -std=gnu11 -O2 -w -ffp-contract=off -Iinclude -Iapps/v3dbench $EXTRA -c tests/host/tgl/bench_app.c -o $OUT/bench_app.o
$CC $FLAGS -O2 -ffp-contract=off $EXTRA $SRC $OBJ -lm -o $OUT/bench_tgl & PIDS="$PIDS $!"
$CC $FLAGS -O1 $SANITIZE $EXTRA -ffp-contract=off -DCZ_V3D_HOST_TEST -Idrivers/vc -Itests/host/v3d tests/host/tgl/test_gpu.c $OUT/bench_app.o \
    tests/host/v3d/mock_regs.c tests/host/v3d/shim.c drivers/vc/v3d.c drivers/vc/v3d_tex.c gui/tinygl/gl_frontend.c \
    lib/tgl/compile.c lib/tgl/lower.c lib/tgl/vm.c lib/tgl/jit.c lib/tgl/api.c lib/tgl/shader.c lib/tgl/shader_tidy.c lib/tgl/shader_cpu.c lib/tgl/shader_qpu.c lib/tgl/clib.c lib/tgl/gl1.c lib/tgl/glut.c gui/gfx/fonts/font_5x7.c gui/gfx/fonts/font_6x8.c gui/gfx/fonts/font_8x16.c lib/tgl/target.c lib/tgl/run.c lib/tgl/direct.c -lm -o $OUT/test_gpu & PIDS="$PIDS $!"
$CC $FLAGS -O1 $SANITIZE $EXTRA $SRC $OBJ -lm -o $OUT/test_tgl & PIDS="$PIDS $!"
$CC $FLAGS -O1 $SANITIZE $EXTRA -ffp-contract=off tests/host/tgl/shots.c tests/host/tgl/softgpu.c tests/host/tgl/shim.c \
    $(echo $SRC | tr ' ' '\n' | grep -v '^tests\|wire.c') -lm -o $OUT/shots & PIDS="$PIDS $!"
$CC $FLAGS -O1 $SANITIZE $EXTRA -ffp-contract=off -DCZ_SELFTEST_TGL -Idrivers/vc tests/host/tgl/test_shader.c tests/host/tgl/shim.c \
    lib/tgl/shader.c lib/tgl/shader_tidy.c lib/tgl/shader_cpu.c lib/tgl/shader_qpu.c drivers/vc/v3d_tex.c -lm -o $OUT/test_shader & PIDS="$PIDS $!"
all
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
$OUT/test_tgl & PIDS="$PIDS $!"                 # language, errors, OpenGL's directions
$OUT/test_shader & PIDS="$PIDS $!"              # GLSL: against C, errors, what the driver refuses
python3 -B - "$OUT/test_shader" <<'PY'
import subprocess, sys
from tools.shader_pack import shaders

# Reuse the same shader assembly as the build, without relying on pack indices.
landscapes = [src for kind, src in shaders()
              if kind == 0 and b"uniform vec4 cue;" in src and b"void mainImage(" in src
              and b"void main(" not in src]
assert len(landscapes) == 3
for src in landscapes:
    subprocess.run([sys.argv[1], "--landscape"], input=src, check=True)
PY
for s in tests/host/tgl/glsl/*.glsl "--random 0" "--random 1"; do      # QPU code against the CPU
    $OUT/test_shader $s & PIDS="$PIDS $!"
done
# GLSL compiled a second time, by g++: only GNU's has the flags
if [ "$(g++ -dM -E -x c++ /dev/null 2>/dev/null | grep -c __clang__)" = 0 ] && g++ --version >/dev/null 2>&1; then
    ($OUT/test_shader --dump 0 100 > $OUT/random.glsl && python3 tests/host/tgl/glsl_oracle.py $OUT/oracle $OUT/random.glsl tests/host/tgl/glsl/*.glsl examples/tinygl/shader*.c) & PIDS="$PIDS $!"
fi
$OUT/test_tgl --random & PIDS="$PIDS $!"        # register code against stack code
for s in examples/tinygl/*.c; do                # against native C; damaged sources
    $OUT/test_tgl $s & PIDS="$PIDS $!"
done
# OpenGL 1.x programs as people write them: the pictures against Mesa's
($OUT/shots $OUT 12 tests/host/tgl/gl/*.c && python3 tests/host/tgl/gl/compare.py $OUT tests/host/tgl/gl/*.c) & PIDS="$PIDS $!"
$OUT/test_gpu examples/tinygl/*.c tests/host/tgl/gl/*.c tests/device/passbench.c & PIDS="$PIDS $!"     # through drivers/vc/v3d.c
all
$OUT/bench_tgl --bench $(ls examples/tinygl/*.c | grep -v shader)
