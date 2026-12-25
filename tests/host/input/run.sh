#!/bin/sh
# Host unit tests for drivers/input:
#   test_kbd      portable keyboard core (keymaps, Sym/Shift/Fn FSM, Unicode, repeat)
#   test_tca8418  TCA8418 driver against a fake chip (reset, setup, IRQ/FIFO, overflow)
#   test_hidkbd   external (USB) keyboards: HID usages, US / JIS layouts, locks, keypad, repeat
# Usage: tests/host/input/run.sh            (from anywhere)
# QEMU end-to-end test: see tests/host/input/qemu_kbd_test.py
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
OUT=${OUT:-$ROOT/build/input/host}
CC=${HOSTCC:-cc}
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -fsanitize=address,undefined"
mkdir -p "$OUT"
$CC $CFLAGS -I"$ROOT/include" -I"$ROOT/drivers/input" \
    "$ROOT/drivers/input/kbd_core.c" "$ROOT/tests/host/input/test_kbd.c" -o "$OUT/test_kbd"
$CC $CFLAGS -I"$ROOT/include" -I"$ROOT/drivers/input" \
    "$ROOT/drivers/input/tca8418.c" "$ROOT/tests/host/input/test_tca8418.c" -o "$OUT/test_tca8418"
$CC $CFLAGS -I"$ROOT/include" -I"$ROOT/drivers/input" \
    "$ROOT/drivers/input/hidkbd.c" "$ROOT/drivers/input/kbd_core.c" "$ROOT/tests/host/input/test_hidkbd.c" \
    -o "$OUT/test_hidkbd"
echo "== test_kbd";     "$OUT/test_kbd"
echo "== test_tca8418"; "$OUT/test_tca8418"
echo "== test_hidkbd";  "$OUT/test_hidkbd"
