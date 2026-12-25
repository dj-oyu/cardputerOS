/* drivers/camera private definitions: the sensor backend interface. */
#pragma once
#include <cz/types.h>
#include <cz/camera.h>
#include "isp.h"

#define CAM_TAG "camera"

typedef struct {
    const u8 *data;          /* raw_h lines of stride bytes, RAW8 Bayer         */
    u32  stride;
    u32  seq;                /* sensor frame number (1, 2, ...)                 */
    u64  time_us;            /* when the frame was complete                     */
    u32  exposure_us;        /* settings in effect for this frame (best effort) */
    u32  gain_x256;
    int  slot;               /* backend private                                 */
} cam_raw_t;

typedef struct {
    const char *name;
    u16  raw_w, raw_h;
    u8   bayer;              /* ISP_* order of the raw frames                   */
    u8   black;              /* black level in raw counts                       */
    u16  wb_r_x256, wb_b_x256;   /* white balance to start from (daylight)      */
    u32  gain_max_x256;
    /* power up and stream at fps; 0 or -CZ_E* */
    int  (*start)(int fps);
    void (*stop)(void);
    /* wait for a complete frame newer than after_seq and lock it (the
     * receiver does not write it until put()); 0, -CZ_ETIMEDOUT, -CZ_EIO */
    int  (*get)(cam_raw_t *raw, u32 after_seq, int timeout_ms);
    void (*put)(cam_raw_t *raw);
    /* apply exposure / gain (clamped); returns what the sensor will use */
    void (*set_exposure)(u32 exposure_us, u32 gain_x256, u32 *exp_out, u32 *gain_out);
    u32  (*frame_time_us)(void);     /* longest possible exposure at this fps */
    void (*stats)(u32 *frames, u32 *errors);
} cam_backend_t;

void cam_register_backend(const cam_backend_t *b);
