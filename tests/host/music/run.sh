#!/bin/sh
# Host unit tests for the music module (lib/codecs + services/player DSP).
# Needs: cc, python3, ffmpeg, lame.   Usage: tests/host/music/run.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-$ROOT/build/music/host}
mkdir -p "$OUT"
CC=${CC:-cc}
CFLAGS="-O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -I$ROOT/include \
 -I$ROOT/third_party/minimp3 -I$ROOT/third_party/dr_libs -I$ROOT/third_party/stb_vorbis"

echo "== build"
$CC $CFLAGS -o "$OUT/test_codecs" "$HERE/test_codecs.c" "$HERE/host_shim.c" "$ROOT"/lib/codecs/*.c -lm
$CC $CFLAGS -o "$OUT/test_player_dsp" "$HERE/test_player_dsp.c" "$HERE/host_shim.c" "$ROOT/services/player/dsp.c" -lm

if [ ! -f "$OUT/vectors/cases.txt" ] || [ "$HERE/gen.py" -nt "$OUT/vectors/cases.txt" ]; then
    echo "== generating test vectors"
    python3 "$HERE/gen.py" "$OUT/vectors"
fi

echo "== codecs"
"$OUT/test_codecs" "$OUT/vectors/cases.txt"
echo "== player dsp"
"$OUT/test_player_dsp"
echo "== bench (host)"
"$OUT/test_codecs" bench "$OUT/vectors/mp3_cbr_44k.mp3"
"$OUT/test_codecs" bench "$OUT/vectors/flac_16_44k.flac"
"$OUT/test_codecs" bench "$OUT/vectors/ogg_44k.ogg"
echo "ALL MUSIC HOST TESTS PASSED"
