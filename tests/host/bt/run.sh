#!/bin/sh
# Host unit tests for the Bluetooth stack: links the portable HCI core, L2CAP,
# A2DP/SBC with the controller simulator (emu/sim/bt) and runs them with
# virtual time.  Usage: tests/host/bt/run.sh   (BT_TEST_VERBOSE=1 for logs)
set -e
cd "$(dirname "$0")/../../.."
OUT=build/bt/host
mkdir -p "$OUT"
CC=${CC:-cc}
WARN="-Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers"
SAN=${SAN:--fsanitize=address,undefined -fno-omit-frame-pointer}

# the simulator must stay plain C99 without dependencies (the emu bridge links it)
for f in emu/sim/bt/*.c; do
    $CC -std=c99 -pedantic -Wall -Wextra -Werror -c "$f" -o "$OUT/$(basename "$f" .c).sim.o"
done

BT_SRC="drivers/bt/hci_core.c drivers/bt/h4.c drivers/bt/l2cap.c drivers/bt/a2dp.c drivers/bt/avrcp.c drivers/bt/sdp.c drivers/bt/audio_auto.c"
BT_SRC="$BT_SRC drivers/bt/sbc_enc.c drivers/audio/util.c"   # util.c: volume curve (audio agent)
$CC -std=gnu11 -O1 -g $WARN $SAN -Iinclude -DBT_HOST_TEST \
    -o "$OUT/test_bt" $BT_SRC emu/sim/bt/bt_sim.c emu/sim/bt/sbc_dec.c \
    tests/host/bt/host_os.c tests/host/bt/test_bt.c tests/host/bt/test_a2dp.c -lm
"$OUT/test_bt"
