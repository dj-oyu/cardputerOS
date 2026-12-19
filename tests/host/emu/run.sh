#!/usr/bin/env bash
# Host tests of the emulator bridge (emu/).
#   tests/host/emu/run.sh            unit tests + czhelper integration (no QEMU, no window)
#   tests/host/emu/run.sh --gui [-k kernel8.img]
#                                    also launch the emulator with the plugin for ~15 s
#   tests/host/emu/run.sh --guest -k kernel8.img
#                                    also boot the guest headless with czrun --net (WiFi sim,
#                                    DHCP, ping, AP loss/reconnect, ssh banner through the forward)
#   tests/host/emu/run.sh --update -k kernel8.img [--kernel-b kernel8.img]
#                                    also an OS update over USB in the GUI emulator (firmware
#                                    mode, USB app keys, usbhost.py copy, tryboot, commit);
#                                    kernel B is linked again unless --kernel-b is given
# The default part includes test_fw.py: the core's boot firmware emulation (czfw.py select,
# fake QEMU: tryboot, watchdog, commit), registry, usbhost.py attach + lock.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
cd "$ROOT"
GUI=0
GUEST=0
UPDATE=0
KERNEL_B=""
KERNEL="build/default/kernel8.img"
while [ $# -gt 0 ]; do
    case "$1" in
        --gui) GUI=1; shift ;;
        --guest) GUEST=1; shift ;;
        --update) UPDATE=1; shift ;;
        --kernel-b) KERNEL_B="$2"; shift 2 ;;
        -k) KERNEL="$2"; shift 2 ;;
        *) echo "unknown option $1"; exit 2 ;;
    esac
done

[ -f emu/build/CMakeCache.txt ] || cmake -S emu -B emu/build >/dev/null
cmake --build emu/build -j4 --target czhelper czemu_unit_tests >/dev/null
echo "== unit tests"
emu/build/czemu_unit_tests
echo "== czhelper integration (fake guest)"
python3 tests/host/emu/test_helper.py
echo "== boot firmware emulation + USB attach (czfw.py select, fake QEMU)"
python3 tests/host/emu/test_fw.py
if [ "$GUEST" = 1 ]; then
    echo "== guest networking (czrun --net): WiFi sim, DHCP, ping, AP loss + reconnect, ssh forward"
    python3 tools/emu/czrun.py -k "$KERNEL" --net --quiet --timeout 30 --run '
        wait boot complete; sleep 1
        serial wifi connect CardputerNet cardputer\n; waitnew pv0: ip 10.0.2.15
        serial ping -c 1 10.0.2.2\n; waitnew 1 received
        ap_down CardputerNet; waitnew link lost
        ap_up CardputerNet; waitnew connected to .CardputerNet
        wait sshd: listening
        host (sleep 2) | nc -w 4 127.0.0.1 $SSH_PORT | head -c 40 | grep -aq SSH-2.0' \
        && echo "PASS guest WiFi + DHCP + ping + reconnect + ssh banner via forward"
fi
if [ "$GUI" = 1 ]; then
    echo "== emulator plugin (GUI)"
    cmake --build emu/build -j4 >/dev/null
    python3 tests/host/emu/test_plugin.py -k "$KERNEL"
fi
if [ "$UPDATE" = 1 ]; then
    echo "== OS update over USB in the GUI emulator (firmware mode)"
    cmake --build emu/build -j4 >/dev/null
    python3 tests/host/emu/test_update_gui.py -k "$KERNEL" ${KERNEL_B:+--kernel-b "$KERNEL_B"}
fi
echo "all emu tests passed"
