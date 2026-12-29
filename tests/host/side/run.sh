#!/bin/sh
# The queue between a page's scripts and core 0 (lib/web/side.c): threads as cores, with ASan and TSan, then its steps
# replayed on the proved model (formal/side; needs lean, see check.sh).  Then side.c is broken on purpose in several
# ways: each has to be noticed.
#   tests/host/side/run.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/build/side/host
mkdir -p "$OUT"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -I$ROOT/include -I$ROOT/lib/web -include $HERE/side_hooks.h -pthread"
build() { c=$1; o=$2; shift 2; ${CC:-cc} $FLAGS "$@" "$c" "$HERE/test_side.c" -o "$OUT/$o"; }
quiet() { setarch -R true 2>/dev/null && setarch -R "$@" || "$@"; }      # TSan and random addresses do not agree on Linux

build "$ROOT/lib/web/side.c" asan -fsanitize=address,undefined
timeout 60 "$OUT/asan" 200
build "$ROOT/lib/web/side.c" small -fsanitize=address,undefined -DSIDE_SLOTS=4
timeout 60 "$OUT/small" 200
build "$ROOT/lib/web/side.c" tsan -fsanitize=thread -DSIDE_SLOTS=4
quiet timeout 60 "$OUT/tsan" 60

replay() { sh "$ROOT/formal/side/check.sh" side 4 "$1"; }
build "$ROOT/lib/web/side.c" traced -DSIDE_SLOTS=4 -DSIDE_TRACE
timeout 20 "$OUT/traced" 1 "$OUT/trace.txt"
rc=0; replay "$OUT/trace.txt" || rc=$?
[ $rc = 77 ] && { echo "SIDE TESTS PASSED, but not replayed on the model"; exit 0; }
[ $rc = 0 ]
timeout 20 "$OUT/traced" 5 "$OUT/trace.txt"         # the fifth has no core of its own
replay "$OUT/trace.txt"

broken() {      # what, sed command: must make a difference and be found
    sed "$2" "$ROOT/lib/web/side.c" > "$OUT/broken.c"
    if cmp -s "$OUT/broken.c" "$ROOT/lib/web/side.c"; then echo "broken: $1: nothing to break any more"; exit 1; fi
    build "$OUT/broken.c" broken -DSIDE_SLOTS=4 -DSIDE_TRACE -w
    build "$OUT/broken.c" brokent -DSIDE_SLOTS=4 -w -fsanitize=thread
    if timeout 5 "$OUT/broken" 1 "$OUT/broken.txt" > "$OUT/broken.log" 2>&1 && replay "$OUT/broken.txt" >> "$OUT/broken.log" 2>&1 &&
       quiet timeout 20 "$OUT/brokent" 30 >> "$OUT/broken.log" 2>&1; then
        echo "broken on purpose, not noticed: $1"; exit 1
    fi
    echo "noticed: $1: $(grep -v 'all allowed' "$OUT/broken.log" | grep -m1 -oE 'the model does.*|a race|data race|answered.*|took.*|test_side.c:.*' || echo 'it hangs')"
}
. "$HERE/broken.sh"
echo "SIDE TESTS PASSED"
