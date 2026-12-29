#!/bin/sh
# The proofs about a page's scripts on a core of their own (docs/modules/web.md, "Scripts on a core of their own").
#   sh formal/side/check.sh                    checks every proof
#   sh formal/side/check.sh side N FILE        replays a trace on the models (Replay.lean)
#   sh formal/side/check.sh groups FILE
#   sh formal/side/check.sh queue FILE
#   sh formal/side/check.sh sched FILE
# LEAN names the program lean, and it has to be there (CI: nothing is skipped); otherwise PATH or tools/cache/lean-*/bin.
# Ends with 77 if there is none.
# A proof is checked again only when it or one that it builds on may have changed (build/formal-side; may be cached).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
VERSION=4.37.1
# What a file imports is in a row above its own.  The files of a row are checked at the same time.
ROWS="Model Trip Ring Dom Bell Dma Icache Own Shared Time Sched
Safety Counter Jobs Weak DomSafety DomCounter SchedSafety
Results Wait SchedLock SchedNow
Join WaitResults
JoinResults WaitCounter"
if [ -n "$LEAN" ] && ! "$LEAN" --version 2>/dev/null | grep -qF "version $VERSION,"; then
    echo "formal/side: LEAN=$LEAN is not lean $VERSION"
    exit 1
fi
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

# Prints what is wrong with proofs that lean took: something left open, or taken for granted besides Lean's own three axioms
# (lean breaks a long list of them into lines).
audit() {
    awk '
        /(^|[^A-Za-z_])sorry(Ax)?([^A-Za-z_]|$)/ { print FILENAME ": " $0; next }
        /depends on axioms: \[/ { list = 1; sub(/.*\[/, "") }
        list {
            if (/\]/) { list = 0; sub(/\].*/, "") }
            n = split($0, a, /[ ,]+/)
            for (i = 1; i <= n; i++)
                if (a[i] !~ /^(propext|Classical\.choice|Quot\.sound|)$/) print FILENAME ": the axiom " a[i]
        }' "$@"
}

sums=$(cd "$HERE" && cksum $(for m in $ROWS; do echo $m.lean; done))     # one program for all: each takes long on Windows
again=
while read -r row; do
    todo= new= old=             # FILE.ok has the sum of the text that was proved
    for m in $row; do
        sum=${sums%% $m.lean*}
        sum=${sum##*lean?}
        was=
        [ ! -f $m.ok ] || [ ! -f $m.olean ] || read -r was < $m.ok || true
        if [ -n "$again" ] || [ "$was" != "$sum" ]; then
            todo="$todo $m" new="$new $m.lean" old="$old $m.ok $m.olean"
        fi
    done
    [ -n "$todo" ] || continue
    rm -f $old
    (cd "$HERE" && cp $new "$OUT")
    for m in $todo; do "$l" -o $m.olean $m.lean > $m.txt 2>&1 & done
    wait
    bad=
    for m in $todo; do
        [ -f $m.olean ] || { cat $m.txt; bad="$bad $m"; }
    done
    said=$(audit $new $(for m in $todo; do echo $m.txt; done))
    [ -z "$bad$said" ] || { echo "$said"; echo "formal/side: FAILED$bad"; exit 1; }
    for m in $todo; do
        sum=${sums%% $m.lean*}
        echo "${sum##*lean?}" > $m.ok
    done
    again=1
done <<EOF
$ROWS
EOF
[ $# = 0 ] && { echo "FORMAL_SIDE_OK"; exit 0; }
cp "$HERE/Replay.lean" Replay.lean
set +e
if [ "$1" = side ]; then "$l" --run Replay.lean side "$2" trace-$$.txt; else "$l" --run Replay.lean "$1" trace-$$.txt; fi
rc=$?
rm -f trace-$$.txt
exit $rc
