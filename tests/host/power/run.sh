#!/bin/sh
# Host unit tests for services/power (state machine, governor) and
# drivers/board (RX8130 calendar helpers, BQ27220 data memory programming
# against a simulated gauge).  Uses the host C compiler.
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
OUT="$ROOT/build/power/host-tests"
mkdir -p "$OUT"
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$ROOT/services/power" -I"$ROOT/drivers/board" \
    "$ROOT/tests/host/power/test_pm.c" "$ROOT/services/power/pm_core.c" "$ROOT/drivers/board/rtc_util.c" \
    -o "$OUT/test_pm"
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$ROOT/drivers/board" \
    "$ROOT/tests/host/power/test_bq27220.c" "$ROOT/drivers/board/bq27220_cfg.c" \
    -o "$OUT/test_bq27220"
"$OUT/test_pm"
"$OUT/test_bq27220"
