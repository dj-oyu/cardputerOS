#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
python3 -B tests/host/shcache/test_shcache.py
mkdir -p build/shcache-host
${CC:-cc} -O1 -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Iinclude \
    ${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined} \
    tests/host/shcache/linked.c -o build/shcache-host/linked
build/shcache-host/linked
