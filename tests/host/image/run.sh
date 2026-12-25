#!/bin/sh
# Host unit tests for lib/image: JPEG (baseline, progressive, grey), PNG (RGB, RGBA,
# palette, 16-bit grey, interlaced), BMP and GIF decoding through stb_image, scaling
# against PIL's box filter, damaged input under ASan/UBSan, the size limit.
# Needs: cc, python3 with PIL.   Usage: tests/host/image/run.sh
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
OUT="$ROOT/build/host/image"
mkdir -p "$OUT"
CC=${CC:-cc}
if [ ! -f "$OUT/pics/huge.png" ] || [ "$ROOT/tests/host/image/gen.py" -nt "$OUT/pics/huge.png" ]; then
    python3 "$ROOT/tests/host/image/gen.py" "$OUT/pics"
fi
$CC -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined -DCZ_HOST_TEST \
    -I"$ROOT/include" -I"$ROOT/third_party/stb_image" \
    "$ROOT/tests/host/image/test_image.c" "$ROOT/lib/image/image.c" -o "$OUT/test_image"
"$OUT/test_image" "$OUT/pics"
echo "ALL IMAGE HOST TESTS PASSED"
