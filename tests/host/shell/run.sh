#!/bin/sh
# Shell module tests.
#   tests/host/shell/run.sh               host unit tests + all emulator scripts
#   tests/host/shell/run.sh host          host unit tests only (tokenizer, line editor, ...)
#   tests/host/shell/run.sh emu [NAME..]  emulator scripts only (tests/host/shell/NAME.czs)
# Environment:
#   KERNEL=build/shell/kernel8.img   kernel to test (built with tools/build.py -B build/shell)
#   BUILD=1                          rebuild the kernel first
#   VERBOSE=1                        print the full serial log of every script
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT="$ROOT/build/shell/tests"
KERNEL=${KERNEL:-$ROOT/build/shell/kernel8.img}
mkdir -p "$OUT"
cd "$ROOT" || exit 1
fail=0

run_host() {
    echo "== host unit tests"
    cc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Wno-unused-parameter -I include \
        -o "$OUT/test_core" tests/host/shell/test_core.c services/shell/sh_ledit.c services/shell/sh_parse.c \
        || { echo "FAIL: host build"; fail=1; return; }
    if "$OUT/test_core"; then echo "PASS: host unit tests"; else echo "FAIL: host unit tests"; fail=1; fi
}

run_emu() {
    if [ "${BUILD:-0}" = 1 ]; then
        python3 tools/build.py -B build/shell -j4 | tail -1
    fi
    [ -f "$KERNEL" ] || { echo "FAIL: no kernel at $KERNEL (BUILD=1 to build)"; fail=1; return; }
    if [ $# -eq 0 ]; then
        set -- $(cd "$HERE" && ls *.czs | sed 's/\.czs$//')
    fi
    for name in "$@"; do
        src="$HERE/$name.czs"
        [ -f "$src" ] || { echo "FAIL: $name (no such script)"; fail=1; continue; }
        python3 "$HERE/czs.py" prep "$src" "$OUT/$name.run"
        sdarg=""
        needs=$(python3 "$HERE/czs.py" needs "$src")
        case "$needs" in
        *ssh*)
            # throwaway client key, installed as /sd/system/ssh/authorized_keys
            [ -f "$OUT/sshkey" ] || ssh-keygen -q -t ed25519 -N '' -C shell-test -f "$OUT/sshkey" || {
                echo "FAIL: $name (ssh-keygen)"; fail=1; continue; }
            export SHELL_TEST_PUBKEY="$OUT/sshkey.pub" SHELL_TEST_OUT="$OUT"
            export SSHOPTS="-i $OUT/sshkey -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o BatchMode=yes -o LogLevel=ERROR -o ConnectTimeout=10"
            sdarg="--net --net-link-up" ;;
        esac
        case "$needs" in
        *sd*)
            python3 "$HERE/czs.py" sdimg "$OUT/$name-sd.img" || { echo "FAIL: $name (SD image)"; fail=1; continue; }
            sdarg="$sdarg --sd $OUT/$name-sd.img" ;;
        esac
        unset SHELL_TEST_PUBKEY
        log="$OUT/$name.log"
        t0=$(date +%s)
        # shellcheck disable=SC2086
        python3 tools/emu/czrun.py -k "$KERNEL" $sdarg --timeout 20 --script "$OUT/$name.run" >"$log" 2>&1
        rc=$?
        t1=$(date +%s)
        [ "${VERBOSE:-0}" = 1 ] && cat "$log"
        if [ $rc -eq 0 ]; then
            echo "PASS: $name ($((t1 - t0)) s)"
        else
            echo "FAIL: $name (czrun exit $rc, log: $log)"
            grep -a "TIMEOUT\|PANIC\|EXCEPTION" "$log" | head -5
            tail -n 25 "$log" | sed 's/^/    | /'
            fail=1
        fi
    done
}

case "${1:-all}" in
host) run_host ;;
emu) shift; run_emu "$@" ;;
all) run_host; run_emu ;;
*) echo "usage: $0 [host | emu [name...]]"; exit 2 ;;
esac
[ $fail -eq 0 ] && echo "ALL SHELL TESTS PASSED"
exit $fail
