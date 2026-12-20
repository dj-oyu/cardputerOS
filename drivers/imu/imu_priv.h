/* drivers/imu private definitions.  imu_math.c is portable (host tested). */
#pragma once
#include <cz/types.h>
#include <cz/imu.h>

#define IMU_TAG "imu"

/* ---- axis mapping: chip axes -> device axes --------------------------------
 * A spec is three comma separated chip axes with an optional sign, giving
 * the device x, y and z: "x,y,z" (identity), "-y,x,z" (device x = -chip y,
 * device y = chip x, ...).  Every chip axis must be used exactly once.      */
typedef struct {
    u8 src[3];     /* chip axis index for device axis i */
    i8 sign[3];    /* +1 / -1 */
} imu_axes_t;
int  imu_axes_parse(const char *spec, imu_axes_t *out);   /* 0 or -CZ_EINVAL */
void imu_axes_identity(imu_axes_t *out);
void imu_axes_apply(const imu_axes_t *m, const float in[3], float out[3]);

/* ---- BMI270 raw conversions ---------------------------------------------- */
#define BMI270_CHIP_ID      0x24
#define BMI270_TEMP_INVALID (-32768)
float bmi270_accel_g(i16 raw, int range_g);         /* range 2/4/8/16 */
float bmi270_gyro_dps(i16 raw, int range_dps);      /* 125..2000 */
float bmi270_temp_c(i16 raw);                       /* -1000 if invalid */

/* ---- BMM150 trim data and compensation (Bosch BMM150 SensorAPI formulas,
 * BSD-3-Clause, see drivers/imu/LICENSE.bosch) ----------------------------- */
#define BMM150_CHIP_ID 0x32
typedef struct {
    i8  x1, y1, x2, y2;
    u16 z1;
    i16 z2, z3, z4;
    u8  xy1;
    i8  xy2;
    u16 xyz1;
} bmm150_trim_t;
/* Trim registers: t5d = regs 0x5D..0x5E, t62 = 0x62..0x65, t68 = 0x68..0x71. */
void bmm150_trim_parse(const u8 t5d[2], const u8 t62[4], const u8 t68[10], bmm150_trim_t *out);
/* data = the 8 bytes from register 0x42 (X, Y, Z, RHALL).  ut = microtesla.
 * Returns false when an axis overflowed or the data is unusable. */
bool bmm150_compensate(const bmm150_trim_t *t, const u8 data[8], float ut[3]);
