#!/bin/sh
# Host unit tests for services/usb (UDC dispatcher, gadget core, mass storage)
# against a packet-level fake UDC and a RAM disk.  The emulator path (PV UDC
# + tools/emu/usbhost.py) is tested by tests/integration/test_usb.py.
#   tests/host/usb/run.sh [-v]
set -e
cd "$(dirname "$0")/../../.."
OUT=build/usb-core/host
mkdir -p $OUT
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
build() {
    $CC -std=gnu11 -O1 -g $1 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers \
        -Iinclude -Iservices/usb -Itests/host/usb \
        tests/host/usb/test_usb.c tests/host/usb/fake_udc.c tests/host/usb/shim.c \
        services/usb/udc.c services/usb/gadget.c services/usb/msc.c \
        -o $OUT/test_usb
}
build "$SANITIZE" 2> $OUT/cc.log || { cat $OUT/cc.log >&2; echo "(building without sanitizers)"; build ""; }
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
$OUT/test_usb "$@"
