#!/usr/bin/env bash
# Diagnostic only. Use the strict build/czc configuration in docs/modules/apps.md.
set -euo pipefail
w=build/oxcheck
manifest=lib/oxide/Cargo.toml
bridge=tests/oxide/bridge.c
adapter=tests/oxide/zcode-open.c
if [[ -n ${SIX_CZC:-} ]]; then
    args=("$SIX_CZC")
    if [[ ${TRACE_FIELDS:-0} == 1 ]]; then args+=(--fields); fi
    if [[ ${TRACE_CALLS:-0} == 1 ]]; then args+=(--calls); fi
    if [[ ${TRACE_HINTS:-0} == 1 ]]; then args+=(--audit); fi
    python3 tests/oxide/six.py "${args[@]}"
    bridge=build/hint-trace/six.c
    manifest=build/hint-trace/lib/oxide/Cargo.toml
    w=build/oxsix
    adapter=
elif [[ -n ${CAPACITY_TEST:-} ]]; then
    case "$CAPACITY_TEST" in
        detail) python3 tests/oxide/trace-capacity.py ;;
        timing) python3 tests/oxide/trace-capacity.py --timing ;;
        retention) python3 tests/oxide/trace-capacity.py --timing --retention ;;
        *) echo "CAPACITY_TEST must be detail, timing or retention" >&2; exit 2 ;;
    esac
    bridge=build/hint-trace/capacity.c
    manifest=build/hint-trace/lib/oxide/Cargo.toml
    w=build/oxcapacity
elif [[ ${TRACE_HINTS:-0} == 1 ]]; then
    python3 tests/oxide/trace-hints.py
    manifest=build/hint-trace/lib/oxide/Cargo.toml
    w=build/oxtrace
fi
mkdir -p "$w"
export CARGO_TARGET_DIR="$PWD/$w/target" RUSTFLAGS="-C target-cpu=cortex-a53"
cargo build --release --locked --offline --target aarch64-unknown-none --manifest-path "$manifest"
cc=aarch64-linux-gnu-gcc
flags=(-O2 -mcpu=cortex-a53+nocrypto -ffreestanding -fno-pie -fno-pic -nostdinc -fno-stack-protector
       -ffunction-sections -fdata-sections -Iinclude -Iinclude/libc -isystem "$($cc -print-file-name=include)"
       -Ibuild/czc/gen/lib_node -D__CARDPUTER_OS__=1 -DCZ_NODE)
$cc "${flags[@]}" -c "$bridge" -o "$w/bridge.o"
$cc "${flags[@]}" -Wall -Werror -c lib/oxide/czc.c -o "$w/czc.o"
objects=()
if [[ -n $adapter ]]; then
    $cc "${flags[@]}" -Wall -Werror -c "$adapter" -o "$w/open.o"
    objects+=("$w/open.o")
fi
# Keep the editor compiler but use the diagnostic cache opener. No compile fallback.
$cc -T kernel/arch/linker.ld -nostdlib -static \
    -Wl,--gc-sections,--wrap=JS_NewContext,--wrap=JS_FreeContext,--no-warn-rwx-segments,-z,max-page-size=4096 \
    -o "$w/kernel8.elf" "${objects[@]}" "$w/bridge.o" "$w/czc.o" \
    build/czc/obj/lib/tamago/{entry.S,probe.c}.o build/czc/gen/app_exports/table.o \
    -Wl,--whole-archive $(awk '/^LOAD build\/czc\/lib\// && !/liblib_tamago.a/{print $2}' build/czc/kernel8.map) \
    -Wl,--no-whole-archive "$w/target/aarch64-unknown-none/release/libcz_source.a" -lgcc
aarch64-linux-gnu-objcopy -O binary "$w/kernel8.elf" "$w/kernel8.img"
python3 -c 'import sys; sys.path.insert(0,"tools"); import build; print(build.stamp_build_id(sys.argv[1],sys.argv[2]))' "$w/kernel8.elf" "$w/kernel8.img"
