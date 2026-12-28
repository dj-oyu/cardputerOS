/* Host tests for drivers/imu/imu_math.c.
 *
 * The orientation model is the emulator's (tools/emu/czsensors.py,
 * emu/core/sensors.c): pitch about the device x axis, then roll about the
 * new y axis, heading clockwise from magnetic north; the field points 30 uT
 * north and 35 uT down.  The BMM150 reference is written here in double
 * precision from the formulas of Bosch's BMM150 SensorAPI (BSD-3-Clause). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "imu_priv.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b, tol) (fabs((double)(a) - (double)(b)) <= (tol))
#define CHECK_NEAR(a, b, tol) do { checks++; if (!NEAR(a, b, tol)) { fails++; \
    printf("FAIL %s:%d: %s = %.5f, want %.5f (+-%g)\n", __FILE__, __LINE__, #a, (double)(a), (double)(b), (double)(tol)); } } while (0)

#define D2R 0.017453292519943295

/* ---- axes ------------------------------------------------------------------ */
static void test_axes(void)
{
    imu_axes_t m;
    float in[3] = { 1, 2, 3 }, out[3];
    CHECK(imu_axes_parse("x,y,z", &m) == 0);
    imu_axes_apply(&m, in, out);
    CHECK(out[0] == 1 && out[1] == 2 && out[2] == 3);

    CHECK(imu_axes_parse("-y,x,z", &m) == 0);
    imu_axes_apply(&m, in, out);
    CHECK(out[0] == -2 && out[1] == 1 && out[2] == 3);

    CHECK(imu_axes_parse(" +Z , -X,y ", &m) == 0);
    imu_axes_apply(&m, in, out);
    CHECK(out[0] == 3 && out[1] == -1 && out[2] == 2);

    /* in place */
    float v[3] = { 1, 2, 3 };
    CHECK(imu_axes_parse("z,x,y", &m) == 0);
    imu_axes_apply(&m, v, v);
    CHECK(v[0] == 3 && v[1] == 1 && v[2] == 2);

    imu_axes_t keep;
    imu_axes_identity(&keep);
    m = keep;
    static const char *bad[] = { "", "x,y", "x,x,z", "x,y,z,", "x,y,z,x", "a,b,c", "x;y;z", "--x,y,z",
                                 "x y z", "xy,z", NULL };
    for (int i = 0; bad[i]; i++) {
        CHECK(imu_axes_parse(bad[i], &m) == -CZ_EINVAL);
        CHECK(memcmp(&m, &keep, sizeof(m)) == 0);       /* untouched on error */
    }
    CHECK(imu_axes_parse(NULL, &m) == -CZ_EINVAL);
}

/* ---- BMI270 conversions ------------------------------------------------------ */
static void test_bmi270(void)
{
    CHECK_NEAR(bmi270_accel_g(16384, 2), 1.0, 1e-6);
    CHECK_NEAR(bmi270_accel_g(-32768, 2), -2.0, 1e-6);
    CHECK_NEAR(bmi270_accel_g(4096, 8), 1.0, 1e-6);
    CHECK_NEAR(bmi270_accel_g(2048, 16), 1.0, 1e-6);
    CHECK_NEAR(bmi270_gyro_dps(32767, 2000), 2000.0 * 32767 / 32768, 1e-3);
    CHECK_NEAR(bmi270_gyro_dps(-262, 125), -262 * 125.0 / 32768, 1e-4);
    CHECK_NEAR(bmi270_temp_c(0), 23.0, 1e-6);
    CHECK_NEAR(bmi270_temp_c(512), 24.0, 1e-6);
    CHECK_NEAR(bmi270_temp_c(-1024), 21.0, 1e-6);
    CHECK(bmi270_temp_c(BMI270_TEMP_INVALID) == -1000.0f);
}

/* ---- BMM150 ------------------------------------------------------------------- */
typedef struct {
    double x1, y1, x2, y2, z1, z2, z3, z4, xy1, xy2, xyz1;
} ref_trim_t;

static double ref_xy(const ref_trim_t *t, double raw, double rhall, double d1, double d2)
{
    double r = t->xyz1 * 16384.0 / rhall - 16384.0;
    double a = t->xy2 * (r * r / 268435456.0) + r * t->xy1 / 16384.0;
    return ((raw * ((a + 256.0) * (d2 + 160.0))) / 8192.0 + d1 * 8.0) / 16.0;
}

