#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
OUT=build/vsnative
mkdir -p "$OUT"
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
case $(uname) in
    Darwin) EXTRA= ;;
    *) EXTRA="-D_GNU_SOURCE -Dstrlcpy=shim_strlcpy -include tests/host/tgl/shim.h" ;;
esac
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -ffp-contract=off -Iinclude -Ilib/tgl -Idrivers/vc $EXTRA $SANITIZE \
    tests/host/vsnative/test.c tests/host/tgl/shim.c lib/tgl/shader.c \
    lib/tgl/shader_tidy.c lib/tgl/shader_cpu.c lib/tgl/shader_qpu.c \
    lib/tgl/shader_vertex.c drivers/vc/v3d_tex.c -lm -o "$OUT/test"
"$OUT/test"
