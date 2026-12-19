#!/bin/sh
# GUI demo in the emulator (CZ_SELFTEST_GUI): builds build/gui-demo, walks
# through all demo pages/widgets, saves screenshots to build/gui/demo/ and
# checks the in-kernel results (PASS line, idle flush count).
# Usage: tests/host/gui/emu_demo.sh
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
cd "$ROOT"
python3 tools/build.py -B build/gui-demo -j4 -D CZ_SELFTEST_GUI | tail -1
D=build/gui/demo
mkdir -p $D
LOG=$D/demo.log
python3 tools/emu/czrun.py -k build/gui-demo/kernel8.img --timeout 20 --run "
wait guidemo: page 1; sleep 0.5; shot $D/1_primitives.png; key ENTER
wait guidemo: page 2; sleep 0.5; shot $D/2_fonts.png; key ENTER
wait guidemo: menu open; sleep 0.5; shot $D/3_menu.png; key DOWN; key DOWN; sleep 0.3; shot $D/4_menu_sel.png; key ENTER
wait guidemo: message open; sleep 0.3; shot $D/5_message.png; key ENTER
wait guidemo: input open; type Zero; sleep 0.3; shot $D/6_input.png; key ENTER
wait guidemo: password open; type secret1; sleep 0.3; shot $D/7_password.png; key ENTER
wait guidemo: confirm open; sleep 0.3; shot $D/8_confirm.png; key ENTER
wait guidemo: progress 50; shot $D/9_progress.png
wait guidemo: notices shown; sleep 0.3; shot $D/10_notices.png
wait guidemo: long menu open; sleep 0.3; key DOWN; shot $D/11_longmenu.png; key ESC
wait guidemo: done; shot $D/12_idle.png
key VOLUMEUP; sleep 0.3; shot $D/13_osd.png
key HOME; wait app guidemo exited; sleep 0.5; shot $D/14_home.png
" > $LOG 2>&1 || { tail -20 $LOG; echo "emu demo: czrun failed"; exit 1; }
grep -a "guidemo: idle" $LOG
if grep -aq "guidemo: PASS" $LOG && grep -aq "input -> 13 'cardputerZero'" $LOG && grep -aq "menu -> 2" $LOG \
   && grep -aq "confirm -> 1" $LOG; then
    echo "emu demo: PASS (screenshots in $D)"
else
    grep -a "guidemo" $LOG | tail -20
    echo "emu demo: FAIL"
    exit 1
fi
# HOME while a modal dialog is open: the app must quit within the timeout
python3 tools/emu/czrun.py -k build/gui-demo/kernel8.img --timeout 20 --run "
wait guidemo: page 1; key ENTER; wait guidemo: page 2; key ENTER; wait guidemo: menu open; sleep 0.3
key HOME; wait app guidemo exited; sleep 0.3" > $D/home.log 2>&1 || { tail $D/home.log; echo "emu demo: HOME FAIL"; exit 1; }
if grep -aq "did not quit" $D/home.log; then echo "emu demo: HOME FAIL (app hung)"; exit 1; fi
echo "emu demo: HOME during dialog PASS"