static double ref_z(const ref_trim_t *t, double raw, double rhall)
{
    double z0 = raw - t->z4, z1 = rhall - t->xyz1, z2 = t->z3 * z1;
    double z3 = t->z1 * rhall / 32768.0, z4 = t->z2 + z3;
    return ((z0 * 131072.0 - z2) / (z4 * 4.0)) / 16.0;
}

/* register bytes for x, y (13 bit), z (15 bit) and rhall (14 bit) */
static void pack(int x, int y, int z, int rhall, u8 d[8])
{
    u16 ux = (u16)(x * 8), uy = (u16)(y * 8), uz = (u16)(z * 2), ur = (u16)(rhall * 4);
    d[0] = (u8)(ux | 0x01); d[1] = (u8)(ux >> 8);   /* the low bits are self-test / status flags */
    d[2] = (u8)(uy | 0x01); d[3] = (u8)(uy >> 8);
    d[4] = (u8)(uz | 0x01); d[5] = (u8)(uz >> 8);
    d[6] = (u8)(ur | 0x03); d[7] = (u8)(ur >> 8);
}

static void test_bmm150(void)
{
    /* trim registers of a typical part, in register order */
    const u8 t5d[2] = { 0x00, 0xFF };                       /* x1 0, y1 -1 */
    const u8 t62[4] = { 0x00, 0x00, 0x1A, 0x1A };           /* z4 0, x2 26, y2 26 */
    const u8 t68[10] = { 0xFB, 0x02,                        /* z2 763 */
                         0xAB, 0x60,                        /* z1 24747 */
                         0x8D, 0x9B,                        /* xyz1 0x1B8D = 7053 (bit 15 ignored) */
                         0xF6, 0xFF,                        /* z3 -10 */
                         0xFD,                              /* xy2 -3 */
                         0x1D };                            /* xy1 29 */
    bmm150_trim_t t;
    bmm150_trim_parse(t5d, t62, t68, &t);
    CHECK(t.x1 == 0 && t.y1 == -1 && t.x2 == 26 && t.y2 == 26);
    CHECK(t.z1 == 24747 && t.z2 == 763 && t.z3 == -10 && t.z4 == 0);
    CHECK(t.xy1 == 29 && t.xy2 == -3 && t.xyz1 == 7053);

    ref_trim_t r = { 0, -1, 26, 26, 24747, 763, -10, 0, 29, -3, 7053 };
    static const int cases[][4] = {
        { 0, 0, 0, 6800 }, { 100, -100, 400, 6800 }, { -4000, 4095, -16000, 7053 },
        { 1234, -567, 8901, 6000 }, { -1, 1, -1, 8191 }, { 3000, 2000, -12000, 5000 },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const int *c = cases[i];
        u8 d[8];
        float ut[3];
        pack(c[0], c[1], c[2], c[3], d);
        CHECK(bmm150_compensate(&t, d, ut));
        double ex = ref_xy(&r, c[0], c[3], r.x1, r.x2), ey = ref_xy(&r, c[1], c[3], r.y1, r.y2);
        double ez = ref_z(&r, c[2], c[3]);
        CHECK_NEAR(ut[0], ex, 1e-3 + fabs(ex) * 1e-5);
        CHECK_NEAR(ut[1], ey, 1e-3 + fabs(ey) * 1e-5);
        CHECK_NEAR(ut[2], ez, 1e-3 + fabs(ez) * 1e-5);
    }
    /* sensitivity: about 0.3 uT per LSB on x/y; the sign is kept and z is
     * symmetric around its offset */
    u8 d[8];
    float a[3], b[3];
    pack(100, 100, 200, 6800, d);
    CHECK(bmm150_compensate(&t, d, a));
    pack(-100, -100, -200, 6800, d);
    CHECK(bmm150_compensate(&t, d, b));
    CHECK(a[0] > 20 && a[0] < 45 && b[0] < -20 && b[0] > -45);
    CHECK(a[2] > 0 && b[2] < 0);
    CHECK_NEAR(a[2] + b[2], 2 * ref_z(&r, 0, 6800), 1e-3);

    /* overflow and unusable data */
    pack(-4096, 0, 0, 6800, d);
    CHECK(!bmm150_compensate(&t, d, a));
    pack(0, -4096, 0, 6800, d);
    CHECK(!bmm150_compensate(&t, d, a));
    pack(0, 0, -16384, 6800, d);
    CHECK(!bmm150_compensate(&t, d, a));
    pack(0, 0, 0, 0, d);
    CHECK(!bmm150_compensate(&t, d, a));
    bmm150_trim_t z = t;
    z.xyz1 = 0;
    pack(1, 1, 1, 6800, d);
    CHECK(!bmm150_compensate(&z, d, a));
}

