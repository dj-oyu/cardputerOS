#!/bin/sh
# Host tests of net/tls (TLS 1.3, HTTP, inflate) with ASan/UBSan; see docs/modules/tls.md.
# Needs openssl (3.x or newer) and python3.  Nothing leaves the loopback interface.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${CZ_TEST_OUT:-$(cd "$HERE/../../.." && pwd)/build/tls/host}
export CZ_TEST_OUT="$OUT"
sh "$HERE/build.sh"
"$OUT/test_tls13" "$OUT/pki"
"$OUT/test_inflate"
python3 -I "$HERE/interop.py" "$OUT"
