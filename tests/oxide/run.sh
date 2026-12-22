#!/usr/bin/env bash
# From the repository root. Requires a strict build/go-es (see README).
set -euo pipefail
export CROSS=aarch64-linux-gnu-
d=tests/oxide
w=build/oxide
mkdir -p "$w/out"
export CARGO_TARGET_DIR="$PWD/$w/target" RUSTFLAGS="-C target-cpu=cortex-a53"
mode=${1:-test}
features=()
layout=kernel/arch/linker.ld
if [[ $mode == pmu ]]; then
    features=(--features pmu)
    python3 "$d/prepare_pmu.py"
    layout=$w/layout.ld
elif [[ $mode == test ]]; then
    : "${HONO:?Set HONO to the Hono 4.12.15 package directory}"
    python3 -c 'import json,sys; p=json.load(open(sys.argv[1])); assert (p["name"],p["version"])==("hono","4.12.15")' "$HONO/package.json"
    python3 tools/tamago.py --out "$w/out" -DCZ_SELFTEST_TAMAGO -DCZ_POOL_RESIDENT \
      -DCZ_SELFTEST_TSGO -DCZ_SELFTEST_TSGO_CHECK -DCZ_SELFTEST_ESBUILD -DCZ_OXIDE_CZC
else
    echo "usage: bash tests/oxide/run.sh [test|pmu]" >&2
    exit 2
fi
cargo build --release --locked --offline --target aarch64-unknown-none \
    --manifest-path lib/oxide/Cargo.toml "${features[@]}"
cc=aarch64-linux-gnu-gcc
flags=(-O2 -mcpu=cortex-a53+nocrypto -ffreestanding -fno-pie -fno-pic -nostdinc -fno-stack-protector -ffunction-sections -fdata-sections -Iinclude -Iinclude/libc -isystem "$($cc -print-file-name=include)" -Ibuild/go-es/gen/lib_node -I"$w/out" -D__CARDPUTER_OS__=1 -DCZ_SELFTEST_TAMAGO -DCZ_POOL_RESIDENT -DCZ_SELFTEST_ESBUILD -DCZ_NODE)
if [[ $mode == pmu ]]; then flags+=(-DCZ_OXIDE_PMU); fi
$cc "${flags[@]}" -c "$d/probe.c" -o "$w/probe.o"
$cc "${flags[@]}" -c "$d/bridge.c" -o "$w/bridge.o"
$cc "${flags[@]}" -Wall -Werror -c lib/oxide/czc.c -o "$w/czc.o"
$cc -T "$layout" -nostdlib -static -Wl,--gc-sections,--wrap=cz_ts_query,--wrap=JS_NewContext,--wrap=JS_FreeContext,--no-warn-rwx-segments,-z,max-page-size=4096 -o "$w/kernel8.elf" "$w/probe.o" "$w/bridge.o" "$w/czc.o" build/go-es/obj/lib/tamago/entry.S.o build/go-es/gen/app_exports/table.o -Wl,--whole-archive $(awk '/^LOAD build\/go-es\/lib\// && !/liblib_tamago.a/{print $2}' build/go-es/kernel8.map) -Wl,--no-whole-archive "$w/target/aarch64-unknown-none/release/libcz_source.a" -lgcc
aarch64-linux-gnu-objcopy -O binary "$w/kernel8.elf" "$w/kernel8.img"
if [[ $mode == pmu ]]; then
    python3 -c 'import sys; sys.path.insert(0,"tools"); import build; print(build.stamp_build_id("build/oxide/kernel8.elf","build/oxide/kernel8.img"))' >/dev/null
    python3 tools/mkimage.py --emu --no-music --no-firmware -B build/go-es -o "$w/pmu.img" \
        --extra lib/node/sd=tools/node --extra "$d/pmu.mjs=test.mjs"
    python3 tools/emu/czrun.py -k "$w/kernel8.img" --sd "$w/pmu.img" --timeout 120 \
        --run 'wait boot complete; sleep 1; serial node /sd/test.mjs\n; waitnew pmu-ok; sleep 1' >"$w/pmu.log" 2>&1
    grep 'pmu-ok' "$w/pmu.log"
    exit
fi
run() {
    local phase=$1 marker=$2
    shift 2
    python3 tools/mkimage.py --emu --no-music --no-firmware -B build/go-es -o "$w/$phase.img" \
        --extra lib/node/sd=tools/node --extra "$d/app.ts=typed.ts" --extra "$d/$phase.mjs=test.mjs" \
        --extra "$HONO/dist=h" --extra "$HONO/LICENSE=h/LICENSE" "$@"
    python3 tools/emu/czrun.py -k "$w/kernel8.img" --sd "$w/$phase.img" --timeout 300 \
        --run "wait boot complete; sleep 1; serial node /sd/test.mjs\\n; waitnew $marker; sleep 1; serial netstat\\n; wait sockets: tcp 0 udp 0; sleep 0.4" >"$w/$phase.log" 2>&1
    grep "$marker" "$w/$phase.log"
    if grep -E 'oxide end .*live=[1-9]|oxide panic' "$w/$phase.log"; then exit 1; fi
}
run test cache-done --extra "$w/out/probe.bin=probe.bin"
mtype -i "$w/test.img@@1048576" ::typed.ts.czc >"$w/typed.ts.czc"
run reopen reopen-ok --extra "$w/typed.ts.czc=typed.ts.czc"

run guards guards-ok --extra "$w/out/probe.bin=probe.bin" --extra "$d/guards=guards"
