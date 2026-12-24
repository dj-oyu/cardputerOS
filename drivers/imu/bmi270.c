/* Bosch BMI270 accelerometer + gyroscope on I2C1 (0x68), with an optional
 * Bosch BMM150 magnetometer on the BMI270's auxiliary I2C master (0x10).
 * Hardware only.  Written from the BMI270 / BMM150 datasheets; register
 * sequences cross-checked with Bosch's SensorAPI and M5Stack's Linux overlay
 * (tools/cache/ref/).
 *
 * Boot: one CHIP_ID read (the chip powers up suspended).  First open: the
 * 8 KiB configuration ("feature engine" firmware, Bosch BMI270 SensorAPI,
 * BSD-3-Clause) is uploaded from the SD card unless the chip still has it
 * (warm reboot); the magnetometer is detected.  Open: accel 100 Hz +-8 g,
 * gyro 100 Hz +-2000 deg/s, temperature, magnetometer 25 Hz read by the
 * BMI270 itself ("data mode").  Close: all sensors off, advanced power save.
 * INT1/INT2 are not wired: a read fetches the newest sample, nothing runs
 * in between. */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/vfs.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <string.h>
#include "imu_priv.h"

#define ADDR            CZ_I2C_ADDR_BMI270
#define R_CHIP_ID       0x00
#define R_ERR_REG       0x02
#define R_STATUS        0x03
#define   ST_AUX_BUSY   (1u << 2)
#define R_AUX_DATA      0x04      /* 8 bytes, magnetometer data mode */
#define R_ACC_X         0x0C
#define R_INTERNAL_ST   0x21
#define R_TEMP          0x22
#define R_ACC_CONF      0x40
#define R_ACC_RANGE     0x41
#define R_GYR_CONF      0x42
#define R_GYR_RANGE     0x43
#define R_AUX_CONF      0x44
#define R_AUX_DEV_ID    0x4B
#define R_AUX_IF_CONF   0x4C
#define R_AUX_RD_ADDR   0x4D
#define R_AUX_WR_ADDR   0x4E
#define R_AUX_WR_DATA   0x4F
#define R_INIT_CTRL     0x59
#define R_INIT_ADDR_0   0x5B
#define R_INIT_DATA     0x5E
#define R_IF_CONF       0x6B
#define   IF_AUX_EN     (1u << 5)
#define R_PWR_CONF      0x7C
#define R_PWR_CTRL      0x7D
#define   PWR_AUX       (1u << 0)
#define   PWR_GYR       (1u << 1)
#define   PWR_ACC       (1u << 2)
#define   PWR_TEMP      (1u << 3)
#define R_CMD           0x7E

#define CONFIG_SIZE     8192
#define CHUNK           64
#define ACC_RANGE_G     8
#define GYR_RANGE_DPS   2000

/* BMM150 registers (behind the aux interface) */
#define M_CHIP_ID       0x40
#define M_DATA          0x42
#define M_POWER         0x4B
#define M_OPMODE        0x4C
#define M_REP_XY        0x51
#define M_REP_Z         0x52

static struct {
    bool configured, mag_probed, has_mag;
    bmm150_trim_t trim;
    imu_axes_t axes, mag_axes;
} st;

static int wr8(u8 reg, u8 v) { return cz_i2c_reg_write8(ADDR, reg, v); }
static int rd(u8 reg, u8 *buf, size_t n) { return cz_i2c_reg_read(ADDR, reg, buf, n); }
static int rd8(u8 reg, u8 *v) { return rd(reg, v, 1); }

/* ---- configuration upload ---------------------------------------------------- */
static int internal_status(u8 *v)
{
    int r = rd8(R_INTERNAL_ST, v);
    if (r == 0)
        *v &= 0x0F;
    return r;
}

