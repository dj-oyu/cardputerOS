#!/bin/sh
# Host tests for fail-safe OS updates (services/update incl. the online index, tools/mkupdate.py,
# tools/usbupdate.py, tools/emu/czfw.py).  macOS clang or Linux gcc + python3.
#   tests/host/update/run.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${CZ_TEST_OUT:-$ROOT/build/update-host}
mkdir -p "$OUT"
CC=${CC:-cc}
CFLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -I$ROOT/include -I$ROOT/services/update"
[ "$(uname)" = Darwin ] || CFLAGS="$CFLAGS -fsanitize=address,undefined -Wno-restrict -Wno-unknown-warning-option"   # gcc, wrong about snprintf
$CC $CFLAGS "$ROOT/services/update/upd_core.c" "$ROOT/services/update/ota_index.c" "$ROOT/lib/crypto/sha256.c" "$ROOT/lib/crypto/util.c" "$HERE/test_update.c" \
    -o "$OUT/test_update"
echo "-- upd_core (C)"
"$OUT/test_update"
echo "-- tools (python): mkupdate (+ --index) / mkimage os.txt / usbupdate / czfw config parser"
python3 -I "$HERE/test_tools.py" "$OUT/test_update" "$OUT"
