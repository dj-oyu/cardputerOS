#!/bin/sh
# The proofs about a page's scripts on a core of their own (docs/modules/web.md, "Scripts on a core of their own").
#   sh formal/side/check.sh                    checks every proof
#   sh formal/side/check.sh side N FILE        replays a trace on the models (Replay.lean)
#   sh formal/side/check.sh groups FILE
#   sh formal/side/check.sh queue FILE
#   sh formal/side/check.sh sched FILE
# LEAN names the program lean, and it has to be there (CI: nothing is skipped); otherwise PATH or tools/cache/lean-*/bin.
# Ends with 77 if there is none.
# A proof is checked again only when it or one that it builds on has changed (build/formal-side; may be cached).  Each starts as
# soon as what it imports is proved, LEAN_JOBS at a time (one for each core, 8 at most).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
VERSION=4.37.1
[ -z "$LEAN" ] || case $("$LEAN" --version 2>/dev/null || true) in
*"version $VERSION,"*) ;;
*) echo "formal/side: LEAN=$LEAN is not lean $VERSION"; exit 1 ;;
esac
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

T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

# A line for each file, the start of the longest chain first: NAME;what it imports;1 if it is proved already.  NAME.ok has the sums
# of all that the proof rests on.
have=$(ls ./*.ok ./*.olean 2>/dev/null || true)
plan=$( (cd "$HERE" && cksum ./*.lean) | awk -v version=$VERSION -v dir="$T" '
    function name(f) { sub(/.*\//, "", f); sub(/\.(ok|o?lean)$/, "", f); return f }
    function visit(m,    i, n, a) {            # what m rests on, itself too, into rest
        if (m in seen) return
        seen[m] = 1
        n = split(imports[m], a, " ")
        for (i = 1; i <= n; i++) if (a[i] in sum) visit(a[i])
        rest = rest " " m "=" sum[m]
    }
    function way(m,    k, n) {                      # how much text the longest chain from m on has: about how long it takes
        if (m in ways) return ways[m]
        ways[m] = n = 0
        for (k = 1; k <= count; k++) if (index(imports[order[k]] " ", " " m " ") && way(order[k]) > n) n = ways[order[k]]
        return ways[m] = n + size[m]
    }
    { sub(/\r$/, "") }
    NR == FNR { m = name($0); if (m != "Replay") { sum[m] = $1 "." $2; size[m] = $2; order[++count] = m } next }
    FILENAME ~ /\.ok$/ { was[name(FILENAME)] = $0; next }
    FILENAME ~ /\.olean$/ { there[name(FILENAME)] = 1; nextfile }
    /^import / { m = name(FILENAME); imports[m] = imports[m] " " $2; next }
    /^(\/-!|namespace )/ { nextfile }                # imports come first
    END {
        for (k = 1; k <= count; k++) { split("", seen); rest = version; visit(order[k]); key[order[k]] = rest }
        for (n = 1; n <= count; n++) {
            m = ""
            for (k = 1; k <= count; k++) if (!(order[k] in out) && (m == "" || way(order[k]) > way(m))) m = order[k]
            out[m] = 1
            ok = (m in there) && was[m] == key[m]
            if (!ok) { print key[m] > (dir "/" m ".key"); close(dir "/" m ".key") }
            print m ";" imports[m] ";" ok
        }
    }' - "$HERE"/*.lean $have)

put() { cmp -s "$1" "$2" || { cp "$1" "$2.$$" && mv -f "$2.$$" "$2"; }; }        # another check.sh may be reading it

prove() {                       # what it says is in $T/NAME if something is wrong
    put "$HERE/$1.lean" $1.lean
    rc=0
    "$l" -o $1.$$.olean $1.lean > $1.$$.txt 2>&1 || rc=$?
    [ $rc = 0 ] && [ -f $1.$$.olean ] || cat $1.$$.txt > "$T/$1"
    audit $1.lean $1.$$.txt >> "$T/$1"
    if [ -s "$T/$1" ]; then rm -f $1.$$.*; return 1; fi
    rm -f $1.ok
    mv -f $1.$$.olean $1.olean && mv -f $1.$$.txt $1.txt && cp "$T/$1.key" $1.ok
}

proved=" " left= bad= busy=0
while IFS=';' read -r m imports ok; do
    if [ "$ok" = 1 ]; then proved="$proved$m "; continue; fi
    left="$left $m"
    eval "imports_$m=\$imports"
done <<EOF
$plan
EOF
[ "$proved$left" != " " ] || { echo "formal/side: no proofs found"; exit 1; }
jobs=${LEAN_JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
[ "$jobs" -le 8 ] || jobs=8
[ -z "$left" ] || { mkfifo "$T/done"; exec 3<>"$T/done"; }
while [ -n "$left" ]; do
    later=
    for m in $left; do
        eval "imports=\$imports_$m"
        ready=1
        for i in $imports; do
            [ ! -f "$HERE/$i.lean" ] || case $proved in *" $i "*) ;; *) ready= ;; esac
        done
        if [ -n "$ready" ] && [ $busy -lt "$jobs" ]; then
            busy=$((busy + 1))
            [ -z "$LEAN_TIMES" ] || echo "$(date +%s.%N | cut -c7-12) start $m" >&2
            (if prove $m; then echo "ok $m"; else echo "bad $m"; fi >&3) &
        else
            later="$later $m"
        fi
    done
    left=$later
    [ $busy -gt 0 ] || break    # what is left rests on something that failed, or on itself
    while :; do
        read -r how m <&3
        [ -z "$LEAN_TIMES" ] || echo "$(date +%s.%N | cut -c7-12) $how $m" >&2
        busy=$((busy - 1))
        if [ $how = ok ]; then proved="$proved$m "; else bad="$bad $m"; fi
        [ -z "$left" ] && [ $busy -gt 0 ] || break
    done
done
if [ -n "$bad$left" ]; then
    for m in $bad; do cat "$T/$m"; done
    echo "formal/side: FAILED${bad}${left:+ (not checked:$left)}"
    exit 1
fi
[ $# = 0 ] && { echo "FORMAL_SIDE_OK"; exit 0; }
put "$HERE/Replay.lean" Replay.lean
set +e
if [ "$1" = side ]; then "$l" --run Replay.lean side "$2" trace-$$.txt; else "$l" --run Replay.lean "$1" trace-$$.txt; fi
rc=$?
rm -f trace-$$.txt
exit $rc
