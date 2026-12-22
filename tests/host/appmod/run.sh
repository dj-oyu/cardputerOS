#!/bin/sh
# Host tests for .app packages (services/appmod/czapp.c): checking and linking,
# with damaged packages under ASan/UBSan.
#   sh tests/host/appmod/run.sh [FILE.app ...]    (also checks these packages)
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
OUT=${CZ_TEST_OUT:-$ROOT/build/appmod-host}
mkdir -p "$OUT"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror ${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined} \
    -I"$ROOT/include" -I"$ROOT/services/appmod" "$ROOT/services/appmod/czapp.c" "$ROOT/tests/host/appmod/test_czapp.c" \
    -o "$OUT/test_czapp"
"$OUT/test_czapp" "$@"
