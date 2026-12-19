#!/bin/sh
# QEMU self test of drivers/soc (CZ_SELFTEST_SOC):
#   mailbox, GPIO, RNG, clock manager, DMA mem->mem + IRQs, I2C (ds1338 on
#   BSC1 with repeated START + empty-bus NACKs), SPI (w25q32 JEDEC id, DMA
#   path), watchdog reboot (second boot) and watchdog power off (QEMU exits).
set -e
cd "$(dirname "$0")/../../.."
python3 tools/build.py -B build/soc/st -j4 -D CZ_SELFTEST_SOC
timeout 90 python3 tools/emu/czrun.py -k build/soc/st/kernel8.img --timeout 40 \
    --expect "SOC SELFTEST REBOOT OK" \
    --qemu-arg=-device --qemu-arg=ds1338,bus=i2c-bus.1,address=0x68 \
    --qemu-arg=-device --qemu-arg=w25q32,bus=spi | tee build/soc/qemu_selftest.log
grep -q "SOC SELFTEST PASSED" build/soc/qemu_selftest.log
grep -q "watchdog power off now" build/soc/qemu_selftest.log
echo "soc QEMU selftest: PASSED"
