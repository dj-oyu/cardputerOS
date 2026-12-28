/* Portable IMU helpers: axis mapping, BMI270 unit conversion, BMM150
 * compensation, tilt and heading.  No hardware access (host tested in
 * tests/host/imu).
 *
 * The BMM150 compensation follows the floating point formulas of Bosch
 * Sensortec's BMM150 SensorAPI (Copyright (c) 2020 Bosch Sensortec GmbH,
 * BSD-3-Clause; licence text: drivers/imu/LICENSE.bosch).              */
#include "imu_priv.h"
#include <math.h>
#include <string.h>

#define RAD2DEG 57.29577951f

/* ---- axis mapping ------------------------------------------------------------- */
void imu_axes_identity(imu_axes_t *out)
{
    for (int i = 0; i < 3; i++) {
        out->src[i] = (u8)i;
        out->sign[i] = 1;
    }
}

int imu_axes_parse(const char *spec, imu_axes_t *out)
{
    imu_axes_t m;
    unsigned used = 0;
    const char *p = spec;
    if (!p)
        return -CZ_EINVAL;
    for (int i = 0; i < 3; i++) {
        while (*p == ' ')
            p++;
        int sign = 1;
        if (*p == '-' || *p == '+') {
            sign = *p == '-' ? -1 : 1;
            p++;
        }
        int ax;
        switch (*p) {
        case 'x': case 'X': ax = 0; break;
        case 'y': case 'Y': ax = 1; break;
        case 'z': case 'Z': ax = 2; break;
        default: return -CZ_EINVAL;
        }
        p++;
        if (used & (1u << ax))
            return -CZ_EINVAL;
        used |= 1u << ax;
        m.src[i] = (u8)ax;
        m.sign[i] = (i8)sign;
        while (*p == ' ')
            p++;
        if (i < 2) {
            if (*p != ',')
                return -CZ_EINVAL;
            p++;
        }
    }
    if (*p)
        return -CZ_EINVAL;
    *out = m;
    return 0;
}

void imu_axes_apply(const imu_axes_t *m, const float in[3], float out[3])
{
    float t[3];
    for (int i = 0; i < 3; i++)
        t[i] = in[m->src[i]] * (float)m->sign[i];
    memcpy(out, t, sizeof(t));
}

/* ---- BMI270 ---------------------------------------------------------------- */
float bmi270_accel_g(i16 raw, int range_g)
{
    return (float)raw * (float)range_g / 32768.0f;
}

float bmi270_gyro_dps(i16 raw, int range_dps)
{
    return (float)raw * (float)range_dps / 32768.0f;
}

float bmi270_temp_c(i16 raw)
{
    if (raw == BMI270_TEMP_INVALID)
        return -1000.0f;
    return 23.0f + (float)raw / 512.0f;
}

/* ---- BMM150 ---------------------------------------------------------------- */
void bmm150_trim_parse(const u8 t5d[2], const u8 t62[4], const u8 t68[10], bmm150_trim_t *o)
{
    o->x1 = (i8)t5d[0];
    o->y1 = (i8)t5d[1];
    o->z4 = (i16)(u16)(t62[0] | (t62[1] << 8));
    o->x2 = (i8)t62[2];
    o->y2 = (i8)t62[3];
    o->z2 = (i16)(u16)(t68[0] | (t68[1] << 8));
    o->z1 = (u16)(t68[2] | (t68[3] << 8));
    o->xyz1 = (u16)(t68[4] | ((t68[5] & 0x7F) << 8));
    o->z3 = (i16)(u16)(t68[6] | (t68[7] << 8));
    o->xy2 = (i8)t68[8];
    o->xy1 = t68[9];
}

static float comp_xy(const bmm150_trim_t *t, i16 raw, u16 rhall, i8 d1, i8 d2)
{
    float r = (float)t->xyz1 * 16384.0f / (float)rhall - 16384.0f;
    float a = (float)t->xy2 * (r * r / 268435456.0f) + r * (float)t->xy1 / 16384.0f;
    float b = ((float)raw * ((a + 256.0f) * ((float)d2 + 160.0f))) / 8192.0f;
    return (b + (float)d1 * 8.0f) / 16.0f;
}

bool bmm150_compensate(const bmm150_trim_t *t, const u8 d[8], float ut[3])
{
    i16 x = (i16)(u16)(d[0] | (d[1] << 8));
    i16 y = (i16)(u16)(d[2] | (d[3] << 8));
    i16 z = (i16)(u16)(d[4] | (d[5] << 8));
    x = (i16)(x >> 3);                        /* 13 bit, two's complement */
    y = (i16)(y >> 3);
    z = (i16)(z >> 1);                        /* 15 bit */
    u16 rhall = (u16)((d[6] | (d[7] << 8)) >> 2);   /* 14 bit */
    if (x == -4096 || y == -4096 || z == -16384 || !rhall || !t->xyz1 || !t->z1 || !t->z2)
        return false;
    ut[0] = comp_xy(t, x, rhall, t->x1, t->x2);
    ut[1] = comp_xy(t, y, rhall, t->y1, t->y2);
    float z0 = (float)z - (float)t->z4;
    float z1 = (float)rhall - (float)t->xyz1;
    float z2 = (float)t->z3 * z1;
    float z3 = (float)t->z1 * (float)rhall / 32768.0f;
    float z4 = (float)t->z2 + z3;
    ut[2] = ((z0 * 131072.0f - z2) / (z4 * 4.0f)) / 16.0f;
    return true;
}

