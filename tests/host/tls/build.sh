#!/bin/sh
# Builds the host test binaries of net/tls into $OUT with ASan/UBSan, and the test certificates.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${CZ_TEST_OUT:-$ROOT/build/tls/host}
CC=${CC:-cc}
SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
INC="-I$ROOT/include -I$ROOT/net/tls -I$ROOT/lib/crypto -I$ROOT/third_party/bearssl/inc -I$ROOT/third_party/monocypher -I$HERE"
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror $SAN $INC"
$CC --version | grep -q clang || CFLAGS="$CFLAGS -Wno-format-truncation"      # gcc: cutting off is what snprintf is for here
mkdir -p "$OUT/br"
# third-party and lib/crypto: optimised, no -Werror, no sanitizer (their own suites test them)
BRSRCS=$(python3 -c "import json,sys; print(' '.join(s.split('third_party/bearssl/src/')[1] for s in json.load(open(sys.argv[1]))['sources']))" "$ROOT/lib/bearssl/module.json")
for f in $BRSRCS; do
    o="$OUT/br/$(echo "$f" | tr / _).o"
    [ -f "$o" ] && [ ! "$ROOT/third_party/bearssl/src/$f" -nt "$o" ] ||
        $CC -std=gnu11 -O2 -g -w -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_RDRAND=0 -I"$ROOT/third_party/bearssl/inc" -I"$ROOT/third_party/bearssl/src" -c "$ROOT/third_party/bearssl/src/$f" -o "$o"
done
for f in sha256 sha512 hmac chacha20 poly1305 aes curve25519 util legacy; do
    $CC -std=gnu11 -O2 -g -w $INC -c "$ROOT/lib/crypto/$f.c" -o "$OUT/br/cz_$f.o"
done
$CC -std=gnu11 -O2 -w $INC -c "$ROOT/third_party/monocypher/monocypher.c" -o "$OUT/br/monocypher.o"
$CC -std=gnu11 -O2 -w $INC -c "$ROOT/third_party/monocypher/optional/monocypher-ed25519.c" -o "$OUT/br/monocypher-ed.o"
rm -f "$OUT/libdeps.a"
ar rcs "$OUT/libdeps.a" "$OUT"/br/*.o 2>/dev/null
T="$ROOT/net/tls"
$CC $CFLAGS -DTLS13_TEST "$T/tls13.c" "$T/tls13_keys.c" "$T/tls_util.c" "$HERE/host_shim.c" "$HERE/test_tls13.c" "$OUT/libdeps.a" -o "$OUT/test_tls13"
$CC $CFLAGS "$T/inflate.c" "$HERE/test_inflate.c" -lz -o "$OUT/test_inflate"
$CC $CFLAGS "$T/tls13.c" "$T/tls13_keys.c" "$T/tls_util.c" "$T/tls.c" "$T/ca.c" "$T/http.c" "$T/inflate.c" "$HERE/host_shim.c" "$HERE/host_http.c" "$OUT/libdeps.a" -o "$OUT/host_http"
sh "$HERE/pki.sh" "$OUT/pki"
echo "built: $OUT/{test_tls13,test_inflate,host_http}"
