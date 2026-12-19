#!/bin/sh
# Cross-module host test of the real-hardware USB path: drivers/usb (DWC2)
# + services/usb (dispatcher, gadget core, mass storage, `usbmsc` command)
# against the DWC2 register model of tests/host/usb_dwc2 (model.c, reused by
# path) and a 64 MiB RAM card "sd0" (MBR + FAT32 made with mtools).  The test
# plays the PC: enumeration, Bulk-Only Transport / SCSI, copying an update
# package onto the card, resets, suspend, eject, unplug, full speed.
#   tests/host/usb_stack/run.sh [-v]
set -e
cd "$(dirname "$0")/../../.."
OUT=build/usb-stack/host
mkdir -p "$OUT"
CC=${CC:-cc}
SANITIZE=${SANITIZE--fsanitize=address,undefined -fno-sanitize-recover=undefined}
# services/usb/udc.c and cmd_usbmsc.c are compiled through udc_host.c /
# cmd_usbmsc_host.c (unmodified sources #included: renamed gadget-side entry
# points for contract.c, host replacement of the ELF shell-command section).
build() {
    ${CC} -std=gnu11 -O1 -g $1 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
        -Wno-missing-field-initializers \
        -DCZ_DWC2_HOST_TEST -Iinclude -Idrivers/usb -Iservices/usb -Itests/host/usb_dwc2 -Itests/host/usb_stack \
        drivers/usb/dwc2.c drivers/usb/dwc2_cmd.c \
        tests/host/usb_stack/udc_host.c services/usb/gadget.c services/usb/msc.c tests/host/usb_stack/acm_host.c \
        tests/host/usb_stack/cmd_usbmsc_host.c tests/host/usb_stack/contract.c \
        tests/host/usb_dwc2/model.c \
        tests/host/usb_stack/shim.c tests/host/usb_stack/test_stack.c -o "$OUT/test_stack"
}
build "$SANITIZE" 2> "$OUT/cc.log" || { cat "$OUT/cc.log" >&2; echo "(building without sanitizers)"; build ""; }

# The card: LBA-stamped pattern + MBR (partition 1 = FAT32 LBA, 1 MiB .. 64 MiB),
# FAT32 formatted by mtools with a few files.  sd_pc.img = the same card after
# the PC copied an update package onto it (the test writes the difference over
# USB and checks that the card ends up identical).
PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"
export MTOOLS_SKIP_CHECK=1
if command -v mformat >/dev/null 2>&1 && command -v mcopy >/dev/null 2>&1; then
    "$OUT/test_stack" --mkdisk "$OUT/sd.img"
    P="$OUT/sd.img@@1M"
    mformat -i "$P" -F -c 1 -T 129024 -h 64 -s 32 -H 2048 -v CARDPUTER ::
    mmd -i "$P" ::/music ::/system
    mcopy -i "$P" README.md ::/README.TXT
    mcopy -i "$P" include/cz/usb_msc.h ::/system/usb_msc.h
    cp "$OUT/sd.img" "$OUT/sd_pc.img"
    head -c 307200 /dev/urandom > "$OUT/payload.czu"
    mmd -i "$OUT/sd_pc.img@@1M" ::/update
    mcopy -i "$OUT/sd_pc.img@@1M" "$OUT/payload.czu" ::/update/cardputeros-0.2.czu
    rm -f "$OUT/sd_out.img"
    "$OUT/test_stack" "$@" --images "$OUT/sd.img" "$OUT/sd_pc.img" "$OUT/sd_out.img"
    # an independent FAT implementation reads what went over USB
    O="$OUT/sd_out.img@@1M"
    cmp "$OUT/sd_out.img" "$OUT/sd_pc.img"
    mtype -i "$O" ::/update/cardputeros-0.2.czu | cmp - "$OUT/payload.czu"
    mtype -i "$O" ::/README.TXT | cmp - README.md
    mdir -i "$O" ::/update | grep -q "cardputeros-0.2.czu"
    echo "mtools: card image after the USB session is valid FAT32, update package intact"
else
    echo "(mtools not found: synthetic card without a file system)"
    "$OUT/test_stack" "$@"
fi
