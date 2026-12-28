/* IMU core: backend registry, open count, statistics, `imu` shell command.
 * Backends: bmi270.c (hardware), pv_imu.c (emulator).  No backend = no IMU
 * (Cardputer Zero Lite, plain QEMU, "lite" emulation). */
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/services.h>
#include <cz/power_pm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "imu_priv.h"

static const cz_imu_backend_t *be;
static cz_mutex_t lock = CZ_MUTEX_INIT(lock);
static int users, last_error;
static u32 nreads, nerrors;
static bool suspended;           /* open, powered down for display sleep */
static float mag_off[3];
static bool mag_off_loaded;

/* Weak: the IMU works without services/power (no suspend on sleep then). */
extern __typeof__(cz_pm_add_listener) cz_pm_add_listener __attribute__((weak));

static void pm_listener(int old_state, int new_state)
{
    (void)old_state;
    if (new_state != CZ_PM_SLEEP)
        return;
    cz_mutex_lock(&lock);
    if (users > 0 && !suspended) {
        be->close();
        suspended = true;
    }
    cz_mutex_unlock(&lock);
}

void cz_imu_register_backend(const cz_imu_backend_t *b)
{
    if (!be && cz_pm_add_listener)
        cz_pm_add_listener(pm_listener);
    be = b;
}

static void load_mag_offset(void)
{
    if (mag_off_loaded)
        return;
    mag_off_loaded = true;
    const char *v = cz_setting_get("imu.mag_offset", "");
    float o[3];
    if (v[0] && sscanf(v, "%f,%f,%f", &o[0], &o[1], &o[2]) == 3)
        memcpy(mag_off, o, sizeof(o));
}

void cz_imu_set_mag_offset(const float off[3], bool save)
{
    cz_mutex_lock(&lock);
    memcpy(mag_off, off, sizeof(mag_off));
    mag_off_loaded = true;
    cz_mutex_unlock(&lock);
    if (save) {
        char v[64];
        snprintf(v, sizeof(v), "%.2f,%.2f,%.2f", (double)off[0], (double)off[1], (double)off[2]);
        cz_setting_set("imu.mag_offset", v);
        CZ_LOGI(IMU_TAG, "compass offset %s uT saved", v);
    }
}

bool cz_imu_present(void)
{
    return be != NULL;
}

void cz_imu_info(cz_imu_info_t *out)
{
    memset(out, 0, sizeof(*out));
    cz_mutex_lock(&lock);
    if (be) {
        out->present = true;
        out->name = be->name;
        out->mag_name = be->mag_name ? be->mag_name() : NULL;
        out->accel_range_g = 8;
        out->gyro_range_dps = 2000;
        out->odr_hz = 100;
        out->configured = be->configured ? be->configured() : true;
    }
    out->users = users;
    out->last_error = last_error;
    out->reads = nreads;
    out->errors = nerrors;
    out->suspended = suspended;
    load_mag_offset();
    memcpy(out->mag_offset, mag_off, sizeof(mag_off));
    cz_mutex_unlock(&lock);
}

int cz_imu_open(void)
{
    if (!be)
        return -CZ_ENODEV;
    int r = 0;
    cz_mutex_lock(&lock);
    load_mag_offset();
    if (users == 0) {
        r = be->open();
        if (r < 0) {
            last_error = r;
            nerrors++;
            CZ_LOGW(IMU_TAG, "%s: open failed (%d)", be->name, r);
        }
    }
    if (r == 0)
        users++;
    cz_mutex_unlock(&lock);
    return r;
}

int cz_imu_read(cz_imu_sample_t *out)
{
    if (!be)
        return -CZ_ENODEV;
    if (!out)
        return -CZ_EINVAL;
    cz_mutex_lock(&lock);
    int r = -CZ_EINVAL;
    if (users > 0 && suspended) {
        r = be->open();                       /* display slept meanwhile */
        if (r == 0)
            suspended = false;
        else
            last_error = r;
    }
    if (users > 0 && !suspended) {
        memset(out, 0, sizeof(*out));
        out->temp_c = -1000.0f;
        r = be->read(out);
        out->time_us = cz_time_us();
        if (r < 0) {
            last_error = r;
            nerrors++;
        } else {
            nreads++;
            if (out->has_mag) {
                out->mx -= mag_off[0];
                out->my -= mag_off[1];
                out->mz -= mag_off[2];
            }
        }
    }
    cz_mutex_unlock(&lock);
    return r;
}

void cz_imu_close(void)
{
    if (!be)
        return;
    cz_mutex_lock(&lock);
    if (users > 0 && --users == 0) {
        if (!suspended)
            be->close();
        suspended = false;
    }
    cz_mutex_unlock(&lock);
}