/* ---- tilt and heading --------------------------------------------------------- */
/* Device axes in world coordinates (east, north, up), as czsensors.orientation */
static void model(double pitch, double roll, double heading, cz_imu_sample_t *s)
{
    double p = pitch * D2R, r = roll * D2R, h = heading * D2R;
    double x[3] = { cos(h), -sin(h), 0 }, y[3] = { sin(h), cos(h), 0 }, z[3] = { 0, 0, 1 };
    double y2[3], z2[3], x3[3], z3[3];
    for (int i = 0; i < 3; i++) {
        y2[i] = y[i] * cos(p) + z[i] * sin(p);
        z2[i] = z[i] * cos(p) - y[i] * sin(p);
    }
    for (int i = 0; i < 3; i++) {
        x3[i] = x[i] * cos(r) - z2[i] * sin(r);
        z3[i] = z2[i] * cos(r) + x[i] * sin(r);
    }
    const double *ax[3] = { x3, y2, z3 };
    const double field[3] = { 0, 30, -35 };
    float a[3], m[3];
    for (int i = 0; i < 3; i++) {
        a[i] = (float)ax[i][2];
        m[i] = (float)(field[0] * ax[i][0] + field[1] * ax[i][1] + field[2] * ax[i][2]);
    }
    memset(s, 0, sizeof(*s));
    s->ax = a[0]; s->ay = a[1]; s->az = a[2];
    s->mx = m[0]; s->my = m[1]; s->mz = m[2];
    s->has_mag = true;
}

static double angdiff(double a, double b)
{
    double d = fmod(a - b + 540.0, 360.0) - 180.0;
    return fabs(d);
}

static void test_orientation(void)
{
    cz_imu_sample_t s;
    float pitch, roll;

    /* flat: a = (0, 0, 1), no "-0" */
    model(0, 0, 0, &s);
    CHECK_NEAR(s.az, 1.0, 1e-6);
    cz_imu_tilt(&s, &pitch, &roll);
    CHECK(pitch == 0.0f && !signbit(pitch));
    CHECK(roll == 0.0f && !signbit(roll));
    CHECK_NEAR(cz_imu_heading(&s), 0.0, 0.01);

    /* top edge up: +y; right side down: -x */
    model(30, 0, 0, &s);
    CHECK(s.ay > 0.49f && s.ay < 0.51f);
    model(0, 30, 0, &s);
    CHECK(s.ax < -0.49f && s.ax > -0.51f);

    /* pitch is exact everywhere, roll the angle of the x axis to the horizon */
    int n = 0, worst_h = 0;
    double max_h = 0;
    for (int p = -80; p <= 80; p += 10)
        for (int r = -80; r <= 80; r += 10)
            for (int h = 0; h < 360; h += 15) {
                model(p, r, h, &s);
                cz_imu_tilt(&s, &pitch, &roll);
                double want_roll = asin(cos(p * D2R) * sin(r * D2R)) / D2R;
                CHECK_NEAR(pitch, p, 0.01);
                CHECK_NEAR(roll, want_roll, 0.01);
                float hd = cz_imu_heading(&s);
                CHECK(hd >= 0.0f && hd < 360.0f);
                double e = angdiff(hd, h);
                if (e > max_h) {
                    max_h = e;
                    worst_h = h;
                }
                n++;
            }
    CHECK(max_h < 0.05);
    if (max_h >= 0.05)
        printf("  heading error %.3f deg (h %d)\n", max_h, worst_h);
    CHECK(n == 17 * 17 * 24);

    /* the heading follows clockwise rotation: 90 = east */
    model(0, 0, 90, &s);
    CHECK_NEAR(cz_imu_heading(&s), 90.0, 0.01);
    model(20, -10, 90, &s);
    CHECK_NEAR(cz_imu_heading(&s), 90.0, 0.01);
    model(0, 0, 359.5, &s);
    CHECK_NEAR(cz_imu_heading(&s), 359.5, 0.01);

    /* no magnetometer, free fall, field along gravity */
    model(0, 0, 0, &s);
    s.has_mag = false;
    CHECK(cz_imu_heading(&s) < 0);
    model(0, 0, 0, &s);
    s.ax = s.ay = s.az = 0;
    CHECK(cz_imu_heading(&s) < 0);
    model(0, 0, 0, &s);
    s.mx = 0; s.my = 0; s.mz = -40;
    CHECK(cz_imu_heading(&s) < 0);
    /* NULL outputs are allowed */
    cz_imu_tilt(&s, NULL, NULL);
}

