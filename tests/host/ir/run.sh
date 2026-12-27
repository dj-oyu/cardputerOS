#!/bin/sh
# Host unit tests for drivers/ir (the portable part: ir_codec.c, ir_file.c,
# ir_plan.c, ir_ac.c): protocols, learning from captures, .ir files, carrier plan.
# Usage: tests/host/ir/run.sh      (from anywhere; uses the host cc)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/build/ir/host
mkdir -p "$OUT"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$ROOT/include" -I"$ROOT/drivers/ir" \
    "$ROOT/drivers/ir/ir_codec.c" "$ROOT/drivers/ir/ir_file.c" "$ROOT/drivers/ir/ir_plan.c" \
    "$ROOT/drivers/ir/ir_ac.c" \
    "$HERE/test_ir.c" -o "$OUT/test_ir"
"$OUT/test_ir"
