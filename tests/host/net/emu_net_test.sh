#!/bin/sh
# Emulator network self test (net/core/net_selftest.c, CZ_SELFTEST_NET):
#   1. plain QEMU: loopback TCP/UDP/ping/DNS tests + fake Ethernet device
#   2. czrun --net (libslirp): DHCP, ping 10.0.2.2, DNS, HTTP GET from a host
#      web server, echo server on guest :22 reached through the 2222 forward.
# Usage: tests/host/net/emu_net_test.sh   (exit 0 = both passed)
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
cd "$ROOT"
B=build/net/st
python3 tools/build.py -B $B -j4 -D CZ_SELFTEST_NET | grep -E "^OK|FAILED|LINK" || true
[ -f $B/kernel8.img ] || { echo "build failed"; exit 1; }

echo "== part 1: plain QEMU (loopback + fake netdev)"
python3 tools/emu/czrun.py -k $B/kernel8.img --no-pv --quiet --timeout 90 \
    --expect "NETTEST PASSED" || { echo "part 1 FAILED"; exit 1; }

echo "== part 2: czrun --net (libslirp)"
WWW=build/net/www
mkdir -p $WWW
echo "hello from host" > $WWW/index.html
python3 -m http.server 18080 --bind 127.0.0.1 --directory $WWW >/dev/null 2>&1 &
HTTP_PID=$!
trap 'kill $HTTP_PID 2>/dev/null' EXIT
sleep 1
LOG=build/net/emu_net_test.log
python3 tools/emu/czrun.py -k $B/kernel8.img --net --net-link-up --timeout 120 \
    --run 'wait echo server on :22 ready; host python3 tests/host/net/echo_client.py $SSH_PORT 300000; wait NETTEST (PASSED|FAILED)' \
    > $LOG 2>&1 || true
grep -E "nettest:|echo_client" $LOG || true
if grep -q "NETTEST PASSED" $LOG; then
    echo "emu net test: PASSED"
else
    echo "emu net test: FAILED (log: $LOG)"
    exit 1
fi
