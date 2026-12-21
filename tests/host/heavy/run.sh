#!/bin/sh
# Host tests for services/heavy (units, dependencies, schedule bounds), once
# with ASan/UBSan and once with ThreadSanitizer: the units also run on four
# threads there, which is what the multicore scheduler will do with them.
set -e
cd "$(dirname "$0")/../../.."
OUT=build/heavy-host
mkdir -p $OUT
# TSan aborts at random ("unexpected memory mapping") on Linux with many ASLR bits
NOASLR=
if setarch -R true 2>/dev/null; then NOASLR="setarch -R"; fi
CC=${CC:-cc}
for san in address,undefined thread; do
    echo "== -fsanitize=$san"
    $CC -std=gnu11 -O1 -g -ffp-contract=off -fsanitize=$san -Wall -Wextra -Werror -D_GNU_SOURCE -Iinclude -Iservices/heavy \
        tests/host/heavy/test_heavy.c services/heavy/heavy.c services/heavy/compile.c lib/crypto/sha256.c lib/crypto/util.c \
        -o $OUT/test_heavy -lpthread
    ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0} $NOASLR $OUT/test_heavy
    [ $san = thread ] && continue
    # the `compile` workload against the host's C compiler, on the same sources
    for scale in 1 8; do
        $OUT/test_heavy --emit-c $OUT/prog$scale.c $scale
        $CC -O1 -w $OUT/prog$scale.c -o $OUT/prog$scale
        $OUT/prog$scale
    done
done
