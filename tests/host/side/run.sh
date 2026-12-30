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

n=0
rm -rf "$OUT"/broken*
broken() {      # what, sed command: must make a difference and be found.  All at the same time
    n=$((n + 1))
    d=$OUT/broken-$n
    mkdir -p "$d"
    echo "$1" > "$d/what"
    sed "$2" "$ROOT/lib/web/side.c" > "$d/side.c"
    if cmp -s "$d/side.c" "$ROOT/lib/web/side.c"; then echo "broken: $1: nothing to break any more"; exit 1; fi
    (build "$d/side.c" broken-$n/plain -DSIDE_SLOTS=4 -DSIDE_TRACE -w && build "$d/side.c" broken-$n/tsan -DSIDE_SLOTS=4 -w -fsanitize=thread ||
         { echo "does not compile" > "$d/bad"; exit 0; }
     if timeout 15 "$d/plain" 1 "$d/trace.txt" > "$d/log" 2>&1 && replay "$d/trace.txt" >> "$d/log" 2>&1 &&
        quiet timeout 20 "$d/tsan" 30 >> "$d/log" 2>&1; then
         echo "not noticed" > "$d/bad"
     fi) &
}
. "$HERE/broken.sh"
wait
i=0
while [ $i -lt $n ]; do
    i=$((i + 1))
    d=$OUT/broken-$i
    [ ! -f "$d/bad" ] || { echo "broken on purpose: $(cat "$d/what"): $(cat "$d/bad")"; exit 1; }
    echo "noticed: $(cat "$d/what"): $(grep -v 'all allowed' "$d/log" | grep -m1 -oE 'the model does.*|a race|data race|answered.*|took.*|test_side.c:.*' || echo 'it hangs')"
done
echo "SIDE TESTS PASSED"
