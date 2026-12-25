#!/bin/sh
# Host tests for drivers/usb (DWC2 device mode, macOS clang / any cc):
# the driver runs against a register-level model of the DWC_otg core
# (model.c) driven by a simulated USB host.  test_hc.c: the host
# controller's channel logic (dwc2_host.c, split transactions through a
# hub's transaction translator) against a scripted TT.
#   tests/host/usb_dwc2/run.sh        (-v as argument: driver log + shell output)
set -e
cd "$(dirname "$0")/../../.."
OUT=build/usb-dwc2/host
mkdir -p "$OUT"
CC=${CC:-cc}
${CC} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -Wno-missing-field-initializers -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DCZ_DWC2_HOST_TEST -Iinclude -Idrivers/usb -Itests/host/usb_dwc2 \
    drivers/usb/dwc2.c drivers/usb/dwc2_cmd.c \
    tests/host/usb_dwc2/model.c tests/host/usb_dwc2/test_dwc2.c -o "$OUT/test_dwc2"
"$OUT/test_dwc2" "$@"
${CC} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -Wno-missing-field-initializers -Wno-unused-function -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -DCZ_DWC2_HOST_TEST '-DCZ_DSB()=__sync_synchronize()' \
    -Iinclude -Idrivers/usb tests/host/usb_dwc2/test_hc.c -o "$OUT/test_hc"
"$OUT/test_hc" "$@"
