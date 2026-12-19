#!/bin/sh
# Host unit tests for gui/gfx (clipping, dirty rectangles, present, text).
# Usage: tests/host/gui/run.sh            (from anywhere)
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
OUT="$ROOT/build/host/gui"
mkdir -p "$OUT"
CC=${CC:-cc}
$CC -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -Wno-missing-field-initializers -fsanitize=address,undefined \
    -I"$ROOT/include" \
    "$ROOT/tests/host/gui/test_gfx.c" \
    "$ROOT/gui/gfx/gfx.c" "$ROOT/gui/gfx/text.c" \
    "$ROOT/gui/gfx/fonts/font_5x7.c" "$ROOT/gui/gfx/fonts/font_6x8.c" \
    "$ROOT/gui/gfx/fonts/font_8x16.c" "$ROOT/gui/gfx/fonts/font_spleen16.c" \
    "$ROOT/gui/gfx/fonts/font_ja12.c" \
    "$ROOT/lib/libc/utf8.c" \
    -o "$OUT/test_gfx"
"$OUT/test_gfx"
