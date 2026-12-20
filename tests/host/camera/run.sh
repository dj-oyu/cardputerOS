#!/bin/sh
# Host unit tests for drivers/camera (the portable software ISP, isp.c):
# output sizes, demosaicing (box + bilinear, all four Bayer orders), black
# level, gamma, flips, statistics, auto white balance and auto exposure.
# Usage: tests/host/camera/run.sh      (from anywhere; uses the host cc)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/build/camera/host
mkdir -p "$OUT"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$ROOT/include" -I"$ROOT/drivers/camera" \
    "$ROOT/drivers/camera/isp.c" "$HERE/test_camera.c" -lm -o "$OUT/test_camera"
"$OUT/test_camera"