/* ---- shell ------------------------------------------------------------------- */
static void print_sample(cz_tty_t *t, const cz_imu_sample_t *s)
{
    float pitch, roll;
    cz_imu_tilt(s, &pitch, &roll);
    cz_tty_printf(t, "accel  x %+7.3f  y %+7.3f  z %+7.3f  g\n", (double)s->ax, (double)s->ay, (double)s->az);
    cz_tty_printf(t, "gyro   x %+7.2f  y %+7.2f  z %+7.2f  deg/s\n", (double)s->gx, (double)s->gy, (double)s->gz);
    if (s->has_mag) {
        cz_tty_printf(t, "mag    x %+7.2f  y %+7.2f  z %+7.2f  uT\n", (double)s->mx, (double)s->my, (double)s->mz);
        float h = cz_imu_heading(s);
        if (h >= 0)
            cz_tty_printf(t, "heading %.0f deg\n", (double)h);
    }
    cz_tty_printf(t, "tilt   pitch %+.1f  roll %+.1f  deg\n", (double)pitch, (double)roll);
    if (s->temp_c > -999.0f)
        cz_tty_printf(t, "temp   %.1f C\n", (double)s->temp_c);
}

static int no_imu(cz_tty_t *t)
{
    cz_tty_printf(t, "imu: no IMU on this device (the Cardputer Zero Lite has none)\n");
    return 1;
}

static int cmd_imu(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "info";
    if (!strcmp(sub, "info") || !strcmp(sub, "status")) {
        cz_imu_info_t i;
        cz_imu_info(&i);
        if (!i.present)
            return no_imu(t);
        cz_tty_printf(t, "imu      %s (accel +-%d g, gyro +-%d deg/s, %d Hz)\n", i.name, i.accel_range_g,
                      i.gyro_range_dps, i.odr_hz);
        cz_tty_printf(t, "mag      %s\n", i.mag_name ? i.mag_name : (i.configured ? "none" : "not probed yet (imu read)"));
        cz_tty_printf(t, "state    %s, %d user%s, config %s\n",
                      i.users ? (i.suspended ? "suspended (display off)" : "on") : "suspended", i.users,
                      i.users == 1 ? "" : "s", i.configured ? "loaded" : "not loaded yet");
        if (i.mag_offset[0] != 0 || i.mag_offset[1] != 0 || i.mag_offset[2] != 0)
            cz_tty_printf(t, "mag cal  offset %.1f %.1f %.1f uT\n", (double)i.mag_offset[0],
                          (double)i.mag_offset[1], (double)i.mag_offset[2]);
        cz_tty_printf(t, "reads    %u, errors %u", i.reads, i.errors);
        if (i.last_error)
            cz_tty_printf(t, " (last %d)", i.last_error);
        cz_tty_printf(t, "\n");
        return 0;
    }
    if (!strcmp(sub, "read") || !strcmp(sub, "watch")) {
        if (!cz_imu_present())
            return no_imu(t);
        bool watch = !strcmp(sub, "watch");
        int period = argc > 2 ? atoi(argv[2]) : 200;
        if (period < 20)
            period = 20;
        int r = cz_imu_open();
        if (r < 0)
            return cz_shell_error(t, "imu", "open", r);
        int rc = 0;
        if (!watch)
            cz_sleep_ms(30);                  /* first samples after power-up */
        for (;;) {
            cz_imu_sample_t s;
            r = cz_imu_read(&s);
            if (r < 0) {
                rc = cz_shell_error(t, "imu", "read", r);
                break;
            }
            if (watch) {
                float pitch, roll;
                cz_imu_tilt(&s, &pitch, &roll);
                cz_tty_printf(t, "a %+6.3f %+6.3f %+6.3f g  w %+7.1f %+7.1f %+7.1f dps  p %+5.1f r %+5.1f",
                              (double)s.ax, (double)s.ay, (double)s.az, (double)s.gx, (double)s.gy, (double)s.gz,
                              (double)pitch, (double)roll);
                if (s.has_mag)
                    cz_tty_printf(t, "  m %+6.1f %+6.1f %+6.1f uT", (double)s.mx, (double)s.my, (double)s.mz);
                cz_tty_printf(t, "\n");
                if (cz_shell_sleep(t, period)) {
                    rc = 130;
                    break;
                }
            } else {
                print_sample(t, &s);
                break;
            }
        }
        cz_imu_close();
        return rc;
    }
    cz_tty_printf(t, "usage: imu [info | read | watch [ms]]\n");
    return 2;
}
CZ_SHELL_CMD(imu, "imu [info|read|watch [ms]] - motion sensor (accelerometer, gyroscope, compass)", cmd_imu);
