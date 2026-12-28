#!/bin/sh
# Host tests of apps/chimera's engine: the kana reader, every word path, the voice (level, no NaN, silence after a
# note), the beat player.
#   sh tests/host/chimera/run.sh                (ASan + UBSan; in single precision as on the device, and in double)
#   CHIMERA=<checkout> sh tests/host/chimera/run.sh
# With CHIMERA (a checkout of github.com/jamesondh/chimera-vocal-synth, commit c485e8a4) the engine is compared with
# upstream's golden data too: 114 postures, six renders, every plan, the text reader. golden.py only reads its data
# files; nothing of the checkout is run.
set -e
cd "$(dirname "$0")/../../.."
OUT=${OUT:-build/chimera/host}
mkdir -p "$OUT"
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
SRC="$(ls apps/chimera/ch_*.c) tests/host/chimera/test_chimera.c"
python3 -I tests/host/chimera/fake_dic.py "$OUT/ja.dic"
python3 -I tests/host/chimera/fake_yomi.py "$OUT/yomi.gguf"
[ -z "$CHIMERA" ] || python3 -I tests/host/chimera/golden.py "$CHIMERA" "$OUT/golden"
one() {
    $CC -std=gnu11 -O2 -g -Wall -Wextra -Wno-psabi -Werror $2 $SANITIZE -Iapps/chimera -Iinclude $SRC -lm -o "$OUT/test_$1" &&
        "$OUT/test_$1" "$OUT/ja.dic" "$OUT/yomi.gguf" ${CHIMERA:+"$OUT/golden"}
}
one double -DCH_DOUBLE > "$OUT/double.log" 2>&1 &
other=$!
r=0
echo "== float"
one float "" || r=1
wait $other || r=1
echo "== double"
cat "$OUT/double.log"
exit $r
