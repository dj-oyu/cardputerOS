#!/bin/sh
# Host unit tests for userapps/bambuddy (Bambuddy model) + the gui/shapo ShapoGFX
# C bridge.
#   sh tests/host/bambuddy/run.sh              (ASan + UBSan passes)
#   SANITIZE= CC=gcc CXX=g++ sh tests/host/bambuddy/run.sh
#
# Proven on the host, with no network and no real secrets in any fixture:
#   * the /api/v1 JSON parser: valid printing / idle / AMS payloads, clamping,
#     hex colours, slot-order tolerance, malformed JSON and missing fields;
#   * the HTTP request builder: plain, X-API-Key and Bearer forms, URL
#     splitting rules (https rejected), header framing, and the REDACTION rule:
#     neither bb_auth_mode nor bb_status_line can carry a secret value;
#   * the ShapoGFX render path (<cz/shapo.h>) compiled from the vendored
#     third_party/shapo-gfx sources into a 320x170 RGB565 test frame buffer:
#     bounds safety under ASan (out-of-bounds primitives clip), non-blank
#     output, exact pixels for opaque fills, anti-aliased blending on edges,
#     cached-surface wrap + byte-exact blits, UTF-8 text pixels, and
#     determinism (identical op sequences produce identical bytes).
# The app thread, UI event loop and live HTTP are exercised in QEMU by the
# integration checks and on hardware; see docs/modules/bambuddy.md.
set -e
cd "$(dirname "$0")/../../.."
OUT=${OUT:-build/bambuddy-core/host}
mkdir -p "$OUT"
CC=${CC:-cc}
CXX=${CXX:-c++}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
OUR="-Wall -Wextra -Werror -Wno-unused-parameter"
VENDOR="-Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers"
CFG="-include third_party/shapo-gfx/cz-shapo-config.h"
INC="-Iinclude -Ithird_party/shapo-gfx/include -Ithird_party/cjson -Iuserapps/bambuddy -Itests/host/bambuddy"
SHAPO_SRC="third_party/shapo-gfx/src/gfx2d/graphics2d.cpp
third_party/shapo-gfx/src/gfx2d/shapes.cpp
third_party/shapo-gfx/src/gfx2d/images.cpp
third_party/shapo-gfx/src/gfx2d/vg.cpp
third_party/shapo-gfx/src/gfx2d/lvfont.cpp
third_party/shapo-gfx/src/gfx2d/text_effect.cpp"

compile() { # compile <out-obj> <compiler> <std-flag> <extra> <source>
    obj="$OUT/$1"; shift
    "$@" 2> "$obj.log" || { cat "$obj.log" >&2; return 1; }
}

build_all() {
    san="$1"
    objs=""
    for f in userapps/bambuddy/bb_data.c userapps/bambuddy/bb_3d.c third_party/cjson/cJSON.c tests/host/bambuddy/test_bambuddy.c; do
        o="$OUT/$(basename "$f" .c).o"
        $CC -std=gnu11 -O1 -g $OUR $san $INC -c "$f" -o "$o" || return 1
        objs="$objs $o"
    done
    objs="$objs $OUT/shapo_bridge.o"
    $CXX -std=c++17 -O1 -g $VENDOR $san $CFG $INC -c gui/shapo/shapo_bridge.cpp -o "$OUT/shapo_bridge.o" || return 1
    i=0
    for f in $SHAPO_SRC; do
        o="$OUT/shapo_$i.o"
        $CXX -std=c++17 -O1 -g $VENDOR $san $CFG $INC -c "$f" -o "$o" || return 1
        objs="$objs $o"
        i=$((i + 1))
    done
    $CXX -O1 -g $san $objs -lm -o "$OUT/test_bambuddy" || return 1
}

build_all "$SANITIZE" 2> /dev/null || { echo "(building without sanitizers)"; build_all ""; }
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1}
"$OUT/test_bambuddy" "$@"
echo "bambuddy host suite: OK"
