#!/bin/sh
# The proofs about a page's scripts on a core of their own (docs/modules/web.md, "Scripts on a core of their own").
#   sh formal/side/check.sh                    checks every proof
#   sh formal/side/check.sh side N FILE        replays a trace on the models (Replay.lean)
#   sh formal/side/check.sh groups FILE
# LEAN names the program lean; otherwise PATH or tools/cache/lean-*/bin.  Ends with 77 if there is none.
# A proof is checked again only when it or one that it builds on has changed.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
VERSION=4.37.1
for l in "$LEAN" "$(command -v lean || true)" "$ROOT"/tools/cache/lean-*/bin/lean "$ROOT"/tools/cache/lean-*/bin/lean.exe; do
    [ -n "$l" ] && [ -x "$l" ] && break
    l=
done
if [ -z "$l" ]; then
    echo "formal/side: no lean $VERSION here (LEAN=...)" >&2
    exit 77
fi
OUT=$ROOT/build/formal-side
mkdir -p "$OUT"
[ $# = 0 ] || { [ $# = 3 ] && cp "$3" "$OUT/trace-$$.txt" || cp "$2" "$OUT/trace-$$.txt"; }
cd "$OUT"                       # relative paths: lean may be a Windows program under WSL
export LEAN_PATH=. WSLENV="LEAN_PATH:$WSLENV"
again=
for m in Model Safety Results Counter Ring Weak Dom DomSafety DomCounter Join JoinResults Bell Dma Icache Own Shared Time; do
    if [ -n "$again" ] || [ ! -f $m.olean ] || ! cmp -s "$HERE/$m.lean" $m.lean; then
        cp "$HERE/$m.lean" $m.lean
        rm -f $m.olean
        "$l" -o $m.olean $m.lean > $m.txt 2>&1 || { cat $m.txt; echo "formal/side/$m.lean: FAILED"; exit 1; }
        if grep -E "sorry|sorryAx" $m.txt $m.lean; then echo "formal/side/$m.lean: not proved"; exit 1; fi
        again=1
    fi
done
[ $# = 0 ] && { echo "FORMAL_SIDE_OK"; exit 0; }
cp "$HERE/Replay.lean" Replay.lean
set +e
if [ "$1" = side ]; then "$l" --run Replay.lean side "$2" trace-$$.txt; else "$l" --run Replay.lean groups trace-$$.txt; fi
rc=$?
rm -f trace-$$.txt
exit $rc
