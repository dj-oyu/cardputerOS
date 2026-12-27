/* Camera (owner: drivers/camera).
 *
 * Hardware: Sony IMX219 (8 MP) on the CM0's CSI-2 receiver (Unicam CSI1,
 * 2 data lanes) with its control bus on I2C0 (GPIO44/45) and its power on
 * GPIO40 ("CAM_GPIO").  The sensor streams 1280x960 RAW8 Bayer (2x2 binned,
 * centre crop); a small software ISP turns a frame into RGB565 or 8-bit grey
 * with black level, auto white balance, auto exposure and gamma.
 * The Cardputer Zero Lite has no camera: cz_camera_present() is false and
 * cz_camera_open() returns -CZ_ENODEV.  In the emulator the host simulates
 * the sensor (CZPV_F_CAMERA, 640x480 RAW8 test scene, same ISP).
 *
 * Output sizes: the raw size itself (bilinear demosaic) or raw/2, raw/4,
 * raw/8 (each output pixel averages 2x2 Bayer quads or more), e.g. on
 * hardware 1280x960, 640x480, 320x240, 160x120.  cz_camera_info() tells the
 * raw size.
 *
 * Power: the sensor, the CSI receiver and its power domain are on only
 * between cz_camera_open() and cz_camera_close().  One user at a time.
 * All calls: thread context.  Details: docs/modules/camera.md.           */
#pragma once
#include <cz/types.h>

enum { CZ_CAM_RGB565 = 0, CZ_CAM_GRAY8 = 1 };

typedef struct {
    u16  width, height;   /* output of cz_camera_frame(); 0 = 320x240          */
    u8   format;          /* CZ_CAM_*                                          */
    u8   fps;             /* sensor frame rate 1..30; 0 = 15                    */
    bool hflip, vflip;    /* mirror / turn upside down (on top of the settings
                             camera.hflip / camera.vflip)                       */
} cz_camera_config_t;

typedef struct {
    const void *data;     /* height lines of stride bytes; valid until the next
                             cz_camera_frame() / cz_camera_capture() / close    */
    u16  width, height;
    u32  stride;
    u8   format;          /* CZ_CAM_*                                          */
    u8   luma;            /* mean brightness after the ISP, 0..255             */
    u16  gain_x256;       /* sensor gain of this frame (256 = 1x)              */
    u32  exposure_us;     /* exposure time of this frame                       */
    u32  seq;             /* sensor frame number                               */
    u64  time_us;         /* cz_time_us() when the frame was complete          */
} cz_camera_frame_t;

typedef struct {
    bool present;         /* a camera answered at boot                         */
    const char *sensor;   /* "imx219", "pv"; NULL when absent                  */
    u16  raw_w, raw_h;    /* frames the sensor streams                         */
    bool streaming;
    u16  width, height;   /* cz_camera_frame() size while open                 */
    u8   format, fps;
    u32  frames;          /* frames converted since open                       */
    u32  sensor_frames;   /* frames received since open                        */
    u32  errors;          /* receiver errors since open                        */
    u32  fps_x10;         /* measured sensor frame rate x 10                   */
    u32  exposure_us;     /* current auto exposure                             */
    u16  gain_x256;
    u16  wb_r_x256, wb_b_x256;   /* white balance gains (green = 256)          */
    bool wb_fixed;        /* camera.wb sets them: no auto white balance        */
    int  last_error;
} cz_camera_info_t;

bool cz_camera_present(void);
void cz_camera_info(cz_camera_info_t *out);
/* Power up and start streaming.  cfg NULL = defaults.  0, -CZ_ENODEV (no
 * camera), -CZ_EBUSY (already open), -CZ_EINVAL (size), -CZ_ENOMEM, -CZ_EIO. */
int  cz_camera_open(const cz_camera_config_t *cfg);
/* Wait (up to timeout_ms, -1 = forever) for the next sensor frame and convert
 * it with the opened size and format.  0, -CZ_ETIMEDOUT, -CZ_EINVAL (not
 * open), -CZ_EIO (receiver error). */
int  cz_camera_frame(cz_camera_frame_t *out, int timeout_ms);
/* Like cz_camera_frame() but at another size / format (a photo while the
 * preview runs).  Its buffer is separate and stays valid until the next
 * capture or close. */
int  cz_camera_capture(u16 width, u16 height, u8 format, cz_camera_frame_t *out, int timeout_ms);
void cz_camera_close(void);
/* Write a frame as an uncompressed 24-bit BMP.  0 or -CZ_E*. */
int  cz_camera_save_bmp(const char *path, const cz_camera_frame_t *f);
/* Next free photo name: /sd/DCIM/IMG_0001.bmp, IMG_0002.bmp, ... (creates
 * /sd/DCIM).  0 or -CZ_E*. */
int  cz_camera_photo_path(char *out, size_t len);
