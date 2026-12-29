#!/bin/sh
# Host unit tests for drivers/vc/v3d.c + gui/tinygl/gl_frontend.c (VideoCore IV
# V3D hardware 3D and the TinyGL "Option A" OpenGL 1.x frontend): a parsed BCL
# and RCL stream (every opcode, packet size, tile grid, bus-address alias,
# primitive mode/length, shader-record pointer, tile branch arithmetic, clear
# colours with the duplicated RGBA dword and 24-bit Z clear, and the store
# framing where the last-tile flag rides in the address bit Linux uses), the
# QPU Gouraud microcode (constant table cross-checked against the builder,
# signatures and write addresses from the MS layout), completion through
# BFC/RFC, the bounded timeout with the CTnCS reset, and TinyGL's matrices,
# viewport mapping, quad expansion, GL_LIGHT0 shading and near-plane clip.
# MMIO is replaced by mock_regs.c (-DCZ_V3D_HOST_TEST); no hardware here.
#   tests/host/v3d/run.sh [-v]
set -e
cd "$(dirname "$0")/../../.."
OUT=build/v3d-host/host
mkdir -p $OUT
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
SRC="tests/host/v3d/test_v3d.c tests/host/v3d/mock_regs.c tests/host/v3d/shim.c \
     drivers/vc/v3d.c drivers/vc/v3d_tex.c gui/tinygl/gl_frontend.c"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
       -DCZ_V3D_HOST_TEST -Iinclude -Idrivers/vc -Itests/host/v3d"

build() {
    $CC $FLAGS $1 $SRC -lm -o $OUT/$2
}

if build "$SANITIZE" test_v3d 2> $OUT/cc.log; then
    echo "== sanitizer pass: address + undefined (ASan/UBSan)"
elif build "" test_v3d 2> $OUT/cc-plain.log; then
    echo "(building without sanitizers)"
else
    cat $OUT/cc.log $OUT/cc-plain.log
    echo "V3D host build FAILED"
    exit 1
fi
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
$OUT/test_v3d "$@"

$CC $FLAGS $SANITIZE tests/host/v3d/test_qperf.c -lm -o $OUT/test_qperf
$OUT/test_qperf
$CC $FLAGS $SANITIZE tests/host/v3d/test_jit_cycles.c -lm -o $OUT/test_jit_cycles
$OUT/test_jit_cycles

$CC $FLAGS $SANITIZE tests/host/v3d/test_pingpong.c -lm -o $OUT/test_pingpong
$OUT/test_pingpong

# the DMA chain on a simulated board (V3D lists, SPI, LCD, PWM pacer)
$CC $FLAGS $SANITIZE tests/host/v3d/test_chain.c drivers/vc/v3d_chain.c drivers/vc/v3d_dma_chain.c -lm -o $OUT/test_chain
$OUT/test_chain "$@"

if cc -std=gnu11 -O1 -g -fsanitize=thread -Wno-tsan $FLAGS $SRC -lm \
       -o $OUT/test_v3d_tsan 2> $OUT/tsan.log; then
    echo "== sanitizer pass: thread (TSan)"
    if command -v setarch >/dev/null 2>&1; then
        setarch "$(uname -m)" -R $OUT/test_v3d_tsan "$@"
    else
        $OUT/test_v3d_tsan "$@"
    fi
fi
