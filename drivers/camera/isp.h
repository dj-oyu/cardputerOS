/* Software image signal processor for RAW8 Bayer frames (portable, host
 * tested in tests/host/camera).  Owner: drivers/camera.
 *
 *   raw (w x h, RAW8 Bayer) --+-- box: every output pixel averages k x k
 *                             |   Bayer quads (out = w / 2k, k = 1, 2, 4)
 *                             +-- bilinear: full resolution (out = w)
 *   -> black level -> white balance -> gamma (sRGB-like) -> RGB565 / grey
 *
 * Statistics for auto exposure / white balance are gathered on the way, in
 * the linear domain after the black level. */
#pragma once
#include <cz/types.h>

enum { ISP_RGGB = 0, ISP_GRBG = 1, ISP_GBRG = 2, ISP_BGGR = 3 };
enum { ISP_RGB565 = 0, ISP_GRAY8 = 1 };    /* = CZ_CAM_RGB565 / CZ_CAM_GRAY8 */

typedef struct {
    u16  r_gain, b_gain;    /* white balance, x256 (green = 256)              */
    u8   black;             /* sensor black level in raw counts                */
    bool hflip, vflip;      /* mirror the output                               */
} isp_params_t;

typedef struct {
    u64 sum_r, sum_g, sum_b;    /* linear 0..255 sums over unsaturated pixels  */
    u32 n;                      /* pixels in the sums                          */
    u64 sum_nr, sum_ng, sum_nb; /* the same over near-neutral pixels: grey to
                                   within 20 % once the current white balance
                                   is applied, not too dark                    */
    u32 n_neutral;
    u64 sum_luma;               /* linear green sum over all pixels             */
    u32 n_all;
    u32 saturated;              /* pixels with a channel >= 250 (raw)           */
    u32 out_luma_sum;           /* output (gamma) luma sum, for the mean       */
} isp_stats_t;

/* Is (ow, oh) a supported output size for a w x h raw frame?  Returns the
 * box factor k (1, 2, 4), 0 for bilinear (ow == w), -1 if unsupported. */
int  isp_factor(u32 w, u32 h, u32 ow, u32 oh);
/* Convert.  out must hold oh lines of ostride bytes (ow * 2 for RGB565,
 * ow for grey).  0 or -CZ_EINVAL.  st may be NULL. */
int  isp_convert(const u8 *raw, u32 w, u32 h, u32 stride, int bayer,
                 void *out, u32 ow, u32 oh, u32 ostride, int fmt,
                 const isp_params_t *p, isp_stats_t *st);
/* The same in parts: isp_begin() checks and prepares, isp_rows() converts the
 * output rows [y0, y1) (before vflip) and counts them in *st, from any core and in
 * any order; the sums of all parts (isp_stats_add) are those of isp_convert(). */
typedef struct {
    u8 r[256], g[256], b[256];      /* raw average -> gamma output             */
    u8 lin[256];                    /* raw average -> linear (stats)           */
} isp_luts_t;
typedef struct {
    const u8 *raw;
    void *out;
    u32 w, h, stride, ow, oh, ostride;
    int bayer, fmt, k;
    isp_params_t p;
    isp_luts_t luts;
} isp_job_t;
int  isp_begin(isp_job_t *j, const u8 *raw, u32 w, u32 h, u32 stride, int bayer,
               void *out, u32 ow, u32 oh, u32 ostride, int fmt, const isp_params_t *p);
void isp_rows(const isp_job_t *j, u32 y0, u32 y1, isp_stats_t *st);
void isp_stats_add(isp_stats_t *sum, const isp_stats_t *part);
u8   isp_mean_luma(const isp_stats_t *st);          /* output brightness 0..255 */

/* ---- control loops ---------------------------------------------------------- */
typedef struct {
    u32 exposure_us, gain_x256;     /* current sensor settings                 */
    u32 exp_min_us, exp_max_us;     /* exposure range (max = frame time)       */
    u32 gain_max_x256;
    u8  target;                     /* linear green target, 0..255 (~46)       */
} isp_ae_t;
/* New exposure / gain from st.  Returns true when they changed. */
bool isp_ae_update(isp_ae_t *ae, const isp_stats_t *st);
/* White balance: grey world over the near-neutral pixels (at least 1 % of
 * the frame), else plain grey world with a slow rate.  Smoothed; returns true
 * when the gains changed. */
bool isp_awb_update(isp_params_t *p, const isp_stats_t *st);

/* ---- helpers for tests and the emulator ------------------------------------- */
/* Mosaic an RGB888 image into RAW8 Bayer (dst w x h, stride w).  Used by the
 * host tests; the emulator has its own copy in Python / C. */
void isp_mosaic(const u8 *rgb, u32 w, u32 h, int bayer, u8 *dst);
