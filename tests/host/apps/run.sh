#!/bin/sh
# Host unit tests for the apps' portable helpers (apps/about/ak_util.c and
# the file manager's tree operations apps/files/fops.c on a host directory).
set -e
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
OUT="${OUT:-$ROOT/build/apps/host}"
mkdir -p "$OUT"
CC="${CC:-cc}"
CFLAGS="-std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -g -O1 -fsanitize=address,undefined"
$CC $CFLAGS -DAK_HOST_TEST -I"$ROOT/include" -I"$ROOT/apps/about" \
    "$ROOT/tests/host/apps/test_appkit.c" "$ROOT/apps/about/ak_util.c" -o "$OUT/test_appkit"
$CC $CFLAGS -DAK_HOST_TEST -I"$ROOT/include" -I"$ROOT/apps/settings" \
    "$ROOT/tests/host/apps/test_infer.c" "$ROOT/apps/settings/infer_cfg.c" -o "$OUT/test_infer"
"$OUT/test_infer"
"$OUT/test_appkit"
if [ -f "$ROOT/tests/host/apps/test_fops.c" ]; then
    $CC $CFLAGS -DAK_HOST_TEST -I"$ROOT/include" -I"$ROOT/apps/about" -I"$ROOT/apps/files" \
        "$ROOT/tests/host/apps/test_fops.c" "$ROOT/apps/files/fops.c" "$ROOT/apps/about/ak_util.c" \
        -o "$OUT/test_fops"
    "$OUT/test_fops" "$OUT/fops_tmp"
fi
echo "apps host tests: OK"
