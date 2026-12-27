#!/bin/sh
# Host unit tests for the music module (lib/codecs + services/player DSP and playlists).
# Needs: cc, python3, ffmpeg (with libmp3lame, libopus), lame, metaflac.   Usage: tests/host/music/run.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-$ROOT/build/music/host}
mkdir -p "$OUT"
CC=${CC:-cc}
CFLAGS="-O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -I$ROOT/include \
 -I$ROOT/third_party/minimp3 -I$ROOT/third_party/dr_libs -I$ROOT/third_party/stb_vorbis -I$ROOT/third_party/opus/include"

# libopus: the decoder files and macros of lib/opus/module.json, built once
OPUS_A="$OUT/libopus.a"
if [ ! -f "$OPUS_A" ] || [ "$ROOT/lib/opus/module.json" -nt "$OPUS_A" ]; then
    echo "== libopus (host)"
    rm -rf "$OUT/opus"; mkdir -p "$OUT/opus"
    python3 - "$ROOT" > "$OUT/opus/build.sh" <<'PY'
import json, os, shlex, sys
root = sys.argv[1]
m = json.load(open(os.path.join(root, "lib/opus/module.json")))
flags = [f for f in m["cflags"] if not f.startswith("-W")] + ["-I" + os.path.join(root, i) for i in m["include"]]
for i, src in enumerate(m["sources"]):
    path = os.path.normpath(os.path.join(root, "lib/opus", src))
    print('$CC -O2 -g -std=gnu11 -w %s -c %s -o "$OUT/opus/%d.o" &' % (" ".join(shlex.quote(f) for f in flags), shlex.quote(path), i))
