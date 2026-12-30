#!/bin/sh
# The renderer and compiler share the main TinyGL host shim.
set -eu
cd "$(dirname "$0")/../../.."
OUT=build/webgl-fragment-host
mkdir -p "$OUT"
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
case $(uname) in
    Darwin) EXTRA= ;;
    *) EXTRA="-D_GNU_SOURCE -Dstrlcpy=shim_strlcpy -include tests/host/tgl/shim.h" ;;
esac
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -ffp-contract=off -Iinclude"
$CC $FLAGS $SANITIZE $EXTRA -Ilib/tgl -Idrivers/vc \
    tests/host/webgl_fragment/test.c tests/host/tgl/shim.c \
    lib/tgl/shader.c lib/tgl/shader_tidy.c lib/tgl/shader_cpu.c \
    lib/tgl/shader_qpu.c lib/tgl/shader_fragment.c drivers/vc/v3d_tex.c -lm -o "$OUT/test"
"$OUT/test"
$CC $FLAGS $SANITIZE -Ilib/tgl -Idrivers/vc \
    tests/host/webgl_fragment/worker.c -lm -o "$OUT/worker"
"$OUT/worker"
