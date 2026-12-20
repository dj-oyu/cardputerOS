#!/bin/sh
# Host unit tests for net/tailscale and the vendored pieces it relies on.
#   sh tests/host/tailscale/run.sh          (sanitized passes, ASan + UBSan)
#   SANITIZE= CC=gcc sh tests/host/tailscale/run.sh
#
# What is proven here, with no network and no secrets in any fixture:
#   * WireGuard reference crypto against published KATs (BLAKE2s RFC 7693,
#     ChaCha20-Poly1305 RFC 8439, X25519 RFC 7745);
#   * Noise ts2021 (Noise_IK_25519_ChaChaPoly_BLAKE2s) handshake framing and
#     key derivation through the vendored upstream ml_noise.c, checked against
#     an independent responder written in this suite;
#   * STUN binding request/response (Tailscale SOFTWARE+FINGERPRINT,
#     XOR-MAPPED-ADDRESS, transaction-id anti-spoofing);
#   * DISCO ping/pong/call-me-maybe build+parse including rejection of a wrong
#     sender key and of a tampered MAC;
#   * MapResponse JSON parsing into the peer table plus the two hostname
#     resolve rules (full match, short-name prefix rule) and their negatives;
#   * the state machine transitions and credential redaction, which is what
#     keeps tailscale.authkey out of every log line.
# The kernel side (`tailscale` shell command, lazy worker thread) is exercised
# in QEMU by tests/integration and on hardware; see docs/modules/tailscale.md.
set -e
cd "$(dirname "$0")/../../.."
OUT=${OUT:-build/tailscale-core/host}
mkdir -p "$OUT"
CC=${CC:-cc}
WG=third_party/microlink/wireguard_lwip/src
ML=third_party/microlink/src

OUR="-Wall -Wextra -Werror -Wno-unused-parameter"
VENDOR="-Wall -Wextra -Wno-unused-parameter -Wno-stringop-overread -Wno-array-bounds"
INC="-Iinclude -Inet/tailscale -Inet/tailscale/shim -I$WG -I$WG/crypto/refc -I$ML -Ithird_party/cjson -Ithird_party/monocypher -Ilib/crypto -Itests/host/tailscale"

build() {
    san="$1"
    objs=""
    for f in "$WG/crypto/refc/blake2s.c" "$WG/crypto/refc/chacha20.c" \
             "$WG/crypto/refc/chacha20poly1305.c" "$WG/crypto/refc/poly1305-donna.c" \
             "$WG/crypto/refc/x25519.c" "$WG/crypto.c" "$ML/ml_noise.c" "$ML/nacl_box.c" \
             lib/crypto/chacha20.c lib/crypto/poly1305.c lib/crypto/util.c \
             lib/crypto/curve25519.c \
             third_party/monocypher/monocypher.c \
             third_party/monocypher/optional/monocypher-ed25519.c \
             third_party/cjson/cJSON.c; do
        o="$OUT/$(echo "$f" | tr "/." "__" | sed "s/\.c$//").o"
        $CC -std=gnu11 -O1 -g $san $VENDOR $INC -c "$f" -o "$o"
        objs="$objs $o"
    done
    for f in net/tailscale/ts_state.c net/tailscale/ts_map.c \
             net/tailscale/ts_disco.c net/tailscale/ts_stun.c; do
        o="$OUT/$(basename "$f" .c).o"
        $CC -std=gnu11 -O1 -g $san $OUR $INC -c "$f" -o "$o"
        objs="$objs $o"
    done
    $CC -std=gnu11 -O1 -g $san $OUR $INC \
        tests/host/tailscale/host_shim.c tests/host/tailscale/test_tailscale.c \
        $objs -o "$OUT/test_tailscale"
}

if [ -n "${SANITIZE:-}" ]; then
    build "$SANITIZE"
    export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:detect_odr_violation=0}
    "$OUT/test_tailscale" "$@"
else
    for san in address undefined; do
        echo "== sanitizer pass: $san"
        build "-fsanitize=$san -fno-sanitize-recover=$san"
        ASAN_OPTIONS=detect_leaks=0:detect_odr_violation=0 "$OUT/test_tailscale" "$@"
    done
fi
echo "TAILSCALE_HOST_OK checks=${CHECKS:-see binary output}"
