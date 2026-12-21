#!/bin/sh
# Host tests for the worker pool's queue (kernel/core/pool.c) with pthreads as
# cores: once with ASan/UBSan, once with ThreadSanitizer, and with only one or
# none of the three workers "started".  Locks, start and wake-up on the real CPU
# (kernel/core/smp.c) are tested by `tests/integration/run_all.py -k heavy`.
set -e
cd "$(dirname "$0")/../../.."
OUT=build/pool-host
mkdir -p $OUT
CC=${CC:-cc}
# TSan aborts at random ("unexpected memory mapping") on Linux with many ASLR bits
NOASLR=
if setarch -R true 2>/dev/null; then NOASLR="setarch -R"; fi
for san in address,undefined thread; do
    echo "== -fsanitize=$san"
    $CC -std=gnu11 -O1 -g -fsanitize=$san -Wall -Wextra -Werror -D_GNU_SOURCE -Iinclude \
        tests/host/pool/test_pool.c kernel/core/pool.c -o $OUT/test_pool -lpthread
    $NOASLR $OUT/test_pool
    $NOASLR $OUT/test_pool 0x5
    $NOASLR $OUT/test_pool 0x1
done