/* ---- orientation helpers ----------------------------------------------------- */
void cz_imu_tilt(const cz_imu_sample_t *s, float *pitch_deg, float *roll_deg)
{
    /* At rest the accelerometer reads "up".  Top edge raised: up gains a +y
     * component (pitch > 0); right side lowered: up gains a -x component
     * (roll > 0).  Both in [-90, 90]. */
    /* + 0.0f turns -0 into 0 */
    if (pitch_deg)
        *pitch_deg = atan2f(s->ay, sqrtf(s->ax * s->ax + s->az * s->az)) * RAD2DEG + 0.0f;
    if (roll_deg)
        *roll_deg = atan2f(-s->ax, sqrtf(s->ay * s->ay + s->az * s->az)) * RAD2DEG + 0.0f;
}

float cz_imu_heading(const cz_imu_sample_t *s)
{
    if (!s->has_mag)
        return -1.0f;
    /* Tilt compensated compass: with U = accel (up), E = M x U points east
     * and N = U x E north, both horizontal.  The heading of the device's y
     * axis is atan2(E.y, N.y), clockwise from north. */
    float ux = s->ax, uy = s->ay, uz = s->az;
    if (ux * ux + uy * uy + uz * uz < 0.01f)
        return -1.0f;                         /* free fall: no reference */
    float ex = s->my * uz - s->mz * uy;
    float ey = s->mz * ux - s->mx * uz;
    float ez = s->mx * uy - s->my * ux;
    float en = sqrtf(ex * ex + ey * ey + ez * ez);
    if (en < 1e-3f)
        return -1.0f;                         /* field parallel to gravity */
    ex /= en; ey /= en; ez /= en;
    float ny = uz * ex - ux * ez;             /* (U x E).y; |U x E| = |U| */
    float h = atan2f(ey, ny) * RAD2DEG;
    if (h <= 0.0f)                            /* also -0 */
        h += 360.0f;
    if (h >= 360.0f)
        h -= 360.0f;
    return h;
}

/* ---- compass calibration: least squares sphere --------------------------------
 * |m - o|^2 = r^2  <=>  2 m.o + (r^2 - |o|^2) = |m|^2, linear in (o, k):
 * accumulate the normal equations, solve 4 x 4 by Gauss-Jordan. */
void cz_imu_cal_reset(cz_imu_cal_t *c)
{
    memset(c, 0, sizeof(*c));
}

void cz_imu_cal_add(cz_imu_cal_t *c, const float m_ut[3])
{
    double x[4] = { 2.0 * m_ut[0], 2.0 * m_ut[1], 2.0 * m_ut[2], 1.0 };
    double y = (double)m_ut[0] * m_ut[0] + (double)m_ut[1] * m_ut[1] + (double)m_ut[2] * m_ut[2];
    for (int i = 0; i < 4; i++) {
        c->v[i] += x[i] * y;
        for (int j = 0; j < 4; j++)
            c->n[i][j] += x[i] * x[j];
    }
    c->count++;
}

int cz_imu_cal_solve(const cz_imu_cal_t *c, float off_ut[3], float *field_ut)
{
    if (c->count < 8)
        return -CZ_EINVAL;
    double a[4][5], scale = 0.0;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++)
            a[i][j] = c->n[i][j];
        a[i][4] = c->v[i];
        scale = fabs(a[i][i]) > scale ? fabs(a[i][i]) : scale;
    }
    for (int col = 0; col < 4; col++) {
        int p = col;
        for (int r = col + 1; r < 4; r++)
            if (fabs(a[r][col]) > fabs(a[p][col]))
                p = r;
        if (fabs(a[p][col]) <= 1e-9 * scale)
            return -CZ_EINVAL;                /* points do not span a sphere */
        if (p != col)
            for (int k = 0; k < 5; k++) {
                double t = a[col][k];
                a[col][k] = a[p][k];
                a[p][k] = t;
            }
        for (int r = 0; r < 4; r++) {
            if (r == col)
                continue;
            double f = a[r][col] / a[col][col];
            for (int k = col; k < 5; k++)
                a[r][k] -= f * a[col][k];
        }
    }
    double o[3], oo = 0.0;
    for (int i = 0; i < 3; i++) {
        o[i] = a[i][4] / a[i][i];
        oo += o[i] * o[i];
    }
    double r2 = a[3][4] / a[3][3] + oo;
    if (!(r2 > 0.0))
        return -CZ_EINVAL;
    for (int i = 0; i < 3; i++)
        off_ut[i] = (float)o[i];
    if (field_ut)
        *field_ut = (float)sqrt(r2);
    return 0;
}
