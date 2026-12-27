#!/bin/sh
# Host unit test of the Files viewer's text pager (apps/files/pager.c) with
# ASan/UBSan: against a plain wrap of the whole text, on files that shrink or
# fail, and on a 4 GiB file that is made up as it is read.
set -e
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
OUT="${OUT:-$ROOT/build/files/host}"
mkdir -p "$OUT"
CC="${CC:-cc}"
$CC -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -g -O1 -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -DAK_HOST_TEST -I"$ROOT/include" -I"$ROOT/apps/about" -I"$ROOT/apps/files" \
    "$ROOT/tests/host/files/test_pager.c" "$ROOT/apps/files/pager.c" "$ROOT/apps/about/ak_util.c" -o "$OUT/test_pager"
"$OUT/test_pager"
