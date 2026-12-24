#!/bin/sh
# Host unit tests for drivers/hdmi (the portable part, hdmi_mode.c): the
# choice of a mode from a monitor's EDID.
# Usage: tests/host/hdmi/run.sh      (from anywhere; uses the host cc)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/build/hdmi/host
mkdir -p "$OUT"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-sign-compare \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$ROOT/include" "$ROOT/drivers/hdmi/hdmi_mode.c" "$HERE/test_hdmi_mode.c" -o "$OUT/test_hdmi_mode"
"$OUT/test_hdmi_mode"
