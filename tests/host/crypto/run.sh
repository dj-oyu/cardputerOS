#!/bin/sh
# Host unit tests for lib/crypto (macOS clang or Linux gcc).
#   tests/host/crypto/run.sh          build + run all tests + Python cross-check
#   CZ_CRYPTO_SLOW=1 ...              also the 1,000,000-iteration X25519 test
#   tests/host/crypto/run.sh --bench  host benchmarks
#   tests/host/crypto/run.sh --openssh  compare chacha20-poly1305@openssh.com with
#                                       OpenSSH's cipher-chachapoly.c (needs network once)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${CZ_TEST_OUT:-$ROOT/build/crypto/host}
mkdir -p "$OUT"
CC=${CC:-cc}
SRCS="sha256.c sha512.c hmac.c chacha20.c poly1305.c chachapoly.c aead.c aes.c curve25519.c util.c drbg.c kat.c legacy.c"
CFLAGS="-std=c11 -O2 -g -Wall -Wextra -Werror -Wno-unused-function -I$ROOT/include -I$ROOT/lib/crypto -I$ROOT/third_party/monocypher -I$ROOT/third_party/bearssl/inc -I$HERE"
# BearSSL (third-party, the sources lib/bearssl/module.json builds): compiled without -Werror into one archive.
BR="$OUT/bearssl"
mkdir -p "$BR"
BRSRCS=$(python3 -c "import json,sys; print(' '.join(s.split('third_party/bearssl/src/')[1] for s in json.load(open(sys.argv[1]))['sources']))" "$ROOT/lib/bearssl/module.json")
BROBJS=""
for f in $BRSRCS; do
    o="$BR/$(echo "$f" | tr / _).o"
    if [ ! -f "$o" ] || [ "$ROOT/third_party/bearssl/src/$f" -nt "$o" ]; then
        $CC -std=c11 -O2 -g -w -I"$ROOT/third_party/bearssl/inc" -I"$ROOT/third_party/bearssl/src" -c "$ROOT/third_party/bearssl/src/$f" -o "$o"
    fi
    BROBJS="$BROBJS $o"
done
rm -f "$OUT/libbearssl.a"
ar rcs "$OUT/libbearssl.a" $BROBJS
FILES=""
for f in $SRCS; do FILES="$FILES $ROOT/lib/crypto/$f"; done
# Monocypher is third-party code: compile it without -Werror.
$CC -std=c11 -O2 -g -c "$ROOT/third_party/monocypher/monocypher.c" -o "$OUT/monocypher.o"
$CC -std=c11 -O2 -g -I"$ROOT/third_party/monocypher" -c "$ROOT/third_party/monocypher/optional/monocypher-ed25519.c" -o "$OUT/monocypher-ed25519.o"
$CC $CFLAGS $FILES "$HERE/host_random.c" "$HERE/test_crypto.c" "$OUT/monocypher.o" "$OUT/monocypher-ed25519.o" "$OUT/libbearssl.a" -o "$OUT/test_crypto"
# Same code without the SIMD ChaCha20 path (scalar fallback must agree too).
$CC $CFLAGS -DCZ_CRYPTO_NO_VECTOR $FILES "$HERE/host_random.c" "$HERE/test_crypto.c" "$OUT/monocypher.o" "$OUT/monocypher-ed25519.o" "$OUT/libbearssl.a" -o "$OUT/test_crypto_scalar"
if [ "$1" = "--openssh" ]; then
    # Interop check against OpenSSH's own cipher-chachapoly.c (fetched, not vendored).
    OSSH="$ROOT/build/crypto/openssh"
    mkdir -p "$OSSH"
    for f in cipher-chachapoly.c cipher-chachapoly.h chacha.c chacha.h poly1305.c poly1305.h; do
        [ -f "$OSSH/$f" ] || curl -sSfL -o "$OSSH/$f" \
            "https://raw.githubusercontent.com/openssh/openssh-portable/V_9_9_P1/$f"
    done
    $CC -O2 -w -I"$HERE/openssh_xcheck/stub" -I"$OSSH" -I"$ROOT/include" "$OSSH/cipher-chachapoly.c" \
        "$OSSH/chacha.c" "$OSSH/poly1305.c" "$HERE/openssh_xcheck/harness.c" \
        "$ROOT/lib/crypto/chacha20.c" "$ROOT/lib/crypto/poly1305.c" "$ROOT/lib/crypto/chachapoly.c" \
        "$ROOT/lib/crypto/util.c" -o "$OUT/openssh_xcheck"
    "$OUT/openssh_xcheck"
    exit $?
fi
if [ "$1" = "--bench" ]; then
    "$OUT/test_crypto" --bench
    exit 0
fi
"$OUT/test_crypto"
echo "-- scalar build (CZ_CRYPTO_NO_VECTOR)"
"$OUT/test_crypto_scalar" | tail -1
if command -v python3 >/dev/null 2>&1; then
    echo "-- cross-check against the pure-Python references (pyref.py, hashlib)"
    "$OUT/test_crypto" --emit 160 > "$OUT/xcheck.txt"
    python3 -I "$HERE/xcheck.py" "$OUT/xcheck.txt"
else
    echo "python3 not found: skipping cross-check"
fi
