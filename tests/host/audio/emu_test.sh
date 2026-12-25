#!/bin/sh
# Emulator tests for the audio driver: builds kernel variants with the
# CZ_SELFTEST_AUDIO self test, records the guest audio with czrun.py and
# checks the WAV (frequency, duration, continuity) with check_wav.py.
#   tests/host/audio/emu_test.sh            (uses build/audio)
#   SKIP=gui/ui,apps/launcher tests/host/audio/emu_test.sh   (skip broken modules)
set -e
cd "$(dirname "$0")/../../.."
B=${B:-build/audio}
SKIPARG=""
[ -n "$SKIP" ] && SKIPARG="--skip $SKIP"
FAILS=0

build() {
    # build.py only looks at mtimes: force a rebuild of our files for new -D flags
    touch drivers/audio/*.c
    out=$(python3 tools/build.py -B "$B" -j4 $SKIPARG "$@" 2>&1)
    echo "$out" | tail -1
    if echo "$out" | grep -q "LINK FAILED\|MODULE FAILED: drivers/audio"; then
        echo "$out" | grep -A5 "LINK FAILED\|MODULE FAILED" | head -20
        echo "build failed"; exit 1
    fi
}

selftest() {
    name=$1; shift
    echo "=== $name"
    build -D CZ_SELFTEST_AUDIO "$@"
    rm -f "$B/$name.wav"
    python3 tools/emu/czrun.py -k "$B/kernel8.img" --timeout 20 \
        --run 'wait audio selftest (passed|FAILED); sleep 0.3' --audio "$B/$name.wav" > "$B/$name.log" 2>&1 || true
    grep -a "audiotest" "$B/$name.log" | sed 's/^.*I audiotest/  audiotest/'
    if ! grep -aq "audio selftest passed" "$B/$name.log"; then echo "  FAIL: self test"; FAILS=$((FAILS+1)); fi
}

check() {
    if python3 tests/host/audio/check_wav.py "$@" > "$B/check.txt"; then :; else FAILS=$((FAILS+1)); fi
    sed 's/^/  /' "$B/check.txt"
}

# 1. PV passthrough, 48 kHz stereo
selftest pass48 -D CZ_AUDIOTEST_RATE=48000
check "$B/pass48.wav" --freq 1000 --seconds 1 --rate 48000 --channels 2 --min-snr 80
# 2. 44.1 kHz mono: the output is stereo at the same rate
selftest pass441m -D CZ_AUDIOTEST_RATE=44100 -D CZ_AUDIOTEST_CH=1
check "$B/pass441m.wav" --freq 1000 --seconds 1 --rate 44100 --channels 2 --min-snr 80
# 3. core conversion as on hardware: 44.1 kHz mono -> 48 kHz stereo (sinc resampler)
selftest rs441m -D CZ_AUDIOTEST_RATE=44100 -D CZ_AUDIOTEST_CH=1 -D CZ_AUDIO_FORCE_RATE=48000
check "$B/rs441m.wav" --freq 1000 --seconds 1 --rate 48000 --channels 2 --min-snr 75
# 4. 22.05 kHz stereo -> 48 kHz, 440 Hz
selftest rs22 -D CZ_AUDIOTEST_RATE=22050 -D CZ_AUDIO_FORCE_RATE=48000 -D CZ_AUDIOTEST_FREQ=440
check "$B/rs22.wav" --freq 440 --seconds 1 --rate 48000 --channels 2 --min-snr 75

# 5. UI beep mixed into a running (silent) stream
selftest beepmix -D CZ_AUDIOTEST_BEEPMIX
check "$B/beepmix.wav" --freq 1500 --seconds 0.15 --rate 48000 --channels 2 --min-snr 60

# 5b. several streams: another program, a stalled and a paused client; the 440 Hz goes on
selftest streams -D CZ_AUDIOTEST_STREAMS
python3 - "$B/streams.wav" <<'PY' || { echo "  FAIL: streams"; FAILS=$((FAILS+1)); }
import array, math, sys, wave
w = wave.open(sys.argv[1])
x = array.array("h", w.readframes(w.getnframes()))[::2]
d = [v - 16384 * math.sin(2 * math.pi * 440 * i / 48000) for i, v in enumerate(x)]    # leaves the other program
on = [i for i, v in enumerate(d) if abs(v) > 20]
jump = max(abs(d[i + 1] - 2 * d[i] + d[i - 1]) for i in range(1, len(d) - 1))
print(f"  440 Hz: {len(x)} frames of 144000; the other: {(on[-1] - on[0]) / 48:.0f} ms from {on[0] / 48:.0f} ms, "
      f"peak {max(map(abs, d)):.0f}, largest second difference {jump:.0f}")
sys.exit(0 if abs(len(x) - 144000) < 3 and 495 < (on[-1] - on[0]) / 48 < 502 and max(map(abs, d)) < 4010 and jump < 80 else 1)
PY

# 6. pause / resume (bit-exact continuity) and flush
selftest pause -D CZ_AUDIOTEST_PAUSE
python3 tests/host/audio/split_wav.py "$B/pause.wav" "$B/pause" || { echo "  FAIL: split"; FAILS=$((FAILS+1)); }
check "$B/pause-1.wav" --freq 1000 --seconds 1.0 --rate 48000 --channels 2
python3 - "$B/pause-2.wav" <<'PY' || { echo "  FAIL: flush"; FAILS=$((FAILS+1)); }
import sys, wave
w = wave.open(sys.argv[1]); ms = w.getnframes() * 1000 / w.getframerate()
print(f"  flushed 440 Hz tone: {ms:.0f} ms captured of 300 ms written")
sys.exit(0 if 20 < ms < 250 else 1)
PY

# 7. shell command on a normal build (serial input is sent in <16 byte pieces)
echo "=== shell"
build
rm -f "$B/shell.wav" "$B/beep.wav"
python3 tools/emu/czrun.py -k "$B/kernel8.img" --timeout 15 --audio "$B/shell.wav" --run \
  'wait boot complete; sleep 0.5; serial audio vol 30\n; wait volume 30; serial audio tone; sleep 0.2; serial  440 500\n; wait tone 440 Hz 500 ms done; serial audio\n; wait underruns; sleep 0.2' \
  > "$B/shell.log" 2>&1 || { echo "  FAIL: shell script"; FAILS=$((FAILS+1)); }
sed 's/\x1b\[[0-9;]*[A-Za-z]//g' "$B/shell.log" | grep -a "^backend\|^stream\|^volume\|^output\|^power\|^queued\|^written\|^tone" | sed 's/^/  /'
grep -aq "volume   30%" "$B/shell.log" || { echo "  FAIL: volume not 30%"; FAILS=$((FAILS+1)); }
check "$B/shell.wav" --freq 440 --seconds 0.5 --rate 48000 --channels 2 --min-snr 70

# 8. beep (internal stream while idle)
echo "=== beep"
python3 tools/emu/czrun.py -k "$B/kernel8.img" --timeout 15 --audio "$B/beep.wav" --run \
  'wait boot complete; sleep 0.5; serial audio beep; sleep 0.2; serial  1500 200\n; sleep 1' > "$B/beep.log" 2>&1 || { echo "  FAIL: beep script"; FAILS=$((FAILS+1)); }
check "$B/beep.wav" --freq 1500 --seconds 0.2 --rate 48000 --channels 2 --min-snr 60

echo "emu audio tests: $FAILS failure(s)"
[ "$FAILS" -eq 0 ]
