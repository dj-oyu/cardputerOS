/* BQ27220 fuel gauge configuration (data memory programming), portable:
 * built into the kernel by drivers/board/bq27220.c and by the host tests
 * (tests/host/power) against a simulated gauge.
 *
 * Port of M5Stack's bq27xxx_battery.c (tools/cache/ref/m5stack-linux-dtoverlays/
 * modules/bq27220-1.0): bq27220_battery_clear_stuck_fcc(),
 * bq27220_battery_read_design_dt() and bq27220_battery_program_config() with
 * the CardputerZero v5 values (bq27220_v5.dts: 1750 mAh, 3.7 V).            */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Error codes (same values as -CZ_E*). */
#define BQC_EPERM     (-1)
#define BQC_EIO       (-5)
#define BQC_EINVAL    (-22)
#define BQC_ETIMEDOUT (-110)

typedef struct {
    /* write buf[0] = command/register, buf[1..] = data (one I2C transaction) */
    int  (*wr)(void *ctx, const uint8_t *buf, size_t len);
    /* write the register byte, repeated start, read len bytes */
    int  (*rd)(void *ctx, uint8_t reg, uint8_t *buf, size_t len);
    void (*sleep_ms)(void *ctx, unsigned ms);
    void (*log)(void *ctx, const char *msg);      /* may be NULL */
    void *ctx;
} bqc_bus_t;

typedef struct {
    int  design_mah;          /* DesignCapacity, also the "already configured" marker */
    int  design_mv;           /* Design Voltage                                     */
    int  fixed_edv0_mv;       /* Fixed EDV0 (vendor default 3000 when not in the DT) */
    bool external_ntc;        /* ti,use-external-ntc (not set on CardputerZero v5)   */
} bqc_pack_t;

/* CardputerZero v5 pack (bq27220_v5.dts). */
extern const bqc_pack_t bqc_cardputer_zero_v5;

/* Data memory addresses (TRM SLUUBD4A table 3-2, RAM section). */
#define BQC_DM_OP_CONFIG_A    0x9206
#define BQC_DM_FCC            0x929D   /* learned Full Charge Capacity */
#define BQC_DM_DESIGN_CAP     0x929F
#define BQC_DM_DESIGN_VOLTAGE 0x92A3
#define BQC_DM_FIXED_EDV0     0x92B4
#define BQC_DM_NEAR_FULL      0x926B
#define BQC_FCC_SEED_MAH      1350     /* vendor BQ27220_FCC_INIT_USE_RECOMMENDED */

/* MACDataSum: one's complement of the 8-bit sum of the two address bytes and
 * the data block (TRM 2.30 / vendor bq27220_battery_write_dm_reg). */
uint8_t bqc_dm_checksum(uint16_t addr, const uint8_t *data, size_t len);

/* FullChargeCapacity()/RemainingCapacity() > 32767: reset the gauge (MAC
 * RESET, unsealed).  Returns 0 nothing to do, 1 reset done, <0 error. */
int bqc_clear_stuck(const bqc_bus_t *b);

/* Program the gauge if DesignCapacity() != pack->design_mah (or force).
 * Returns 0 already configured, 1 programmed, <0 error (the gauge is left
 * sealed and out of CONFIG UPDATE whenever possible). */
int bqc_configure(const bqc_bus_t *b, const bqc_pack_t *pack, bool force);

/* Low-level helpers (exported for tests / the shell). */
int bqc_unseal(const bqc_bus_t *b);
int bqc_seal(const bqc_bus_t *b);
int bqc_read_dm16(const bqc_bus_t *b, uint16_t addr, uint16_t *val);
int bqc_read_dm8(const bqc_bus_t *b, uint16_t addr, uint8_t *val);
