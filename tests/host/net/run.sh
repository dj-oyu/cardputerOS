#!/bin/sh
# Host unit tests for net/core (portable helpers + PV ring framing).
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
OUT=${OUT:-$ROOT/build/net/host}
mkdir -p "$OUT"
cc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined \
   -I"$ROOT/include" -I"$ROOT/net/core" -I"$ROOT/third_party/monocypher" -I"$ROOT/third_party/bearssl/inc" \
   "$ROOT/tests/host/net/test_net.c" "$ROOT/net/core/net_util.c" "$ROOT/net/core/net_addr.c" \
   "$ROOT/lib/crypto/hmac.c" "$ROOT/lib/crypto/sha256.c" "$ROOT/lib/crypto/sha512.c" "$ROOT/lib/crypto/util.c" -o "$OUT/test_net"
"$OUT/test_net"