/* ---- compass calibration (sphere fit) ---------------------------------------- */
static unsigned rng = 12345;
static double urand(void)      /* [0, 1) */
{
    rng = rng * 1103515245u + 12345u;
    return (double)((rng >> 8) & 0xFFFFFF) / 16777216.0;
}

/* n points on a sphere (centre o, radius r) with polar angle <= max_polar
 * from +z, uniform-ish; noise added per axis (uniform +-noise). */
static void fill_sphere(cz_imu_cal_t *c, int n, const double o[3], double r, double max_polar, double noise)
{
    cz_imu_cal_reset(c);
    for (int i = 0; i < n; i++) {
        double th = acos(1.0 - urand() * (1.0 - cos(max_polar))), ph = urand() * 2 * M_PI;
        float m[3] = { (float)(o[0] + r * sin(th) * cos(ph) + (urand() * 2 - 1) * noise),
                       (float)(o[1] + r * sin(th) * sin(ph) + (urand() * 2 - 1) * noise),
                       (float)(o[2] + r * cos(th) + (urand() * 2 - 1) * noise) };
        cz_imu_cal_add(c, m);
    }
}

static void test_calibration(void)
{
    cz_imu_cal_t c;
    float off[3], f;
    const double o[3] = { -13.0, 35.9, 2.5 };   /* the offset measured on a device */
    /* whole sphere, exact */
    fill_sphere(&c, 400, o, 46.1, M_PI, 0);
    CHECK(cz_imu_cal_solve(&c, off, &f) == 0);
    for (int i = 0; i < 3; i++)
        CHECK_NEAR(off[i], o[i], 0.01);
    CHECK_NEAR(f, 46.1, 0.01);
    /* only a cap of 60 degrees around +z: min / max would be far off, the fit is not */
    fill_sphere(&c, 300, o, 46.1, 60 * D2R, 0);
    CHECK(cz_imu_cal_solve(&c, off, &f) == 0);
    for (int i = 0; i < 3; i++)
        CHECK_NEAR(off[i], o[i], 0.05);
    CHECK_NEAR(f, 46.1, 0.05);
    /* a hemisphere with +-1.5 uT noise */
    fill_sphere(&c, 500, o, 46.1, 90 * D2R, 1.5);
    CHECK(cz_imu_cal_solve(&c, off, &f) == 0);
    for (int i = 0; i < 3; i++)
        CHECK_NEAR(off[i], o[i], 1.0);
    CHECK_NEAR(f, 46.1, 1.0);
    /* NULL field output is allowed */
    CHECK(cz_imu_cal_solve(&c, off, NULL) == 0);
    /* too few points */
    fill_sphere(&c, 7, o, 46.1, M_PI, 0);
    CHECK(cz_imu_cal_solve(&c, off, &f) == -CZ_EINVAL);
    /* one point repeated: no sphere */
    cz_imu_cal_reset(&c);
    for (int i = 0; i < 50; i++)
        cz_imu_cal_add(&c, (float[3]){ 10, 20, 30 });
    CHECK(cz_imu_cal_solve(&c, off, &f) == -CZ_EINVAL);
    /* a circle in one plane (device only turned flat): many spheres fit */
    cz_imu_cal_reset(&c);
    for (int i = 0; i < 72; i++)
        cz_imu_cal_add(&c, (float[3]){ (float)(o[0] + 40 * cos(i * 5 * D2R)), (float)(o[1] + 40 * sin(i * 5 * D2R)),
                                       (float)o[2] });
    CHECK(cz_imu_cal_solve(&c, off, &f) == -CZ_EINVAL);
}

int main(void)
{
    test_axes();
    test_bmi270();
    test_bmm150();
    test_orientation();
    test_calibration();
    printf("imu host tests: %d checks, %d failures\n", checks, fails);
    printf(fails ? "FAILED\n" : "PASSED\n");
    return fails ? 1 : 0;
}
