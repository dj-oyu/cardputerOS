#!/bin/sh
# Display driver tests.
#   1. host unit test of the ST7789V driver (mock SPI/GPIO/DMA/PWM + mock kernel)
#   2. emulator test of the PV backend and the boot splash (needs qemu-system-aarch64;
#      skipped with --host-only)
# Usage: tests/host/display/run.sh [--host-only]
set -e
cd "$(dirname "$0")/../../.."
OUT=build/display/host
mkdir -p "$OUT"
CC=${CC:-cc}
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
echo "== host unit test: drivers/display/st7789.c =="
$CC -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -Wno-missing-field-initializers $SAN -DCZ_HOST_TEST \
    -Iinclude -Idrivers/display -Itests/host/display \
    drivers/display/st7789.c drivers/display/splash.c kernel/hal/hal.c \
    tests/host/display/mock_kernel.c tests/host/display/mock_hw.c tests/host/display/test_st7789.c \
    -o "$OUT/test_st7789" -lpthread
"$OUT/test_st7789"

if [ "$1" = "--host-only" ]; then
    exit 0
fi
if ! command -v qemu-system-aarch64 >/dev/null 2>&1; then
    echo "(qemu-system-aarch64 not found: skipping the emulator test)"
    exit 0
fi
echo "== emulator test: PV display backend + splash =="
# leave the UI out so nothing else draws while the self test checks frame_seq/dirty rects
SKIP=$(python3 tools/build.py --list | awk '{print $1}' | grep -E '^(gui|apps|services)/' | paste -sd, -)
python3 tools/build.py -B build/display/selftest -j4 -D CZ_SELFTEST_DISPLAY --skip "$SKIP" | grep -v '^UNRESOLVED' || true
python3 tests/host/display/pv_test.py -k build/display/selftest/kernel8.img -o build/display
