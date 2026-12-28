/* Unicam CSI-2 receiver (CSI1) - private to drivers/camera.  Hardware only. */
#pragma once
#include "cam_priv.h"

typedef struct {
    u32 width, height;      /* frame size in pixels               */
    u32 stride;             /* bytes per line (multiple of 16)    */
    u8  data_type;          /* CSI-2 data type, 0x2A = RAW8       */
    u8  lanes;              /* 1 or 2                             */
} unicam_cfg_t;

/* Power up CSI1 (power domain, clocks, lanes), allocate the frame buffers and
 * start receiving.  The sensor is started afterwards. */
int  unicam_start(const unicam_cfg_t *cfg);
/* Stop receiving, free the buffers, power down. */
void unicam_stop(void);
int  unicam_get(cam_raw_t *raw, u32 after_seq, int timeout_ms);
void unicam_put(cam_raw_t *raw);
void unicam_stats(u32 *frames, u32 *errors);
