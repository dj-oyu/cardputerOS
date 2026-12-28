#!/usr/bin/env bash
# Run CardputerOS in the CardputerZero emulator (device skin, keyboard, sound, NAT networking,
# simulated WiFi/Bluetooth).
#
# Usage: emu/run.sh [options]
#   -B DIR             kernel build directory (default build/default)
#   -k KERNEL          use this kernel8.img (skips the kernel build)
#   --sd IMG|none      SD card image (default DIR/sd.img, created with tools/mkimage.py if missing)
#   --fresh-sd         re-create the SD image (erases files stored on the emulated card)
#   --no-build         do not (re)build the kernel / bridge
#   --emulator PATH    cardputer-emu executable or .app (default tools/cache/emulator/build,
#                      then "/Applications/M5CardputerZero Emulator.app")
#   --hostfwd SPEC     extra host->guest forward, e.g. tcp:8080-:80 (repeatable)
#   --ssh-port N       host port for the guest sshd (default 2222)
#   --link-up          network link up from boot (without connecting to a simulated AP)
#   --battery PCT      simulated battery level (append c for charging: 40c)
#   --fw               emulate the boot firmware: boot the kernel the SD card selects
#                      (config.txt + os.txt, tryboot.txt after an update) on every (re)boot,
#                      so A/B updates over USB work (CZ_FIRMWARE=1; -k is then only used
#                      to create a missing SD image)
#   --fw-no-tryboot    --fw, but firmware without tryboot support
#   --no-usb           no USB device port (CZ_USB=0)
#   --lite             emulate the Cardputer Zero Lite: no camera, no IMU (CZ_MODEL=lite)
# USB: the PC side is tools/emu/usbhost.py (USB app -> Connect to PC, then
#   python3 tools/emu/usbhost.py copy FILE /FILE  or  python3 tools/usbupdate.py --emu FILE.czu)
# Any other CZ_* environment variable is passed through (see docs/modules/emu.md).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
BUILD=build/default
KERNEL="${CZ_KERNEL:-}"
SD="${CZ_SD:-}"
FRESH_SD=0
NO_BUILD=0
EMU="${CZ_EMULATOR:-}"
FWD="${CZ_HOSTFWD:-}"

while [ $# -gt 0 ]; do
    case "$1" in
        -B) BUILD="$2"; shift 2 ;;
        -k) KERNEL="$2"; shift 2 ;;
        --sd) SD="$2"; shift 2 ;;
        --fresh-sd) FRESH_SD=1; shift ;;
        --no-build) NO_BUILD=1; shift ;;
        --emulator) EMU="$2"; shift 2 ;;
        --hostfwd) FWD="${FWD:+$FWD,}$2"; shift 2 ;;
        --ssh-port) export CZ_SSH_PORT="$2"; shift 2 ;;
        --link-up) export CZ_NET_LINK=up; shift ;;
        --battery) export CZ_BATTERY="$2"; shift 2 ;;
        --fw) export CZ_FIRMWARE=1; shift ;;
        --fw-no-tryboot) export CZ_FIRMWARE=1 CZ_FW_NO_TRYBOOT=1; shift ;;
        --no-usb) export CZ_USB=0; shift ;;
        --lite) export CZ_MODEL=lite; shift ;;
        -h|--help) sed -n '2,25p' "$0"; exit 0 ;;
        *) echo "emu/run.sh: unknown option $1" >&2; exit 2 ;;
    esac
done

