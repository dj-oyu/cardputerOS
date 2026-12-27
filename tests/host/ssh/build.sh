#!/bin/sh
# Builds the host test binaries for net/ssh into $OUT (default build/ssh/host).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${CZ_TEST_OUT:-$ROOT/build/ssh/host}
mkdir -p "$OUT"
CC=${CC:-cc}
CRYPTO="sha256.c sha512.c hmac.c chacha20.c poly1305.c chachapoly.c aes.c curve25519.c util.c"
SSH="buf.c key.c transport.c chan.c server.c client.c sftp.c"
CFLAGS="-std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -DCZ_SSH_HOST=1 -I$ROOT/include -I$ROOT/net/ssh -I$ROOT/lib/crypto -I$ROOT/third_party/monocypher -I$HERE"
[ "$(uname)" = Darwin ] || CFLAGS="$CFLAGS -Wno-restrict -Wno-unknown-warning-option"   # gcc, wrong about snprintf
[ -n "$SANITIZE" ] && CFLAGS="$CFLAGS -fsanitize=address,undefined -fno-omit-frame-pointer"
# third-party / other agents' code: no -Werror, built once per run
for f in $CRYPTO; do $CC $CFLAGS -w -c "$ROOT/lib/crypto/$f" -o "$OUT/crypto_${f%.c}.o"; done
$CC $CFLAGS -w -c "$ROOT/third_party/monocypher/monocypher.c" -o "$OUT/monocypher.o"
$CC $CFLAGS -w -c "$ROOT/third_party/monocypher/optional/monocypher-ed25519.c" -o "$OUT/monocypher-ed25519.o"
OBJS="$OUT/crypto_*.o $OUT/monocypher.o $OUT/monocypher-ed25519.o"
SRCS=""
for f in $SSH; do SRCS="$SRCS $ROOT/net/ssh/$f"; done
for prog in unit host_sshd host_ssh; do
    $CC $CFLAGS -Werror $SRCS "$HERE/os_posix.c" "$HERE/$prog.c" $OBJS -o "$OUT/$prog" -lpthread
done
echo "built: $OUT/{unit,host_sshd,host_ssh}"
