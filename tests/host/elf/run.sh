#!/bin/sh
# Host test of the ELF app loader (services/elf/elf_load.c).  The fixture is a
# real AArch64 ELF app, built with the cross compiler by tools/mkelfapp.py
# (CROSS selects the toolchain as for tools/build.py); the loader runs on the
# host under ASan/UBSan.
set -e
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
OUT="${OUT:-$ROOT/build/elf/host}"
mkdir -p "$OUT"
python3 "$ROOT/tools/mkelfapp.py" --no-check -o "$OUT/fixture.elf" "$ROOT/tests/host/elf/fixture.c" >/dev/null
CC="${CC:-cc}"
CFLAGS="-DCZ_POOL_RESIDENT -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -g -O1 -fsanitize=address,undefined"
$CC $CFLAGS -I"$ROOT/include" -I"$ROOT/services/elf" \
    "$ROOT/tests/host/elf/test_elf.c" "$ROOT/services/elf/elf_load.c" -o "$OUT/test_elf"
"$OUT/test_elf" "$OUT/fixture.elf"
if [ -n "${LIBCZ:-}" ]; then "$OUT/test_elf" "$LIBCZ" --library; fi
$CC $CFLAGS -DCZ_HOST -I"$ROOT/include" -I"$ROOT/services/elf" -include "$ROOT/tests/host/elf/shim.h" \
    "$ROOT/tests/host/elf/test_policy.c" "$ROOT/services/elf/policy.c" "$ROOT/fs/path.c" -o "$OUT/test_policy"
"$OUT/test_policy"
$CC $CFLAGS -DCZ_HOST -I"$ROOT/include" -I"$ROOT/services/elf" "$ROOT/tests/host/elf/test_gpu.c" -o "$OUT/test_gpu"
"$OUT/test_gpu"
echo "elf host tests: OK"