abspath() { case "$1" in /*) echo "$1" ;; *) echo "$ROOT/$1" ;; esac; }

# ---- emulator --------------------------------------------------------------------
if [ -z "$EMU" ]; then
    for c in "$ROOT/tools/cache/emulator/build/cardputer-emu" \
             "/Applications/M5CardputerZero Emulator.app" \
             "$HOME/Applications/M5CardputerZero Emulator.app"; do
        [ -e "$c" ] && { EMU="$c"; break; }
    done
fi
case "$EMU" in *.app) EMU="$EMU/Contents/MacOS/cardputer-emu" ;; esac
if [ -z "$EMU" ] || [ ! -x "$EMU" ]; then
    echo "==> emulator not found: building it (emu/build.sh)"
    "$ROOT/emu/build.sh"
    EMU="$ROOT/tools/cache/emulator/build/cardputer-emu"
fi

# ---- plugin ----------------------------------------------------------------------
PLUGIN="$ROOT/emu/build/libczbridge.dylib"
[ "$(uname)" = Darwin ] || PLUGIN="$ROOT/emu/build/libczbridge.so"
if [ "$NO_BUILD" = 0 ] || [ ! -f "$PLUGIN" ]; then
    if [ ! -f "$ROOT/emu/build/CMakeCache.txt" ]; then
        "$ROOT/emu/build.sh" --no-emulator
    else
        cmake --build "$ROOT/emu/build" -j4 >/dev/null
    fi
fi
[ -f "$PLUGIN" ] || { echo "emu/run.sh: plugin $PLUGIN was not built (see emu/build.sh output)" >&2; exit 1; }

# ---- kernel + SD card ------------------------------------------------------------
if [ -z "$KERNEL" ]; then
    KERNEL="$BUILD/kernel8.img"
    if [ "$NO_BUILD" = 0 ] || [ ! -f "$KERNEL" ]; then
        echo "==> building the kernel ($BUILD)"
        if ! python3 tools/build.py -B "$BUILD" -j4 | tail -3; then
            echo "warning: kernel build failed${KERNEL:+; using the existing $KERNEL if present}"
        fi
    fi
fi
[ -f "$KERNEL" ] || { echo "emu/run.sh: kernel $KERNEL not found" >&2; exit 1; }
KERNEL="$(abspath "$KERNEL")"

if [ "$SD" != none ]; then
    [ -n "$SD" ] || SD="$BUILD/sd.img"
    if [ -f tools/mkimage.py ] && { [ ! -f "$SD" ] || [ "$FRESH_SD" = 1 ]; }; then
        echo "==> creating SD card image $SD"
        python3 tools/mkimage.py --emu -B "$BUILD" -k "$KERNEL" -o "$SD" | tail -2 ||
            echo "warning: SD image creation failed, booting without SD card"
    fi
    [ -f "$SD" ] && SD="$(abspath "$SD")" || SD=none
fi
FW_NOTE=""
if [ "${CZ_FIRMWARE:-0}" = 1 ]; then
    [ "$SD" != none ] || { echo "emu/run.sh: --fw needs an SD card image (the firmware boots from it)" >&2; exit 1; }
    command -v mtype >/dev/null ||
        { echo "emu/run.sh: --fw needs mtools (brew install mtools)" >&2; exit 1; }
    OFF=$(python3 -c "import sys; sys.path.insert(0, 'tools/emu'); import czfw; print(czfw.partition_offset(sys.argv[1]))" "$SD")
    SLOT=$(MTOOLS_SKIP_CHECK=1 mtype -i "$SD@@$OFF" ::/os.txt 2>/dev/null | sed -n 's/^kernel=\([^ ]*\).*/\1/p' | head -1)
    FW_NOTE="firmware emulated: boots ${SLOT:-kernel8.img} from the SD card (os.txt); --fresh-sd puts $KERNEL in slot A"
fi

mkdir -p "$ROOT/build/emu/run"
export CZ_ROOT="$ROOT" CZ_KERNEL="$KERNEL" CZ_SD="$SD"
export CZ_SERIAL_LOG="${CZ_SERIAL_LOG:-$ROOT/build/emu/run/serial.log}"
[ -n "$FWD" ] && export CZ_HOSTFWD="$FWD"

echo "==> CardputerOS in the CardputerZero emulator"
echo "    kernel  $KERNEL"
echo "    sd      $SD"
echo "    serial  $CZ_SERIAL_LOG (also printed here; type here to use the serial shell)"
echo "    keys    type on your keyboard or click the skin; Cmd+P power button, Cmd+R reset"
echo "    ssh     ssh -p ${CZ_SSH_PORT:-2222} root@127.0.0.1 (when sshd runs; connect WiFi first)"
[ "${CZ_USB:-1}" = 0 ] ||
    echo "    usb     USB app -> Connect to PC, then: python3 tools/emu/usbhost.py copy FILE /FILE (or tools/usbupdate.py --emu FILE.czu)"
[ -z "$FW_NOTE" ] || echo "    boot    $FW_NOTE"
[ "${CZ_MODEL:-}" != lite ] || echo "    model   Cardputer Zero Lite (no camera, no IMU)"
exec "$EMU" "$PLUGIN"
