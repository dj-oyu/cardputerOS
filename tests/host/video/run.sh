#!/bin/sh
# Host unit tests for services/video, the parts that are pure logic and can be
# proven without a VideoCore:
#   * nal.c  - Annex-B start codes (3 and 4 byte), emulation prevention, NAL
#              census, access-unit grouping (IDR boundary, first_mb_in_slice,
#              trailing parameter sets), and the bounds of malformed streams.
#   * csc.c  - I420 -> RGB565 against an independent floating-point BT.601
#              limited-range decoder, crop-to-fill / letterbox geometry
#              invariants (the same arithmetic formal/cbmc_video_frame.c
#              proves), scaled and letterboxed conversions into exactly-sized
#              destination buffers.
# The VCHIQ/MMAL wire and the mock MMAL worker are covered by tests/host/vc;
# the real decode pipeline is measured on hardware (`h264 bench`, see
# .pi/perf-log.json).  Sanitizer style follows that suite.
#   tests/host/video/run.sh [-v]
set -e
cd "$(dirname "$0")/../../.."
OUT=build/video-core/host
mkdir -p $OUT
CC=${CC:-cc}
SANITIZE=${SANITIZE:-}
build() {
    $CC -std=gnu11 -O1 -g $1 -Wall -Wextra -Werror -Wno-unused-parameter \
        -Iinclude -Iservices/video \
        tests/host/video/test_video.c \
        services/video/nal.c services/video/csc.c \
        -o $OUT/test_video
}
# This toolchain crashes the ASan+UBSan combination at -O1 (a sanitizer runtime
# interaction, not the code under test: the same binary passes with either
# sanitizer alone, and passes combined at -O0), so the suite runs both passes
# separately over identical assertions.
if [ -n "$SANITIZE" ]; then
    build "$SANITIZE"
    export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:detect_odr_violation=0}
    $OUT/test_video "$@"
else
    for san in address undefined; do
        echo "== sanitizer pass: $san"
        build "-fsanitize=$san -fno-sanitize-recover=$san"
        export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:detect_odr_violation=0}
        $OUT/test_video "$@"
    done
fi
