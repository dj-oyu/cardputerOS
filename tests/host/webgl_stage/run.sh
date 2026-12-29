#!/bin/sh
# The renderer and compiler share the main TinyGL host shim.
set -eu
cd "$(dirname "$0")/../../.."
OUT=build/webgl-stage-host
mkdir -p "$OUT"
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
case $(uname) in
    Darwin) EXTRA= ;;
    *) EXTRA="-D_GNU_SOURCE -Dstrlcpy=shim_strlcpy -include tests/host/tgl/shim.h" ;;
esac
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -ffp-contract=off -Iinclude"
$CC $FLAGS $SANITIZE tests/host/webgl_stage/coverage.c -o "$OUT/coverage"
"$OUT/coverage"
$CC $FLAGS $SANITIZE -Wno-unused-function tests/host/webgl_stage/float.c -o "$OUT/float"
"$OUT/float"
$CC $FLAGS $SANITIZE $EXTRA -DSL_CACHE_TEST -Ilib/tgl -Idrivers/vc \
    tests/host/webgl_stage/stages.c tests/host/tgl/shim.c \
    lib/tgl/shader.c lib/tgl/shader_tidy.c lib/tgl/shader_cpu.c \
    lib/tgl/shader_qpu.c drivers/vc/v3d_tex.c -lm -o "$OUT/stages"
"$OUT/stages"
