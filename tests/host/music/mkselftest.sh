#!/bin/sh
# Prepare the data embedded by the in-kernel music self test
# (lib/codecs/selftest_music.c, built with -D CZ_SELFTEST_MUSIC) and run it in
# QEMU:   tests/host/music/mkselftest.sh [--run]
# Files go to build/music/selftest/ (the .S file includes them from there).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
V=$ROOT/build/music/host/vectors
S=$ROOT/build/music/selftest
mkdir -p "$S"
[ -f "$V/cases.txt" ] || python3 "$HERE/gen.py" "$V"
M=$ROOT/tools/cache/music
[ -f "$M/03-chiptune.mp3" ] || python3 "$ROOT/tools/gen_music.py" "$M"
cp "$V/mp3_cbr_44k.mp3" "$S/t.mp3";   cp "$V/mp3_cbr_44k.ref" "$S/t_mp3.ref"
cp "$V/flac_16_44k.flac" "$S/t.flac"; cp "$V/flac_16_44k.ref" "$S/t_flac.ref"
cp "$V/ogg_44k.ogg" "$S/t.ogg";       cp "$V/ogg_44k.ref" "$S/t_ogg.ref"
cp "$M/03-chiptune.mp3" "$S/bench.mp3"
cp "$M/02-chords.flac" "$S/bench.flac"
if command -v oggenc >/dev/null; then
    ffmpeg -y -v error -i "$M/02-chords.flac" -f s16le -ac 2 -ar 44100 "$S/bench.raw"
    oggenc -Q -q 4 -r -B 16 -C 2 -R 44100 -o "$S/bench.ogg" "$S/bench.raw"
else
    cp "$V/ogg_44k.ogg" "$S/bench.ogg"
fi
echo "selftest data in $S"
if [ "$1" = "--run" ]; then
    cd "$ROOT"
    python3 tools/build.py -B build/music-st -j4 -D CZ_SELFTEST_MUSIC | tail -2
    python3 tools/emu/czrun.py -k build/music-st/kernel8.img --timeout 300 --expect "music selftest: (PASS|FAIL)" \
        --run 'wait music selftest: (PASS|FAIL)' | grep -E "mst|music selftest"
fi
