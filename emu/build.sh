#!/usr/bin/env bash
# Build everything needed to run CardputerOS in the CardputerZero emulator:
#   1. clone https://github.com/CardputerZero/emulator (pinned commit) into tools/cache/emulator
#   2. build the emulator (cardputer-emu) with CMake, dynamic SDL2/freetype from Homebrew
#   3. build emu/ : libczemu.a, czhelper, libczbridge.dylib (the plugin)
#
# Usage: emu/build.sh [--no-emulator]     (--no-emulator: only czhelper + plugin, needs the
#                                          emulator sources for the LVGL headers)
# Env:   CZ_EMULATOR_DIR (default tools/cache/emulator), JOBS (default 4)
# Needs: cmake, pkg-config, git, sdl2 (or sdl2-compat), freetype, libpng, libslirp, qemu
#        macOS: brew install cmake pkg-config sdl2 freetype libpng libslirp qemu
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
EMU_REPO="https://github.com/CardputerZero/emulator"
EMU_COMMIT="bd7848a19aba83f4b787eb293342b63a5a339a49"   # tested with CardputerOS (LVGL 9.5.0)
EMU_DIR="${CZ_EMULATOR_DIR:-$ROOT/tools/cache/emulator}"
JOBS="${JOBS:-4}"
BUILD_EMULATOR=1
[ "${1:-}" = "--no-emulator" ] && BUILD_EMULATOR=0

say() { printf '\033[1m==> %s\033[0m\n' "$*"; }
die() { printf 'emu/build.sh: error: %s\n' "$*" >&2; exit 1; }

for tool in cmake pkg-config git; do
    command -v "$tool" >/dev/null || die "$tool not found (macOS: brew install $tool)"
done
pkg-config --exists sdl2 || die "SDL2 not found (macOS: brew install sdl2)"
pkg-config --exists slirp || echo "warning: libslirp not found: no networking (brew install libslirp)"
command -v qemu-system-aarch64 >/dev/null || echo "warning: qemu-system-aarch64 not found (brew install qemu)"

# ---- 1. emulator sources -----------------------------------------------------
if [ ! -d "$EMU_DIR/.git" ]; then
    say "cloning $EMU_REPO -> $EMU_DIR"
    mkdir -p "$(dirname "$EMU_DIR")"
    # --recursive may fail on a nested launcher submodule (projects/Calculator points at a
    # commit missing upstream); the emulator only needs lib/lvgl and the launcher sources.
    git clone --recursive "$EMU_REPO" "$EMU_DIR" || true
    [ -d "$EMU_DIR/.git" ] || die "git clone failed"
fi
if [ "$(git -C "$EMU_DIR" rev-parse HEAD)" != "$EMU_COMMIT" ]; then
    say "checking out pinned emulator commit ${EMU_COMMIT:0:7}"
    git -C "$EMU_DIR" cat-file -e "$EMU_COMMIT^{commit}" 2>/dev/null || git -C "$EMU_DIR" fetch origin
    git -C "$EMU_DIR" checkout -q "$EMU_COMMIT"
fi
git -C "$EMU_DIR" submodule update --init lib/lvgl vendor/M5CardputerZero-Launcher
git -C "$EMU_DIR/vendor/M5CardputerZero-Launcher" submodule update --init --recursive >/dev/null 2>&1 || true
[ -f "$EMU_DIR/lib/lvgl/lvgl.h" ] || die "LVGL submodule missing in $EMU_DIR/lib/lvgl"

# ---- 2. the emulator -------------------------------------------------------------
EMU_BIN="$EMU_DIR/build/cardputer-emu"
if [ "$BUILD_EMULATOR" = 1 ]; then
    say "building the CardputerZero emulator"
    STATIC=OFF
    # the upstream static link needs a real libSDL2.a (sdl2-compat has none)
    [ -f /opt/homebrew/opt/sdl2/lib/libSDL2.a ] && [ ! -d /opt/homebrew/opt/sdl2-compat ] && STATIC=ON
    cmake -S "$EMU_DIR" -B "$EMU_DIR/build" -DCMAKE_BUILD_TYPE=Release -DEMU_MACOS_STATIC_DEPS=$STATIC >/dev/null
    cmake --build "$EMU_DIR/build" -j"$JOBS"
fi

# ---- 3. bridge -------------------------------------------------------------------
say "building emu/ (czemu core, czhelper, plugin)"
cmake -S "$ROOT/emu" -B "$ROOT/emu/build" -DCZ_EMULATOR_DIR="$EMU_DIR" >/dev/null
cmake --build "$ROOT/emu/build" -j"$JOBS"

PLUGIN="$ROOT/emu/build/libczbridge.dylib"
[ -f "$PLUGIN" ] || PLUGIN="$ROOT/emu/build/libczbridge.so"
echo
say "done"
echo "  emulator : $EMU_BIN"
echo "  plugin   : $PLUGIN"
echo "  helper   : $ROOT/emu/build/czhelper"
echo
echo "Run CardputerOS in the emulator (builds the kernel and SD image if needed):"
echo "  emu/run.sh"
echo "or by hand:"
echo "  CZ_KERNEL=build/default/kernel8.img CZ_SD=build/default/sd.img \\"
echo "      \"$EMU_BIN\" \"$PLUGIN\""
