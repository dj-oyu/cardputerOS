#!/bin/sh
# Host unit tests for net/core (portable helpers + PV ring framing).
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
OUT=${OUT:-$ROOT/build/net/host}
mkdir -p "$OUT"
cc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined \
   -I"$ROOT/include" -I"$ROOT/net/core" \
   "$ROOT/tests/host/net/test_net.c" "$ROOT/net/core/net_util.c" -o "$OUT/test_net"
"$OUT/test_net"