print("wait")
PY
    CC=$CC OUT=$OUT sh "$OUT/opus/build.sh"
    n=$(grep -c '^\$CC' "$OUT/opus/build.sh"); got=$(ls "$OUT"/opus/*.o | wc -l | tr -d ' ')
    [ "$n" = "$got" ] || { echo "libopus: $got of $n files compiled"; exit 1; }
    ar rcs "$OPUS_A" "$OUT"/opus/*.o
fi

echo "== build"
$CC $CFLAGS -o "$OUT/test_codecs" "$HERE/test_codecs.c" "$HERE/host_shim.c" "$ROOT"/lib/codecs/*.c "$OPUS_A" -lm
$CC $CFLAGS -o "$OUT/test_player_dsp" "$HERE/test_player_dsp.c" "$HERE/host_shim.c" "$ROOT/services/player/dsp.c" -lm
$CC $CFLAGS -fsanitize=address,undefined -o "$OUT/test_m3u" "$HERE/test_m3u.c" "$ROOT/services/player/m3u.c"
$CC $CFLAGS -fsanitize=address,undefined -o "$OUT/test_cover" "$HERE/test_cover.c" "$HERE/host_shim.c" "$ROOT"/lib/codecs/*.c "$OPUS_A" -lm

if [ ! -f "$OUT/vectors/cases.txt" ] || [ "$HERE/gen.py" -nt "$OUT/vectors/cases.txt" ] || [ "$HERE/gen_alac.py" -nt "$OUT/vectors/cases.txt" ]; then
    echo "== generating test vectors"
    python3 "$HERE/gen.py" "$OUT/vectors"
fi

echo "== codecs"
"$OUT/test_codecs" "$OUT/vectors/cases.txt"
echo "== lossless codecs again, and damaged input (ASan)"
$CC $CFLAGS -fsanitize=address,undefined -fno-sanitize-recover=all -o "$OUT/test_codecs_asan" "$HERE/test_codecs.c" "$HERE/host_shim.c" \
    "$ROOT"/lib/codecs/*.c "$OPUS_A" -lm
grep -E '^(wav|flac|alac)_' "$OUT/vectors/cases.txt" > "$OUT/vectors/lossless.txt"
"$OUT/test_codecs_asan" "$OUT/vectors/lossless.txt" > "$OUT/lossless.log" || { tail -20 "$OUT/lossless.log"; exit 1; }
tail -1 "$OUT/lossless.log"
# HE-AAC (Apple's encoder): only the AAC-LC core is decoded, at half the rate
if command -v afconvert >/dev/null 2>&1; then
    afconvert -f m4af -d aach -b 48000 "$OUT/vectors/wav_s16_44k.wav" "$OUT/vectors/aac_he.m4a"
    "$OUT/test_codecs" decode "$OUT/vectors/aac_he.m4a" "$OUT/vectors/aac_he.s16" | grep -q "22050 Hz" ||
        { echo "HE-AAC: the core did not decode at 22050 Hz"; exit 1; }
    echo "aac_he.m4a: the LC core decodes (22050 Hz)"
fi
for f in opus_48k.opus opus_silk.ogg opus_51.opus aac_44k.m4a aac_mono.aac aac_51.m4a aac_pluck_pns.m4a \
    alac_16.m4a alac_24.mp4 alac_51.m4a alac_orders.caf alac_modes.caf alac_low24.caf alac_8ch.caf; do
    "$OUT/test_codecs_asan" damage "$OUT/vectors/$f"
done
echo "== AAC encoder"
$CC $CFLAGS -fsanitize=address,undefined -fno-sanitize-recover=all -o "$OUT/test_aac_enc" "$HERE/test_aac_enc.c" \
    "$ROOT/lib/codecs/aac.c" "$ROOT/lib/codecs/aac_tables.c" "$ROOT/lib/codecs/aac_enc.c" -lm
"$OUT/test_aac_enc"
# another decoder reads it without a complaint, all of it
"$OUT/test_aac_enc" encode "$OUT/vectors/wav_s16_44k.wav" "$OUT/enc.aac" 740
ffmpeg -v warning -y -i "$OUT/enc.aac" -c:a pcm_s16le "$OUT/enc.wav" 2>&1 | grep -v 'Estimating duration' && { echo "ffmpeg complains"; exit 1; }
python3 - "$OUT/vectors/wav_s16_44k.wav" "$OUT/enc.wav" <<'PY'
import array, math, sys, wave
a, b = (array.array("h", w.readframes(w.getnframes())) for w in map(wave.open, sys.argv[1:]))
d = 2048 * 2
n = min(len(a), len(b) - d)
assert n > len(a) - 4 * 1024 * 2, "ffmpeg decoded too little"
s = sum(x * x for x in a[:n]); e = sum((a[i] - b[i + d]) ** 2 for i in range(n))
snr = 10 * math.log10((s + 1) / (e + 1))
print(f"decoded by ffmpeg: SNR {snr:.1f} dB")
assert snr > 15
PY
echo "== player dsp"
"$OUT/test_player_dsp"
echo "== playlists"
"$OUT/test_m3u"
echo "== cover art"
"$OUT/test_cover"
# real files: pictures attached by ffmpeg (ID3 APIC, MP4 covr, Ogg Opus
# METADATA_BLOCK_PICTURE) and metaflac (FLAC PICTURE)
C="$OUT/covers"
rm -rf "$C"; mkdir -p "$C"
ffmpeg -v error -f lavfi -i testsrc=s=300x300:d=1 -frames:v 1 "$C/cover.png"
ffmpeg -v error -f lavfi -i testsrc=s=400x300:d=1 -frames:v 1 -q:v 3 "$C/cover.jpg"
ffmpeg -v error -f lavfi -i sine=d=1 -ac 2 "$C/tone.wav"
ffmpeg -v error -i "$C/tone.wav" -i "$C/cover.jpg" -map 0 -map 1 -c:a libmp3lame -b:a 64k -c:v copy \
    -id3v2_version 3 -metadata:s:v comment="Cover (front)" "$C/t.mp3"
ffmpeg -v error -i "$C/tone.wav" -i "$C/cover.png" -map 0 -map 1 -c:a aac -b:a 64k -c:v copy \
    -disposition:v attached_pic "$C/t.m4a"
ffmpeg -v error -i "$C/tone.wav" "$C/t.flac"
metaflac --import-picture-from="$C/cover.jpg" "$C/t.flac"
PIC=$(python3 -c 'import base64,struct,sys
d=open(sys.argv[1],"rb").read(); m=b"image/png"
print(base64.b64encode(struct.pack(">II",3,len(m))+m+struct.pack(">I",0)+struct.pack(">IIIII",300,300,24,0,len(d))+d).decode())' "$C/cover.png")
ffmpeg -v error -i "$C/tone.wav" -c:a libopus -metadata "METADATA_BLOCK_PICTURE=$PIC" "$C/t.opus"
for f in mp3:jpg m4a:png flac:jpg opus:png; do
    "$OUT/test_cover" "$C/t.${f%%:*}" "$C/cover.${f##*:}"
done
echo "== bench (host)"
"$OUT/test_codecs" bench "$OUT/vectors/mp3_cbr_44k.mp3"
"$OUT/test_codecs" bench "$OUT/vectors/flac_16_44k.flac"
"$OUT/test_codecs" bench "$OUT/vectors/ogg_44k.ogg"
"$OUT/test_codecs" bench "$OUT/vectors/alac_16.m4a"
"$OUT/test_codecs" bench "$OUT/vectors/opus_long.opus"
echo "ALL MUSIC HOST TESTS PASSED"
