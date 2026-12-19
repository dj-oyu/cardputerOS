#!/bin/sh
# Host unit tests for drivers/wifi: protocol layer, manager logic, PV backend.
# Usage: tests/host/wifi/run.sh [-v]
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
T="$ROOT/tests/host/wifi"
OUT="$ROOT/build/wifi/host-tests"
mkdir -p "$OUT"
CC=${CC:-cc}
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
if ! echo 'int main(void){return 0;}' | $CC $SAN -x c - -o "$OUT/.san" 2>/dev/null; then SAN=""; fi
CFLAGS="-std=gnu11 -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
 -Wno-missing-field-initializers -Werror=implicit-function-declaration $SAN \
 -I$ROOT/include -I$ROOT/drivers/wifi/cyw43 -include $T/host_shim.h"

build() {   # name sources...
    name=$1; shift
    $CC $CFLAGS -o "$OUT/$name" "$@" "$T/test_util.c"
}

build test_proto "$T/test_proto.c" "$ROOT/drivers/wifi/cyw43/cyw43_proto.c"
build test_manager "$T/test_manager.c"
build test_pv "$T/test_pv.c"

rc=0
for t in test_proto test_manager test_pv; do
    "$OUT/$t" "$@" || rc=1
done
[ $rc -eq 0 ] && echo "wifi host tests: PASS" || echo "wifi host tests: FAIL"
exit $rc
