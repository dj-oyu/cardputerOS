#!/bin/sh
# Host unit tests for the portable audio helpers (drivers/audio/util.c).
set -e
cd "$(dirname "$0")/../../.."
OUT=build/host-tests/audio
mkdir -p "$OUT"
${CC:-cc} -std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -Iinclude tests/host/audio/test_audio.c drivers/audio/util.c -lm -o "$OUT/test_audio"
"$OUT/test_audio"
