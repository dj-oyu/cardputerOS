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
    [ "$f" = emu/sim/bt/aac_dec.c ] && continue                # needs the kernel's codec headers
    $CC -std=c99 -pedantic -Wall -Wextra -Werror -c "$f" -o "$OUT/$(basename "$f" .c).sim.o"
done

BT_SRC="drivers/bt/hci_core.c drivers/bt/h4.c drivers/bt/l2cap.c drivers/bt/a2dp.c drivers/bt/avrcp.c drivers/bt/sdp.c drivers/bt/audio_auto.c drivers/bt/hid.c drivers/bt/smp.c drivers/bt/gatt.c drivers/bt/hfp.c"
BT_SRC="$BT_SRC drivers/bt/sbc_enc.c drivers/audio/util.c"   # util.c: volume curve (audio agent)
BT_SRC="$BT_SRC drivers/usb/usbh/usbh_hidparse.c"            # HID reports, shared with USB
# LE pairing uses lib/crypto (AES, P-256 from BearSSL)
CR=""
for f in sha256 sha512 hmac chacha20 poly1305 chachapoly aead aes curve25519 util drbg kat legacy; do CR="$CR lib/crypto/$f.c"; done
BR="$OUT/bearssl"                      # only the files of the kernel: without the x86 variants
mkdir -p "$BR"
BROBJS=""
for f in $(python3 -c "import json; print(' '.join(s.split('third_party/bearssl/src/')[1] for s in json.load(open('lib/bearssl/module.json'))['sources']))"); do
    o="$BR/$(echo "$f" | tr / _).o"
    [ -f "$o" ] && [ "$o" -nt "third_party/bearssl/src/$f" ] ||
        $CC -std=gnu11 -O2 -w -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_RDRAND=0 -Ithird_party/bearssl/inc -Ithird_party/bearssl/src -c "third_party/bearssl/src/$f" -o "$o"
    BROBJS="$BROBJS $o"
done
MC="$OUT/monocypher.o $OUT/monocypher-ed25519.o"
$CC -std=c11 -O2 -w -c third_party/monocypher/monocypher.c -o "$OUT/monocypher.o"
$CC -std=c11 -O2 -w -Ithird_party/monocypher -c third_party/monocypher/optional/monocypher-ed25519.c -o "$OUT/monocypher-ed25519.o"
$CC -std=gnu11 -O1 -g $WARN $SAN -Iinclude -Ithird_party/minimp3 -Ilib/crypto -Ithird_party/monocypher -Ithird_party/bearssl/inc -DBT_HOST_TEST \
    -o "$OUT/test_bt" $BT_SRC $CR $BROBJS $MC emu/sim/bt/bt_sim.c emu/sim/bt/sim_ble.c emu/sim/bt/sim_hfp.c emu/sim/bt/aac_dec.c \
    lib/codecs/aac.c lib/codecs/aac_tables.c lib/codecs/aac_enc.c emu/sim/bt/sbc_dec.c \
    tests/host/crypto/host_random.c \
    tests/host/bt/host_os.c tests/host/bt/test_bt.c tests/host/bt/test_a2dp.c tests/host/bt/test_hid.c -lm
"$OUT/test_bt"
