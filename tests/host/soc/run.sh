#!/bin/sh
# Host unit tests for drivers/soc (macOS clang / any cc).
#   tests/host/soc/run.sh
# QEMU self test (mailbox, GPIO, RNG, clocks, DMA, I2C with a ds1338, SPI
# with a w25q32, watchdog reboot + power off):
#   tests/host/soc/qemu_test.sh
set -e
cd "$(dirname "$0")/../../.."
OUT=build/soc/host
mkdir -p "$OUT"
CC=${CC:-cc}
${CC} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -Wno-missing-field-initializers -fsanitize=address,undefined \
    -DCZ_SOC_HOST_TEST -Iinclude \
    drivers/soc/soc_calc.c drivers/soc/gpio.c drivers/soc/i2c.c drivers/soc/spi.c \
    tests/host/soc/test_soc.c -o "$OUT/test_soc"
"$OUT/test_soc"
