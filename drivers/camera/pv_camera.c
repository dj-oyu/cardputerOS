/* Paravirtual camera (CZ_PLATFORM_EMU): the emulator bridge renders a test
 * scene as RAW8 RGGB frames into the PV window (struct czpv_camera, see
 * include/cz/pv.h).  The guest ISP processes them as on hardware.  The host
 * leaves out CZPV_F_CAMERA when it emulates a Cardputer Zero Lite. */
#include <cz/kernel.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include "cam_priv.h"

#define CAM ((volatile struct czpv_camera *)cz_pv(CZPV_OFF_CAMERA))

static cz_waitq_t wq = CZ_WAITQ_INIT(wq);
static volatile u32 seen_seq;
static u32 start_seq, cur_fps = 15;
static cam_backend_t pv_backend;

static void pv_cam_poll(void)
{
    volatile struct czpv_camera *c = CAM;
    if (!c->streaming)
        return;
    u32 s = c->frame_seq;
    if (s != seen_seq) {
        seen_seq = s;
        cz_waitq_wake_all(&wq);
    }
}

static int pv_start(int fps)
{
    volatile struct czpv_camera *c = CAM;
    cur_fps = (u32)CZ_CLAMP(fps, 1, 30);
    c->fps = cur_fps;
    c->guest_buf = CZPV_CAM_NONE;
    start_seq = c->frame_seq;
    seen_seq = start_seq;
    CZ_DMB();
    c->streaming = 1;
    return 0;
}

static void pv_stop(void)
{
    volatile struct czpv_camera *c = CAM;
    c->streaming = 0;
    c->guest_buf = CZPV_CAM_NONE;
}

static int pv_get(cam_raw_t *raw, u32 after_seq, int timeout_ms)
{
    volatile struct czpv_camera *c = CAM;
    if (after_seq < start_seq)
        after_seq = start_seq;
    for (int tries = 0; tries < 4; tries++) {
        int r = cz_wait_event(&wq, (seen_seq = c->frame_seq) > after_seq, timeout_ms);
        if (r < 0)
            return r;
        u32 s = c->frame_seq, n = c->nbufs ? c->nbufs : 1;
        c->guest_buf = s % n;
        CZ_DMB();
        /* the host may have started on our buffer before it saw guest_buf:
         * only possible when it is already nbufs - 1 frames ahead */
        if (c->frame_seq - s >= n - 1 && n > 1) {
            c->guest_buf = CZPV_CAM_NONE;
            continue;
        }
        raw->data = (const u8 *)cz_pv(c->buf_offset + (s % n) * c->buf_bytes);
        raw->stride = c->stride;
        raw->seq = s;
        raw->time_us = cz_time_us();
        raw->exposure_us = c->exposure_us;
        raw->gain_x256 = c->gain_x256;
        raw->slot = (int)(s % n);
        return 0;
    }
    return -CZ_EIO;
}

static void pv_put(cam_raw_t *raw)
{
    (void)raw;
    CZ_DMB();
    CAM->guest_buf = CZPV_CAM_NONE;
}

static u32 pv_frame_time(void)
{
    return 1000000u / cur_fps;
}

static void pv_set_exposure(u32 e, u32 g, u32 *eo, u32 *go)
{
    e = CZ_CLAMP(e, 50u, pv_frame_time());
    g = CZ_CLAMP(g, 256u, pv_backend.gain_max_x256);
    CAM->exposure_us = e;
    CAM->gain_x256 = g;
    *eo = e;
    *go = g;
}

static void pv_stats(u32 *frames, u32 *errors)
{
    *frames = CAM->frame_seq - start_seq;
    *errors = 0;
}

static int pv_camera_init(void)
{
    if (!cz_pv_present())
        return 0;
    if (!(cz_pv_host_features() & CZPV_F_CAMERA)) {
        CZ_LOGI(CAM_TAG, "emulator has no camera (Lite model)");
        return 0;
    }
    volatile struct czpv_camera *c = CAM;
    u32 w = c->width, h = c->height;
    if (c->format != CZPV_CAM_RAW8_RGGB || !w || !h || w > 4096 || h > 4096 || c->stride < w ||
        (u64)c->stride * h > c->buf_bytes || !c->nbufs ||
        c->buf_offset + (u64)c->nbufs * c->buf_bytes > CZPV_SIZE) {
        CZ_LOGW(CAM_TAG, "pv camera: bad host description (%ux%u fmt %u)", w, h, c->format);
        return 0;
    }
    c->streaming = 0;
    c->guest_buf = CZPV_CAM_NONE;
    c->exposure_us = 10000;
    c->gain_x256 = 256;
    pv_backend = (cam_backend_t){
        .name = "pv", .raw_w = (u16)w, .raw_h = (u16)h, .bayer = ISP_RGGB, .black = 16,
        .wb_r_x256 = 410, .wb_b_x256 = 384,          /* as imx219.c: AWB converges to
                                                         466 / 366 (1 / the simulated response) */
        .gain_max_x256 = 2730,
        .start = pv_start, .stop = pv_stop, .get = pv_get, .put = pv_put,
        .set_exposure = pv_set_exposure, .frame_time_us = pv_frame_time, .stats = pv_stats,
    };
    cam_register_backend(&pv_backend);
    cz_pv_add_poller(pv_cam_poll);
    cz_pv_set_feature(CZPV_F_CAMERA);
    CZ_LOGI(CAM_TAG, "pv camera %ux%u RAW8", w, h);
    return 0;
}
CZ_INIT(pv_camera_init, CZ_INIT_DRIVER);
