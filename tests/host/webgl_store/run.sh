#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
out=build/webgl-store
mkdir -p "$out"
"${CC:-cc}" -Iinclude -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined tests/host/webgl_store/store.c -o "$out/store"
"$out/store"
