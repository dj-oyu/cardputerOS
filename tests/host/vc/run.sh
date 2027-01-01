#!/bin/sh
# Host unit tests for drivers/vc: the VCHIQ wire layout, message packing, slot
# ring wrap-around/padding/stall and the CONNECT + service open/close handshake,
# plus the generic MMAL client (mmal.c) against a mock firmware-side MMAL worker
# that answers GET_VERSION / COMPONENT_CREATE / PORT_INFO_GET+SET / PORT_ACTION
# (including the GPU-internal tunnel verbs), one-shot failure statuses and junk
# frames, and services/video with pictures in lent memory (SMEM) against mock_zero.c.
# No MMIO: hardware hooks are replaced by -DCZ_VC_HOST_TEST
# (mock_vpu.c), like the soc suite.
#   tests/host/vc/run.sh [-v]
set -e
cd "$(dirname "$0")/../../.."
OUT=build/vc-core/host
mkdir -p $OUT
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
build() {
    $CC -std=gnu11 -O1 -g $1 -Wall -Wextra -Werror -Wno-unused-parameter \
        -DCZ_VC_HOST_TEST \
        -Iinclude -Idrivers/vc -Iservices/video -Itests/host/vc \
        tests/host/vc/test_vc.c tests/host/vc/test_mmal.c tests/host/vc/test_zero.c \
        tests/host/vc/mock_vpu.c tests/host/vc/mock_mmal.c tests/host/vc/mock_zero.c tests/host/vc/shim.c \
        drivers/vc/vchiq.c drivers/vc/mmal.c drivers/vc/smem.c \
        services/video/session.c services/video/nal.c services/video/csc.c \
        -lpthread \
        -o $OUT/$2
}
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
# The thread pass is a program of its own, so it is built and run beside the other one.
(
    if build "-fsanitize=thread -Wno-tsan" test_vc_tsan 2> $OUT/tsan.log; then
        echo "== sanitizer pass: thread (TSan)"
        if command -v setarch >/dev/null 2>&1; then
            setarch "$(uname -m)" -R $OUT/test_vc_tsan "$@"
        else
            $OUT/test_vc_tsan "$@"
        fi
    fi
) > $OUT/tsan.txt 2>&1 &
TSAN=$!
RC=0
build "$SANITIZE" test_vc 2> $OUT/cc.log || { cat $OUT/cc.log >&2; echo "(building without sanitizers)"; build "" test_vc; } || RC=1
[ $RC = 0 ] && { $OUT/test_vc "$@" || RC=$?; }
wait $TSAN || RC=$?
cat $OUT/tsan.txt
exit $RC
