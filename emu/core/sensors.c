/* Simulated IMU and camera (launch mode): the PV devices CZPV_F_IMU and
 * CZPV_F_CAMERA of include/cz/pv.h.  The same model as tools/emu/czsensors.py
 * (czrun): keep the two in step.
 *
 * IMU: device axes (x right, y to the top edge of the screen, z out of the
 * keyboard); the orientation (pitch, roll, heading) gives the accelerometer
 * ("up", 1 g) and the magnetometer (30 uT north, 35 uT down).
 * Camera: a synthetic scene rendered once as a linear RAW8 RGGB mosaic with
 * a green-heavy response; each frame scales it by exposure x gain / (10 ms x
 * 1x) and the light level, plus the black level 16.  Frames go into buffer
 * frame_seq % nbufs, skipping the one the guest is reading. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"

#define CAM_W     640
#define CAM_H     480
#define BLACK     16
#define DEG2RAD   0.017453292519943295

struct czemu_sensors {
    volatile uint8_t *pv;
    uint8_t *base;                 /* linear mosaic, CAM_W * CAM_H */
    uint8_t lut[256];
    double lut_f;
    double light;
    uint64_t next_ms;
    double frac_ms;
    double pitch, roll, heading;
    double gyro[3];
    int has_mag;
    pthread_mutex_t lock;
};

#define IMU(s) ((volatile struct czpv_imu *)((s)->pv + CZPV_OFF_IMU))
#define CAM(s) ((volatile struct czpv_camera *)((s)->pv + CZPV_OFF_CAMERA))

/* ---- scene (identical to czsensors.scene_rgb) ---------------------------- */
static void scene_rgb(int x, int y, int w, int h, double c[3])
{
    static const double patch[6][3] = { { 0.60, 0.06, 0.05 }, { 0.08, 0.40, 0.10 }, { 0.05, 0.08, 0.45 },
                                        { 0.75, 0.62, 0.05 }, { 0.85, 0.85, 0.85 }, { 0.18, 0.18, 0.18 } };
    double u = (double)x / w, v = (double)y / h;
    double horizon = 0.56 + 0.04 * sin(u * 9.0) + 0.02 * sin(u * 23.0 + 1.0);
#define SET(r, g, b) do { c[0] = (r); c[1] = (g); c[2] = (b); return; } while (0)
    if (v >= 0.82 && v <= 0.95 && u >= 0.05 && u <= 0.95) {
        int i = (int)((u - 0.05) / 0.15);
        if ((u - 0.05) - i * 0.15 < 0.13) {
            if (i > 5)
                i = 5;
            SET(patch[i][0], patch[i][1], patch[i][2]);
        }
        SET(0.02, 0.02, 0.02);
    }
    if (u >= 0.14 && u <= 0.36 && v >= 0.42 && v <= 0.70) {
        if (u >= 0.22 && u <= 0.28 && v >= 0.56)
            SET(0.20, 0.10, 0.05);
        if (u >= 0.29 && u <= 0.34 && v >= 0.47 && v <= 0.54)
            SET(0.35, 0.55, 0.70);
        SET(0.70, 0.62, 0.45);
    }
    if (u >= 0.11 && u <= 0.39 && v >= 0.30 && v < 0.42 && fabs(u - 0.25) <= (v - 0.30) / 0.12 * 0.14)
        SET(0.55, 0.10, 0.06);
    if (v >= horizon) {
        double d = (v - horizon) / (1.0 - horizon);
        double stripe = ((int)(u * 24 + d * 6) % 2) ? 0.04 : 0.0;
        SET(0.10 + stripe, 0.32 - 0.12 * d + stripe, 0.07);
    }
    double dx = (u - 0.78) * w / h, dy = v - 0.18, r2 = dx * dx + dy * dy;
    if (r2 < 0.07 * 0.07)
        SET(1.20, 1.10, 0.80);
    double glow = 0.25 - r2 * 6.0;
    if (glow < 0)
        glow = 0;
    double t = v / 0.6;
    SET(0.22 + 0.25 * t + glow, 0.40 + 0.25 * t + glow, 0.80 + 0.10 * t + glow * 0.6);
#undef SET
}

static void render_base(uint8_t *out)
{
    static const double resp[3] = { 0.55, 1.0, 0.7 };
    for (int y = 0; y < CAM_H; y++)
        for (int x = 0; x < CAM_W; x++) {
            double c[3], v;
            scene_rgb(x, y, CAM_W, CAM_H, c);
            if (!(y & 1))
                v = !(x & 1) ? c[0] * resp[0] : c[1] * resp[1];
            else
                v = !(x & 1) ? c[1] * resp[1] : c[2] * resp[2];
            int b = (int)(v * 160.0 + 0.5);
            out[y * CAM_W + x] = (uint8_t)(b > 255 ? 255 : b);
        }
}

