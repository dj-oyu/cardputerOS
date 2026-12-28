#!/bin/sh
# Host tests for the USB host stack (drivers/usb/usbh): the portable
# descriptor / string helpers, the HID report parser, and the CDC ECM driver (usbh_ecm.c,
# unmodified, through ecm_host.c) bound to the configuration descriptor of
# the Cardputer Zero's SR9900A against a scripted controller.
#   tests/host/usb_host/run.sh        (-v as argument: driver log)
set -e
cd "$(dirname "$0")/../../.."
OUT=build/usb-host/host
mkdir -p "$OUT"
CC=${CC:-cc}
${CC} -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -Wno-missing-field-initializers -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Idrivers/usb/usbh \
    drivers/usb/usbh/usbh_util.c drivers/usb/usbh/usbh_hidparse.c tests/host/usb_host/ecm_host.c tests/host/usb_host/test_usbh.c \
    -o "$OUT/test_usbh"
"$OUT/test_usbh" "$@"
