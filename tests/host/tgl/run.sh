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
     lib/tgl/compile.c lib/tgl/lower.c lib/tgl/vm.c lib/tgl/api.c lib/tgl/run.c lib/tgl/wire.c lib/tgl/report.c \
     gui/tinygl/gl_frontend.c"
OBJ=
for s in examples/tinygl/*.c; do        # the sketches as ordinary C, floats only
    n=$(basename $s .c)
    $CC -std=gnu11 -O2 -w -ffp-contract=off -fsingle-precision-constant -Iinclude -Itests/host/tgl/include \
        $EXTRA -DSKETCH=$n -include tests/host/tgl/native.h -c $s -o $OUT/$n.o
    OBJ="$OBJ $OUT/$n.o"
done
all() { for p in $PIDS; do wait $p; done; PIDS=; }      # one failure fails the suite
PIDS=
$CC $FLAGS -O2 -ffp-contract=off $EXTRA $SRC $OBJ -lm -o $OUT/bench_tgl & PIDS="$PIDS $!"
$CC $FLAGS -O1 $SANITIZE $EXTRA -DCZ_V3D_HOST_TEST -Idrivers/vc -Itests/host/v3d tests/host/tgl/test_gpu.c \
    tests/host/v3d/mock_regs.c tests/host/v3d/shim.c drivers/vc/v3d.c gui/tinygl/gl_frontend.c \
    lib/tgl/compile.c lib/tgl/lower.c lib/tgl/vm.c lib/tgl/api.c lib/tgl/run.c -lm -o $OUT/test_gpu & PIDS="$PIDS $!"
$CC $FLAGS -O1 $SANITIZE $EXTRA $SRC $OBJ -lm -o $OUT/test_tgl & PIDS="$PIDS $!"
all
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
$OUT/test_tgl & PIDS="$PIDS $!"                 # language, errors, OpenGL's directions
$OUT/test_tgl --random & PIDS="$PIDS $!"        # register code against stack code
for s in examples/tinygl/*.c; do                # against native C; damaged sources
    $OUT/test_tgl $s & PIDS="$PIDS $!"
done
$OUT/test_gpu examples/tinygl/*.c & PIDS="$PIDS $!"     # through drivers/vc/v3d.c
all
$OUT/bench_tgl --bench examples/tinygl/*.c
