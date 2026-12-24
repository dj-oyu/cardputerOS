/* Motion sensor (owner: drivers/imu).
 *
 * Hardware: Bosch BMI270 accelerometer + gyroscope on I2C1 at 0x68, and on
 * newer boards a Bosch BMM150 magnetometer behind the BMI270's auxiliary I2C
 * master.  The Cardputer Zero Lite has no IMU: cz_imu_present() is false and
 * every other call returns -CZ_ENODEV.  In the emulator the host simulates
 * the sensor (CZPV_F_IMU); "Lite" emulation leaves it out.
 *
 * Axes are DEVICE axes: x points to the right (towards Enter), y towards the
 * top edge of the screen, z out of the keyboard.  A device lying flat on a
 * table reads a = (0, 0, +1 g).  Rotation is positive counter-clockwise
 * around an axis that points at the viewer (right-hand rule).
 *
 * Power: the chip sits in suspend (a few uA) until the first cz_imu_open().
 * On hardware the first open after boot uploads the BMI270's 8 KiB
 * configuration (/sd/firmware/bosch/bmi270-config.bin, from
 * tools/fetch_firmware.py) over the 100 kHz bus: about 1 s, once per boot.
 * The last cz_imu_close() suspends the sensors again.  There is no timer:
 * the sensors run at odr_hz and a read returns the newest sample.  When the
 * display goes to sleep an open IMU is suspended as well; the next
 * cz_imu_read() powers it up again (a few ms).
 * All calls: thread context.  Details: docs/modules/imu.md.              */
#pragma once
#include <cz/types.h>

typedef struct {
    float ax, ay, az;      /* acceleration in g                               */
    float gx, gy, gz;      /* rotation rate in degrees per second             */
    float mx, my, mz;      /* magnetic field in microtesla (has_mag only)     */
    float temp_c;          /* chip temperature in degrees C; -1000 = unknown  */
    u64   time_us;         /* cz_time_us() of the read                        */
    bool  has_mag;
} cz_imu_sample_t;

typedef struct {
    bool present;          /* an IMU was found at boot                        */
    const char *name;      /* "bmi270", "pv"; NULL when absent                */
    const char *mag_name;  /* "bmm150", "pv"; NULL: no magnetometer (or not
                              opened yet: it is detected by the first open)   */
    int  accel_range_g;    /* full scale while open: 8                        */
    int  gyro_range_dps;   /* 2000                                            */
    int  odr_hz;           /* accel/gyro output data rate: 100                */
    int  users;            /* open count                                      */
    bool configured;       /* BMI270 configuration uploaded (hardware)        */
    int  last_error;       /* last open / read error, 0 = none                */
    u32  reads, errors;    /* statistics                                      */
    bool suspended;        /* open, but powered down while the display sleeps */
    float mag_offset[3];   /* hard-iron offset subtracted from the field (uT) */
} cz_imu_info_t;

bool cz_imu_present(void);
void cz_imu_info(cz_imu_info_t *out);
/* Power the sensors up (counted: every successful open needs a close).
 * 0, -CZ_ENODEV (no IMU), -CZ_ENOENT (BMI270 configuration file missing),
 * -CZ_EIO / -CZ_ETIMEDOUT (bus or chip error). */
int  cz_imu_open(void);
/* The newest sample (device axes). 0 or -CZ_ENODEV / -CZ_EINVAL (not open) /
 * -CZ_EIO. */
int  cz_imu_read(cz_imu_sample_t *out);
void cz_imu_close(void);

/* Magnetometer hard-iron offset in uT (device axes), subtracted from every
 * reading: the field of the device's own magnets (speaker) and steel.  The
 * Level app measures it ("calibrate compass": turn the device in every
 * direction; offset = centre of the sphere fitted to the readings, see
 * cz_imu_cal_*).  save: also store it as setting imu.mag_offset ("x,y,z"),
 * which is loaded at boot. */
void cz_imu_set_mag_offset(const float off_ut[3], bool save);

/* Compass calibration (portable, drivers/imu/imu_math.c): add field readings
 * in uT without any offset (sample + the current offset), then solve a least
 * squares sphere |m - offset| = field.  Unlike the middle of min / max, the
 * centre needs no reading at the extremes of every axis.  solve returns
 * -CZ_EINVAL for fewer than 8 readings or when they do not span a sphere
 * (all on one plane or line). */
typedef struct {
    double n[4][4], v[4];
    u32    count;
} cz_imu_cal_t;
void cz_imu_cal_reset(cz_imu_cal_t *c);
void cz_imu_cal_add(cz_imu_cal_t *c, const float m_ut[3]);
int  cz_imu_cal_solve(const cz_imu_cal_t *c, float off_ut[3], float *field_ut);

/* Helpers on a sample (portable, drivers/imu/imu_math.c).
 * Pitch: nose (top edge) up is positive; roll: right side down is positive;
 * both in degrees, from the accelerometer only.  Heading: degrees clockwise
 * from magnetic north of the device's y axis, tilt compensated; < 0 when the
 * sample has no magnetometer. */
void  cz_imu_tilt(const cz_imu_sample_t *s, float *pitch_deg, float *roll_deg);
float cz_imu_heading(const cz_imu_sample_t *s);

/* ---- backends (drivers/imu internal) ---------------------------------------- */
typedef struct {
    const char *name;
    int  (*open)(void);                     /* power up, 0 or -CZ_E*           */
    int  (*read)(cz_imu_sample_t *s);       /* newest sample in device axes    */
    void (*close)(void);                    /* suspend                          */
    const char *(*mag_name)(void);          /* NULL: no magnetometer           */
    bool (*configured)(void);               /* optional                         */
} cz_imu_backend_t;
void cz_imu_register_backend(const cz_imu_backend_t *b);
