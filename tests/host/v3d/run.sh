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
     drivers/vc/v3d.c drivers/vc/profile.c gui/tinygl/gl_frontend.c \
     apps/v3d_lab/geometry.c apps/v3d_lab/probes.c apps/v3d_lab/motion.c \
     apps/v3d_lab/precision.c apps/v3d_lab/topology.c apps/v3d_lab/scenes.c \
     apps/qpu_lab/program.c apps/qpu_lab/math_ops.c apps/qpu_lab/image.c apps/qpu_lab/dsp.c"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
       -DCZ_V3D_HOST_TEST -Iinclude -Iapps -Iapps/v3d_lab -Idrivers/vc -Itests/host/v3d"

build() {
    $CC $FLAGS $1 $SRC -lm -o $OUT/$2
}

if build "$SANITIZE" test_v3d 2> $OUT/cc.log; then
    echo "== sanitizer pass: address + undefined (ASan/UBSan)"
elif build "" test_v3d; then
    echo "(building without sanitizers)"
fi
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
$OUT/test_v3d "$@"

if cc -std=gnu11 -O1 -g -fsanitize=thread -Wno-tsan $FLAGS $SRC -lm \
       -o $OUT/test_v3d_tsan 2> $OUT/tsan.log; then
    echo "== sanitizer pass: thread (TSan)"
    if command -v setarch >/dev/null 2>&1; then
        setarch "$(uname -m)" -R $OUT/test_v3d_tsan "$@"
    else
        $OUT/test_v3d_tsan "$@"
    fi
fi
