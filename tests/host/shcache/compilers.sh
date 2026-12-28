#!/bin/sh
# Explicit two-compiler test, separate from single-toolchain host suites.
set -eu
cd "$(dirname "$0")/../../.."
out=build/shcache-compilers
for cc in gcc clang; do
    mkdir -p "$out/$cc"
    HOSTCC=$cc python3 tools/shader_pack.py --out "$out/$cc" -DCZ_SHADER_PACK
done
# Incremental builds depend on the .S source, not the .incbin operand.
python3 - "$out" <<'PY'
import hashlib
from pathlib import Path
import sys
for cc in ("gcc", "clang"):
    folder = Path(sys.argv[1]) / cc
    digest = hashlib.sha256((folder / "shaders.bin").read_bytes()).hexdigest()
    assert digest in (folder / "shader_blob.S").read_text()
PY
cmp "$out/gcc/shader_index.h" "$out/clang/shader_index.h"
cmp "$out/gcc/shaders.bin" "$out/clang/shaders.bin"
echo "GCC and Clang ZClaw shader packs match"
