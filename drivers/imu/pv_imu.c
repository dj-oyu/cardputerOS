/* Paravirtual IMU (CZ_PLATFORM_EMU): the emulator bridge publishes simulated
 * readings in struct czpv_imu (device axes already).  The host leaves out
 * CZPV_F_IMU when it emulates a Cardputer Zero Lite. */
#include <cz/kernel.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include "imu_priv.h"

static int pv_open(void)
{
    CZ_PV_IMU->active = 1;
    return 0;
}

static int pv_read(cz_imu_sample_t *s)
{
    volatile struct czpv_imu *p = CZ_PV_IMU;
    int32_t a[3], g[3], m[3], t;
    u32 hm, seq;
    int tries = 0;
    do {                                      /* consistent snapshot */
        seq = p->seq;
        CZ_DMB();
        for (int i = 0; i < 3; i++) {
            a[i] = p->accel_mg[i];
            g[i] = p->gyro_mdps[i];
            m[i] = p->mag_nt[i];
        }
        t = p->temp_mc;
        hm = p->has_mag;
        CZ_DMB();
    } while (p->seq != seq && ++tries < 4);
    s->ax = (float)a[0] / 1000.0f;
    s->ay = (float)a[1] / 1000.0f;
    s->az = (float)a[2] / 1000.0f;
    s->gx = (float)g[0] / 1000.0f;
    s->gy = (float)g[1] / 1000.0f;
    s->gz = (float)g[2] / 1000.0f;
    if (hm) {
        s->has_mag = true;
        s->mx = (float)m[0] / 1000.0f;
        s->my = (float)m[1] / 1000.0f;
        s->mz = (float)m[2] / 1000.0f;
    }
    s->temp_c = (float)t / 1000.0f;
    p->reads++;
    return 0;
}

static void pv_close(void)
{
    CZ_PV_IMU->active = 0;
}

static const char *pv_mag_name(void) { return CZ_PV_IMU->has_mag ? "pv" : NULL; }

static const cz_imu_backend_t pv_backend = {
    .name = "pv", .open = pv_open, .read = pv_read, .close = pv_close, .mag_name = pv_mag_name,
};

static int pv_imu_init(void)
{
    if (!cz_pv_present())
        return 0;
    if (!(cz_pv_host_features() & CZPV_F_IMU)) {
        CZ_LOGI(IMU_TAG, "emulator has no IMU (Lite model)");
        return 0;
    }
    cz_pv_set_feature(CZPV_F_IMU);
    cz_imu_register_backend(&pv_backend);
    CZ_LOGI(IMU_TAG, "pv imu%s", CZ_PV_IMU->has_mag ? " + magnetometer" : "");
    return 0;
}
CZ_INIT(pv_imu_init, CZ_INIT_DRIVER);
