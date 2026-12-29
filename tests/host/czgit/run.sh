#!/bin/sh
# Host tests of lib/czgit/gitpack.c (Git packs) against the installed git, with ASan/UBSan.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${CZ_TEST_OUT:-$ROOT/build/czgit/host}
CC=${CC:-cc}
mkdir -p "$OUT"
B="$ROOT/third_party/bearssl"
INC="-I$ROOT/include -I$ROOT/net/tls -I$ROOT/lib/czgit -I$ROOT/lib/crypto -I$B/inc -I$B/src"
for f in hash/sha1 codec/enc32be codec/dec32be; do
    $CC -std=gnu11 -O2 -w $INC -c "$B/src/$f.c" -o "$OUT/$(basename $f).o"
done
$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined $INC \
    "$ROOT/lib/czgit/gitpack.c" "$ROOT/net/tls/inflate.c" "$HERE/packtool.c" "$OUT"/sha1.o "$OUT"/enc32be.o "$OUT"/dec32be.o -o "$OUT/packtool"
python3 -I "$HERE/packs.py" "$OUT/packtool"

sed -n '/^\/\* ---- URLs/,/^#endif/p' "$ROOT/lib/czgit/remote.c" | sed '$d' > "$OUT/url_part.h"
echo 'int main(void) { char b[2]; return (int)strlcpy(b, "", 2); }' > "$OUT/has.c"
DEF=
$CC -include string.h -Werror=implicit-function-declaration "$OUT/has.c" -o "$OUT/has" 2> /dev/null || DEF=-DNEED_STRLCPY
$CC -std=gnu11 -O1 -g -Wall -Wextra -Wno-missing-field-initializers -fsanitize=address,undefined -fno-sanitize-recover=undefined $DEF $INC -I"$OUT" \
    "$HERE/url.c" "$ROOT/lib/libc/utf8.c" -o "$OUT/url"
"$OUT/url"
