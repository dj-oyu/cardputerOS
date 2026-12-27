#!/bin/sh
# Host tests of lib/nn: the kernels against plain sums, the file reader with damaged files, the reading model (a small
# one written by tests/host/chimera/fake_yomi.py) with its memory, cancelling and the order of the items.
#   sh tests/host/nn/run.sh        (ASan + UBSan)
set -e
cd "$(dirname "$0")/../../.."
OUT=${OUT:-build/nn/host}
mkdir -p "$OUT"
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
python3 -I tests/host/chimera/fake_yomi.py "$OUT/yomi.gguf"
$CC -std=gnu11 -O2 -g -Wall -Wextra -Wno-psabi -Werror $SANITIZE -Iinclude lib/nn/nn.c lib/nn/yomi.c tests/host/nn/test_nn.c -lm -o "$OUT/test_nn"
"$OUT/test_nn" "$OUT/yomi.gguf"
