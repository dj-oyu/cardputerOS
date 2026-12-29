#!/bin/sh
# The deciding part of the scheduler (kernel/core/runq.h) against its specification (formal/side/Sched.lean; needs lean, see
# check.sh): random calls with ASan and UBSan, every step replayed.  Then runq.h is broken on purpose in several ways: each
# has to be noticed.
#   tests/host/sched/run.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/build/sched/host
rm -rf "$OUT"
mkdir -p "$OUT"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -I$ROOT/include -fsanitize=address,undefined -fno-sanitize-recover=all"

${CC:-cc} $FLAGS "$HERE/test_sched.c" -o "$OUT/right"
for s in 1 2 3 4 5 6 7; do
    timeout 20 "$OUT/right" $s 2500 > "$OUT/right-$s.txt" || { tail -n 4 "$OUT/right-$s.txt"; exit 1; }
done
timeout 20 "$OUT/right" chain > "$OUT/right-chain.txt"

# what, sed command: must make a difference.  Built and run at the same time; a crash or a loop without end is noticed too
n=0
broken() {
    n=$((n + 1))
    d=$OUT/broken-$n
    mkdir -p "$d"
    echo "$1" > "$d/what"
    sed "$2" "$ROOT/kernel/core/runq.h" > "$d/runq.h"
    if cmp -s "$d/runq.h" "$ROOT/kernel/core/runq.h"; then echo "broken: $1: nothing to break any more"; exit 1; fi
    sed "s|\"../../../kernel/core/runq.h\"|\"$d/runq.h\"|" "$HERE/test_sched.c" > "$d/test.c"
    (${CC:-cc} $FLAGS -w "$d/test.c" -o "$d/test" 2> "$d/err" || { echo "does not compile" > "$d/bad"; exit 0; }
     for s in 1 2 3 4; do timeout 5 "$d/test" $s 1000 2>> "$d/err" | head -n 8000 > "$d/$s.txt"; done
     timeout 5 "$d/test" chain 2>> "$d/err" | head -n 8000 > "$d/5.txt"
     timeout 5 "$d/test" 1 1000 > /dev/null 2>&1 || echo crashed > "$d/crashed") &
}
. "$HERE/broken.sh"
wait

# one replay for all: the answers come in the order of the parts
for f in "$OUT"/right-*.txt; do cat "$f"; echo "--"; done > "$OUT/all.txt"
i=0
while [ $i -lt $n ]; do
    i=$((i + 1))
    if [ -f "$OUT/broken-$i/bad" ]; then echo "broken: $(cat "$OUT/broken-$i/what"): does not compile"; exit 1; fi
    for s in 1 2 3 4 5; do cat "$OUT/broken-$i/$s.txt"; echo "--"; done
done >> "$OUT/all.txt"
echo "boot t0 1" >> "$OUT/all.txt"
rc=0
sh "$ROOT/formal/side/check.sh" sched "$OUT/all.txt" > "$OUT/said.txt" 2>&1 || rc=$?
[ $rc = 77 ] && { echo "SCHED TESTS PASSED, but not replayed on the specification"; exit 0; }
[ "$(wc -l < "$OUT/said.txt")" = $((8 + 5 * n + 1)) ] || { cat "$OUT/said.txt"; exit 1; }
if head -n 8 "$OUT/said.txt" | grep -v "all allowed"; then exit 1; fi
echo "$(cat "$OUT"/right-*.txt | wc -l) steps as specified"
i=0
while [ $i -lt $n ]; do
    i=$((i + 1))
    what=$(cat "$OUT/broken-$i/what")
    how=$(sed -n "$((8 + 5 * i - 4)),$((8 + 5 * i))p" "$OUT/said.txt" | grep -v "all allowed" | head -n 1)
    [ -n "$how" ] || { [ -f "$OUT/broken-$i/crashed" ] && how="it crashes or hangs"; } || { echo "broken on purpose, not noticed: $what"; exit 1; }
    echo "noticed: $what: $how"
done
echo "SCHED TESTS PASSED"