/* ---- IMU -------------------------------------------------------------------- */
static void publish_imu(czemu_sensors_t *s)
{
    double p = s->pitch * DEG2RAD, r = s->roll * DEG2RAD, hd = s->heading * DEG2RAD;
    /* device axes in world coordinates (east, north, up), as czsensors.orientation */
    double x[3] = { cos(hd), -sin(hd), 0 }, y[3] = { sin(hd), cos(hd), 0 }, z[3] = { 0, 0, 1 };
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
    static const double up[3] = { 0, 0, 1 }, field[3] = { 0, 30000, -35000 };   /* nT */
    volatile struct czpv_imu *m = IMU(s);
    for (int i = 0; i < 3; i++) {
        double a = 0, f = 0;
        for (int k = 0; k < 3; k++) {
            a += up[k] * ax[i][k];
            f += field[k] * ax[i][k];
        }
        WR32(&m->accel_mg[i], (int32_t)lround(a * 1000.0));
        WR32(&m->gyro_mdps[i], (int32_t)lround(s->gyro[i] * 1000.0));
        WR32(&m->mag_nt[i], s->has_mag ? (int32_t)lround(f) : 0);
    }
    WR32(&m->temp_mc, 25000);
    WR32(&m->has_mag, s->has_mag ? 1 : 0);
    CZEMU_BARRIER();
    WR32(&m->seq, RD32(&m->seq) + 1);
}

void czemu_sensors_set_tilt(czemu_sensors_t *s, double pitch, double roll, double heading)
{
    pthread_mutex_lock(&s->lock);
    s->pitch = pitch;
    s->roll = roll;
    s->heading = heading;
    publish_imu(s);
    pthread_mutex_unlock(&s->lock);
}

void czemu_sensors_set_gyro(czemu_sensors_t *s, double gx, double gy, double gz)
{
    pthread_mutex_lock(&s->lock);
    s->gyro[0] = gx;
    s->gyro[1] = gy;
    s->gyro[2] = gz;
    publish_imu(s);
    pthread_mutex_unlock(&s->lock);
}

void czemu_sensors_set_light(czemu_sensors_t *s, double light)
{
    pthread_mutex_lock(&s->lock);
    s->light = light < 0 ? 0 : light;
    pthread_mutex_unlock(&s->lock);
}

/* ---- life cycle ------------------------------------------------------------ */
czemu_sensors_t *czemu_sensors_new(volatile uint8_t *pv)
{
    czemu_sensors_t *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->base = malloc(CAM_W * CAM_H);
    if (!s->base) {
        free(s);
        return NULL;
    }
    render_base(s->base);
    s->pv = pv;
    s->light = 1.0;
    s->lut_f = -1;
    s->has_mag = 1;
    pthread_mutex_init(&s->lock, NULL);
    return s;
}

/* After the control area was cleared (every boot): host fields again. */
void czemu_sensors_reset(czemu_sensors_t *s)
{
    pthread_mutex_lock(&s->lock);
    volatile struct czpv_camera *c = CAM(s);
    WR32(&c->width, CAM_W);
    WR32(&c->height, CAM_H);
    WR32(&c->format, CZPV_CAM_RAW8_RGGB);
    WR32(&c->stride, CAM_W);
    WR32(&c->buf_offset, CZPV_OFF_CAM_BUF);
    WR32(&c->buf_bytes, CZPV_CAM_BUF_BYTES);
    WR32(&c->nbufs, CZPV_CAM_BUFS);
    WR32(&c->guest_buf, CZPV_CAM_NONE);
    s->next_ms = 0;
    publish_imu(s);
    pthread_mutex_unlock(&s->lock);
}

void czemu_sensors_poll(czemu_sensors_t *s, uint64_t now_ms)
{
    volatile struct czpv_camera *c = CAM(s);
    if (!RD32(&c->streaming)) {
        s->next_ms = 0;
        return;
    }
    uint32_t fps = RD32(&c->fps);
    fps = fps < 1 ? 1 : fps > 30 ? 30 : fps;
    if (s->next_ms && now_ms < s->next_ms)
        return;
    double period = 1000.0 / fps;
    if (!s->next_ms || now_ms > s->next_ms + 200) {
        s->next_ms = now_ms + (uint64_t)period;
        s->frac_ms = period - (double)(uint64_t)period;
    } else {                                   /* keep the average rate exact */
        s->frac_ms += period;
        uint64_t whole = (uint64_t)s->frac_ms;
        s->next_ms += whole;
        s->frac_ms -= (double)whole;
    }
    pthread_mutex_lock(&s->lock);
    uint32_t e = RD32(&c->exposure_us), g = RD32(&c->gain_x256);
    double f = (e ? e : 10000) * (double)(g ? g : 256) / (10000.0 * 256.0) * s->light;
    if (f != s->lut_f) {
        for (int v = 0; v < 256; v++) {
            int o = BLACK + (int)(v * f + 0.5);
            s->lut[v] = (uint8_t)(o > 255 ? 255 : o);
        }
        s->lut_f = f;
    }
    uint32_t seq = RD32(&c->frame_seq), k = seq + 1;
    if (k % CZPV_CAM_BUFS == RD32(&c->guest_buf))
        k++;                                   /* the guest reads that one: skip it */
    volatile uint8_t *dst = s->pv + CZPV_OFF_CAM_BUF + (k % CZPV_CAM_BUFS) * CZPV_CAM_BUF_BYTES;
    for (int i = 0; i < CAM_W * CAM_H; i++)
        dst[i] = s->lut[s->base[i]];
    CZEMU_BARRIER();
    WR32(&c->frame_seq, k);
    pthread_mutex_unlock(&s->lock);
}

void czemu_sensors_free(czemu_sensors_t *s)
{
    if (!s)
        return;
    pthread_mutex_destroy(&s->lock);
    free(s->base);
    free(s);
}
