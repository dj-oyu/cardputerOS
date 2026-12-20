#!/bin/sh
# Host unit tests for drivers/imu (the portable part, imu_math.c): axis
# mapping, BMI270 unit conversion, BMM150 trim parsing + compensation, tilt
# and tilt-compensated heading.
# Usage: tests/host/imu/run.sh      (from anywhere; uses the host cc)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/build/imu/host
mkdir -p "$OUT"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$ROOT/include" -I"$ROOT/drivers/imu" \
    "$ROOT/drivers/imu/imu_math.c" "$HERE/test_imu.c" -lm -o "$OUT/test_imu"
"$OUT/test_imu"