static int upload_config(void)
{
    const char *path = cz_setting_get("imu.config", "/sd/firmware/bosch/bmi270-config.bin");
    char *blob = NULL;
    size_t len = 0;
    int r = cz_read_file(path, &blob, &len);
    if (r < 0) {
        CZ_LOGE(IMU_TAG, "bmi270: %s missing (run tools/fetch_firmware.py, then tools/mkimage.py)", path);
        return -CZ_ENOENT;
    }
    if (len != CONFIG_SIZE) {
        CZ_LOGE(IMU_TAG, "bmi270: %s has %u bytes, expected %u", path, (unsigned)len, CONFIG_SIZE);
        cz_free(blob);
        return -CZ_EINVAL;
    }
    u64 t0 = cz_time_us();
    /* soft reset: a known state, then no power save while loading */
    wr8(R_CMD, 0xB6);
    cz_sleep_ms(2);
    if ((r = wr8(R_PWR_CONF, 0x00)) < 0)
        goto out;
    cz_sleep_ms(1);                          /* >= 450 us after leaving power save */
    if ((r = wr8(R_INIT_CTRL, 0x00)) < 0)
        goto out;
    for (size_t off = 0; off < CONFIG_SIZE; off += CHUNK) {
        u8 a[2] = { (u8)((off / 2) & 0x0F), (u8)((off / 2) >> 4) };
        if ((r = cz_i2c_reg_write(ADDR, R_INIT_ADDR_0, a, 2)) < 0)
            goto out;
        if ((r = cz_i2c_reg_write(ADDR, R_INIT_DATA, (const u8 *)blob + off, CHUNK)) < 0)
            goto out;
    }
    if ((r = wr8(R_INIT_CTRL, 0x01)) < 0)
        goto out;
    /* the datasheet allows 20 ms; give it up to 200 ms */
    u8 s = 0;
    for (int i = 0; i < 20; i++) {
        cz_sleep_ms(10);
        if ((r = internal_status(&s)) < 0)
            goto out;
        if (s == 0x01)
            break;
    }
    if (s != 0x01) {
        CZ_LOGE(IMU_TAG, "bmi270: configuration not accepted (internal status 0x%x)", s);
        r = -CZ_EIO;
        goto out;
    }
    st.configured = true;
    CZ_LOGI(IMU_TAG, "bmi270: configuration loaded in %u ms", (unsigned)((cz_time_us() - t0) / 1000));
out:
    cz_free(blob);
    return r;
}

/* ---- magnetometer over the aux interface --------------------------------------- */
static int aux_wait(void)
{
    for (int i = 0; i < 50; i++) {
        u8 s;
        int r = rd8(R_STATUS, &s);
        if (r < 0)
            return r;
        if (!(s & ST_AUX_BUSY))
            return 0;
        cz_sleep_us(200);
    }
    return -CZ_ETIMEDOUT;
}

static int aux_write(u8 reg, u8 v)
{
    int r = wr8(R_AUX_WR_DATA, v);
    if (r == 0)
        r = wr8(R_AUX_WR_ADDR, reg);         /* writing the address starts it */
    if (r == 0)
        r = aux_wait();
    return r;
}

static int aux_read(u8 reg, u8 *buf, size_t n)   /* n <= 8 (manual burst = 8) */
{
    int r = wr8(R_AUX_RD_ADDR, reg);
    if (r == 0)
        r = aux_wait();
    if (r == 0)
        r = rd(R_AUX_DATA, buf, n);
    return r;
}

static int aux_enable(bool on)
{
    u8 v;
    int r = rd8(R_IF_CONF, &v);
    if (r < 0)
        return r;
    v = on ? (u8)(v | IF_AUX_EN) : (u8)(v & ~IF_AUX_EN);
    if ((r = wr8(R_IF_CONF, v)) < 0)
        return r;
    if (!on)
        return 0;
    if ((r = wr8(R_AUX_DEV_ID, CZ_I2C_ADDR_BMM150 << 1)) < 0)
        return r;
    return wr8(R_AUX_IF_CONF, 0x8F);        /* manual mode, 8-byte bursts */
}

