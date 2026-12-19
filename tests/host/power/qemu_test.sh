#!/bin/sh
# Power manager integration test in QEMU through the headless emulator runner.
# Builds a self-test kernel (-D CZ_SELFTEST_POWER) into build/power-selftest
# and answers its prompts (power button presses, battery change).
# PM_TEST_SKIP="gui/ui,apps/launcher" leaves unfinished modules out of the link.
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
cd "$ROOT"
B=build/power-selftest
SKIP=""
[ -n "$PM_TEST_SKIP" ] && SKIP="--skip $PM_TEST_SKIP"
rm -f $B/kernel8.img
python3 tools/build.py -B $B -j4 -D CZ_SELFTEST_POWER $SKIP > $B.build.log 2>&1 || true
grep -E "^OK |FAILED MODULES|LINK FAILED" $B.build.log || true
[ -f $B/kernel8.img ] || { echo "qemu_test: build failed (see $B.build.log)"; exit 1; }
LOG=$B/qemu_test.log
python3 tools/emu/czrun.py -k $B/kernel8.img --timeout 30 --battery 80 --run "
wait pmtest: start
wait pmtest: press power \(1\)
sleep 0.2
power
wait pmtest: press power \(2\)
sleep 0.2
power
wait pmtest: set battery 15
battery 15
wait pmtest: (PASS|FAIL)
wait System halted
" > $LOG 2>&1 || { tail -40 $LOG; echo "qemu_test: runner failed"; exit 1; }
grep -E "pmtest|power:" $LOG
grep -q "pmtest: PASS" $LOG && grep -q "shutdown hook called (reason 0)" $LOG && echo "qemu_test: OK"
