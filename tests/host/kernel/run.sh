#!/bin/sh
# Kernel test suite (runs the real kernel in QEMU raspi3ap via tools/emu/czrun.py).
#
#   tests/host/kernel/run.sh            # all variants
#   tests/host/kernel/run.sh full min   # selected variants
#
# Variants (build dirs under build/kernel/):
#   full     whole tree + -D CZ_SELFTEST, emulator mode (PV)        -> SELFTEST PASSED
#   min      kernel + libc + pv only, plain QEMU (--no-pv)          -> SELFTEST PASSED,
#            "idle test (no PV): tickless OK" (1 wakeup / s idle)
#   console  -D CZ_SELFTEST_CONSOLE: TX burst > ring (IRQ drain + blocking writer),
#            RX via czrun "serial" -> "console rx: '...'"
#   canary   -D CZ_SELFTEST_CANARY: "stack overflow in thread 'canary'" + panic screen PNG
#   panic    -D CZ_SELFTEST_PANIC: deliberate panic, PV state PANIC, panic screen PNG
#   fault1..fault4  -D CZ_SELFTEST_POOL_FAULT=N: a pool unit on a worker core reads NULL,
#            calls the kernel, overflows its stack, faults with the pool locked: core 0
#            must panic and say so
set -e
cd "$(dirname "$0")/../../.."
B=build/kernel
VARIANTS=${*:-"full min console canary panic fault1 fault2 fault3 fault4"}
# modules kept in the isolated builds (everything else is --skip'ed so other
# agents' work in progress cannot break the kernel tests)
KEEP='^(kernel/|lib/libc|drivers/pv$|drivers/display$|drivers/input$)'
SKIP=$(python3 tools/build.py -B $B --list | awk '{print $1}' | grep -v -E "$KEEP" | paste -sd, -)
SKIP_MIN=$(python3 tools/build.py -B $B --list | awk '{print $1}' | grep -v -E '^(kernel/|lib/libc|drivers/pv$)' | paste -sd, -)

build() {  # dir skip defines...
    d=$1; s=$2; shift 2
    mkdir -p "$d"
    if ! python3 tools/build.py -B "$d" -j4 ${s:+--skip "$s"} "$@" > "$d/build.log" 2>&1; then
        cat "$d/build.log"; return 1
    fi
    tail -1 "$d/build.log"
}

mkdir -p $B
FAILED=""
for v in $VARIANTS; do
    echo "=== $v"
    ok=1
    case $v in
    full)
        build $B "" -D CZ_SELFTEST || ok=0
        [ $ok = 1 ] && { python3 tools/emu/czrun.py -k $B/kernel8.img --timeout 40 \
            --expect 'SELFTEST PASSED' > $B/full.log 2>&1 || ok=0; }
        grep -E 'selftest: (SELFTEST|idle test|heap bench)|FAIL|PANIC' $B/full.log || true ;;
    min)
        build $B/min "$SKIP_MIN" -D CZ_SELFTEST || ok=0
        [ $ok = 1 ] && { python3 tools/emu/czrun.py -k $B/min/kernel8.img --no-pv --timeout 40 \
            --expect 'tickless OK' --run 'wait SELFTEST PASSED' > $B/min.log 2>&1 || ok=0; }
        grep -E 'selftest: (SELFTEST|idle test|wakeup)|FAIL|PANIC' $B/min.log || true ;;
    console)
        build $B/console "$SKIP" -D CZ_SELFTEST -D CZ_SELFTEST_CONSOLE || ok=0
        [ $ok = 1 ] && { python3 tools/emu/czrun.py -k $B/console/kernel8.img --timeout 40 \
            --run "wait SELFTEST PASSED; wait console burst done; serial hello world\n; wait console rx: 'hello world'" \
            > $B/console.log 2>&1 || ok=0; }
        n=$(grep -c -E '^burst [0-9]{3} 0123456789abcdefghijklmnopqrstuvwxyz([0-9]{48})?$' $B/console.log || true)
        echo "burst lines received: $n/400"
        [ "$n" = 400 ] || ok=0
        grep -E 'console (burst|rx)|FAIL|PANIC' $B/console.log || true ;;
    canary)
        build $B/canary "$SKIP" -D CZ_SELFTEST -D CZ_SELFTEST_CANARY || ok=0
        [ $ok = 1 ] && { python3 tests/host/kernel/panic_screen.py $B/canary/kernel8.img $B/canary/canary.png \
            "stack overflow in thread 'canary'" || ok=0; } ;;
    panic)
        build $B/panic "$SKIP" -D CZ_SELFTEST -D CZ_SELFTEST_PANIC || ok=0
        [ $ok = 1 ] && { python3 tests/host/kernel/panic_screen.py $B/panic/kernel8.img $B/panic/panic.png \
            "deliberate panic" || ok=0; } ;;
    fault[1-4])
        case $v in
        fault1) want="NULL pointer access" ;;
        fault2) want="kernel call from a pool unit" ;;
        fault3) want="stack overflow in a pool unit" ;;
        fault4) want="NULL pointer access" ;;
        esac
        build $B/$v "$SKIP" -D CZ_SELFTEST -D CZ_SELFTEST_POOL_FAULT=${v#fault} || ok=0
        [ $ok = 1 ] && { python3 tests/host/kernel/panic_screen.py $B/$v/kernel8.img $B/$v/panic.png \
            "$want" || ok=0; } ;;
    *)
        echo "unknown variant $v"; ok=0 ;;
    esac
    if [ $ok = 1 ]; then echo "=== $v: OK"; else echo "=== $v: FAILED"; FAILED="$FAILED $v"; fi
done
if [ -n "$FAILED" ]; then
    echo "KERNEL TESTS FAILED:$FAILED"
    exit 1
fi
echo "ALL KERNEL TESTS PASSED"