static int mag_start(bool probe)
{
    int r = aux_enable(true);
    if (r < 0)
        return r;
    if ((r = aux_write(M_POWER, 0x01)) < 0)  /* suspend -> sleep */
        return r;
    cz_sleep_ms(3);
    if (probe) {
        u8 id = 0;
        if ((r = aux_read(M_CHIP_ID, &id, 1)) < 0)
            return r;
        if (id != BMM150_CHIP_ID) {
            CZ_LOGI(IMU_TAG, "bmi270: no BMM150 on the aux bus (id 0x%02x)", id);
            return -CZ_ENODEV;
        }
        u8 t5d[2], t62[4], t68[10];
        if ((r = aux_read(0x5D, t5d, 2)) < 0 || (r = aux_read(0x62, t62, 4)) < 0 ||
            (r = aux_read(0x68, t68, 8)) < 0 || (r = aux_read(0x70, t68 + 8, 2)) < 0)
            return r;
        bmm150_trim_parse(t5d, t62, t68, &st.trim);
    }
    /* "regular" preset: 9 XY / 15 Z repetitions, normal mode 25 Hz */
    if ((r = aux_write(M_REP_XY, 0x04)) < 0 || (r = aux_write(M_REP_Z, 0x0E)) < 0 ||
        (r = aux_write(M_OPMODE, 6u << 3)) < 0)
        return r;
    /* data mode: the BMI270 reads 8 bytes from 0x42 at 25 Hz into DATA_0..7 */
    if ((r = wr8(R_AUX_RD_ADDR, M_DATA)) < 0 || (r = wr8(R_AUX_CONF, 0x06)) < 0)
        return r;
    return wr8(R_AUX_IF_CONF, 0x03);
}

static void mag_stop(void)
{
    if (wr8(R_AUX_IF_CONF, 0x8F) == 0)
        aux_write(M_POWER, 0x00);            /* BMM150 suspend: < 1 uA */
    aux_enable(false);
}

/* ---- backend ------------------------------------------------------------------- */
/* Chip axes -> device axes (x right, y towards the top edge, z out of the
 * screen), measured on a Cardputer Zero V0.6 (HW_BRINGUP run 25):
 * - BMI270: flat screen up reads chip +z, standing on the bottom edge reads
 *   chip -x; device x follows from the right-handed axes.
 * - BMM150: turning the device in all directions, only this rotation keeps
 *   the angle between gravity and the field constant (sd 0.02, next 0.15). */
#define AXES_DEFAULT     "y,-x,z"
#define MAG_AXES_DEFAULT "y,x,-z"

static void load_axes(void)
{
    imu_axes_parse(AXES_DEFAULT, &st.axes);
    imu_axes_parse(MAG_AXES_DEFAULT, &st.mag_axes);
    const char *a = cz_setting_get("imu.axes", AXES_DEFAULT);
    if (imu_axes_parse(a, &st.axes) < 0)         /* leaves the default */
        CZ_LOGW(IMU_TAG, "imu.axes=%s: invalid, using %s", a, AXES_DEFAULT);
    a = cz_setting_get("imu.mag_axes", MAG_AXES_DEFAULT);
    if (imu_axes_parse(a, &st.mag_axes) < 0)         /* leaves the default */
        CZ_LOGW(IMU_TAG, "imu.mag_axes=%s: invalid, using %s", a, MAG_AXES_DEFAULT);
}

static int bmi_open(void)
{
    int r;
    u8 s = 0;
    load_axes();
    if (!st.configured) {
        /* still configured from before a warm reboot? */
        if (internal_status(&s) == 0 && s == 0x01)
            st.configured = true;
        else if ((r = upload_config()) < 0)
            return r;
    }
    if ((r = wr8(R_PWR_CONF, 0x00)) < 0)    /* no advanced power save while open */
        return r;
    cz_sleep_ms(1);
    if ((r = wr8(R_ACC_CONF, 0xA8)) < 0 ||   /* 100 Hz, normal averaging, performance */
        (r = wr8(R_ACC_RANGE, 0x02)) < 0 ||  /* +-8 g */
        (r = wr8(R_GYR_CONF, 0xA8)) < 0 ||   /* 100 Hz, normal filter, performance */
        (r = wr8(R_GYR_RANGE, 0x00)) < 0)    /* +-2000 deg/s */
        return r;
    u8 pwr = PWR_ACC | PWR_GYR | PWR_TEMP;
    if (!st.mag_probed || st.has_mag)
        pwr |= PWR_AUX;
    if ((r = wr8(R_PWR_CTRL, pwr)) < 0)
        return r;
    if (pwr & PWR_AUX) {
        r = mag_start(!st.mag_probed);
        if (!st.mag_probed) {
            st.mag_probed = true;
            st.has_mag = r == 0;
            if (st.has_mag)
                CZ_LOGI(IMU_TAG, "bmi270: BMM150 magnetometer found");
        }
        if (!st.has_mag) {
            aux_enable(false);
            wr8(R_PWR_CTRL, PWR_ACC | PWR_GYR | PWR_TEMP);
        }
    }
    cz_sleep_ms(50);                         /* gyro start-up time */
    u8 err = 0;
    if (rd8(R_ERR_REG, &err) == 0 && err)
        CZ_LOGW(IMU_TAG, "bmi270: ERR_REG 0x%02x after power up", err);
    return 0;
}

static i16 le16(const u8 *p) { return (i16)(u16)(p[0] | (p[1] << 8)); }

static int bmi_read(cz_imu_sample_t *s)
{
    u8 d[20];                                /* 0x04..0x17: aux, accel, gyro */
    int r = st.has_mag ? rd(R_AUX_DATA, d, 20) : rd(R_ACC_X, d + 8, 12);
    if (r < 0)
        return r;
    float a[3], g[3];
    for (int i = 0; i < 3; i++) {
        a[i] = bmi270_accel_g(le16(d + 8 + 2 * i), ACC_RANGE_G);
        g[i] = bmi270_gyro_dps(le16(d + 14 + 2 * i), GYR_RANGE_DPS);
    }
    imu_axes_apply(&st.axes, a, a);
    imu_axes_apply(&st.axes, g, g);
    s->ax = a[0]; s->ay = a[1]; s->az = a[2];
    s->gx = g[0]; s->gy = g[1]; s->gz = g[2];
    if (st.has_mag) {
        float m[3];
        if (bmm150_compensate(&st.trim, d, m)) {
            imu_axes_apply(&st.mag_axes, m, m);
            s->mx = m[0]; s->my = m[1]; s->mz = m[2];
            s->has_mag = true;
        }
    }
    u8 t[2];
    if (rd(R_TEMP, t, 2) == 0)
        s->temp_c = bmi270_temp_c(le16(t));
    return 0;
}

static void bmi_close(void)
{
    if (st.has_mag)
        mag_stop();
    wr8(R_PWR_CTRL, 0x00);                   /* accel, gyro, temp, aux off */
    wr8(R_PWR_CONF, 0x03);                   /* advanced power save (suspend) */
}

static const char *bmi_mag_name(void) { return st.has_mag ? "bmm150" : NULL; }
static bool bmi_configured(void) { return st.configured; }

static const cz_imu_backend_t bmi_backend = {
    .name = "bmi270", .open = bmi_open, .read = bmi_read, .close = bmi_close,
    .mag_name = bmi_mag_name, .configured = bmi_configured,
};

static int bmi270_probe(void)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        return 0;
    u8 id = 0;
    int r = -CZ_EIO;
    for (int i = 0; i < 2 && r < 0; i++)
        r = rd8(R_CHIP_ID, &id);
    if (r < 0 || id != BMI270_CHIP_ID) {
        CZ_LOGI(IMU_TAG, "no IMU at 0x%02x (%s): a Cardputer Zero Lite?", ADDR,
                r < 0 ? "no answer" : "unknown chip id");
        return 0;
    }
    CZ_LOGI(IMU_TAG, "bmi270 found (I2C1 0x%02x)", ADDR);
    cz_imu_register_backend(&bmi_backend);
    return 0;
}
CZ_INIT(bmi270_probe, CZ_INIT_DRIVER);
