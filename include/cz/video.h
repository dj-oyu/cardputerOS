/* H.264 playback on the 320x170 LCD (owner: services/video, M3 of the
 * VideoCore work).
 *
 * The stream arrives as Annex-B bytes on the SD card, is split into NAL units
 * here, and goes to the VideoCore component 'video_decode' through the generic
 * MMAL client (include/cz/mmal.h).  The decoder answers with I420 planes,
 * which this module converts and crops to the panel on the Cortex-A53 - the
 * isp component is not registered in this firmware, so the scaling lives on
 * ARM (docs/modules/vc.md records that measurement).
 *
 * Input uses the DMA pool. VCHIQ synchronizes bulk writes into cacheable
 * ARM output buffers. Nothing here dereferences a VideoCore carve-out
 * address. Writes into the frame buffer are bounded by
 * the geometry in formal/cbmc_video_frame.c: crop-to-fill inside the source,
 * letterbox inside 320x170, destination offsets never past 320*170 pixels.
 *
 * Power: components exist only while a session runs; waiting sleeps on the
 * VCHIQ doorbell, never on a timer.  On emulated platforms every entry point
 * returns -CZ_ENODEV cleanly.                                              */
#pragma once
#include <cz/types.h>

/* ---- Annex-B bitstream ---------------------------------------------------- */
#define CZ_NAL_MAX            63u     /* types 0..31, plus reserved space     */

typedef struct {
    const u8 *p;          /* first byte after the start code               */
    u32 len;              /* bytes of this NAL unit                        */
    u8 type;              /* nal_unit_type                                 */
} cz_nal_t;

/* True for a coding-slice NAL (1..5), i.e. the start of an access unit. */
bool cz_nal_is_slice(u8 type);

/* Find the next NAL unit in [data,size) starting at *cursor (a byte position;
 * 0 at the first call).  Accepts 3-byte (00 00 01) and 4-byte (00 00 00 01)
 * start codes and stops the current unit at whichever comes next.  Returns 0
 * with *out filled, or -CZ_ENOENT when the stream has no NAL left, -CZ_EINVAL
 * for arguments that cannot describe a unit.                             */
int cz_nal_next(const u8 *data, size_t size, size_t *cursor, cz_nal_t *out);

/* Split an Annex-B buffer into access units: every slice plus the non-VCL
 * units that belong to it.  Each AU is written to *out as {offset,length}
 * pairs against `data`, so a caller can feed one buffer per frame.
 * Returns the number of units (>0), or -CZ_E* (including -CZ_ENOSPC when
 * `max` is too small).  The last entry carries the trailing parameter sets. */
typedef struct { u32 off, len; u32 flags; } cz_au_t;
int cz_au_split(const u8 *data, size_t size, cz_au_t *out, unsigned max);

/* ---- decoded picture -> RGB565 ------------------------------------------- */
typedef struct {
    const u8 *y, *u, *v;   /* planar I420 (chroma half size in each axis)  */
    int width, height;     /* coded size, always even                      */
    int y_stride;          /* bytes per luma row                           */
    int c_stride;          /* bytes per chroma row (width/2)               */
} cz_i420_t;

/* Destination geometry helpers, byte-identical to the CBMC harness:
 * crop-to-fill picks a source rectangle of exactly dst_w x dst_h centred on
 * the aspect, letterbox picks a destination rectangle inside the panel.   */
typedef struct { int x, y, w, h; } cz_box_t;
cz_box_t cz_video_fill_crop(int src_w, int src_h, int dst_w, int dst_h);
cz_box_t cz_video_letterbox(int src_w, int src_h, int dst_w, int dst_h);

/* Convert an I420 picture into an RGB565 surface.  `dst` holds dst_stride
 * pixels per row and at least dst_h rows; the source is cropped to fill
 * dst_w x dst_h.  Rows beyond the source are left untouched.  Returns the
 * number of destination rows written, or -CZ_EINVAL for impossible geometry. */
int cz_video_i420_to_rgb565(const cz_i420_t *src, u16 *dst, int dst_w, int dst_h,
                            int dst_stride);

/* Same conversion shown as a letterbox on a dst_w x dst_h surface: the area
 * outside the picture is filled with `bg`.  Returns rows of picture drawn. */
int cz_video_i420_letterbox_rgb565(const cz_i420_t *src, u16 *dst, int dst_w,
                                  int dst_h, int dst_stride, u16 bg);

/* Which row converter is installed (a NEON build overrides the portable one).
 * "scalar" / "lut" / "neon"; host suites always see the portable path.    */
const char *cz_video_csc_name(void);

/* ---- decode session ------------------------------------------------------ */
typedef struct cz_video_session cz_video_session_t;

typedef struct {
    u32 frames;            /* pictures that came out of the decoder         */
    u32 events_format;     /* format-change events handled                */
    u32 events_other;      /* any other event fourcc                      */
    u32 src_w, src_h;      /* coded size the decoder reported             */
    u32 out_w, out_h;      /* what the decoder hands us per frame         */
    u64 total_us;          /* measured wall time of the run               */
} cz_video_stats_t;

typedef enum {
    CZ_VIDEO_PRESENT_NONE = 0,   /* convert only (benchmarks)              */
    CZ_VIDEO_PRESENT_FILLED,     /* crop to fill the panel                 */
    CZ_VIDEO_PRESENT_LETTERBOX,  /* keep aspect, pad the panel             */
} cz_video_present_t;

/* Open 'video_decode' with its DMA buffers (lazily opens VCHIQ + MMAL).
 * -CZ_ENODEV on emulated platforms, <0 when the firmware refuses.        */
int cz_video_open(cz_video_session_t **out, int present);

/* How pictures reach ARM memory.  ZERO: the VideoCore writes into memory lent to it (include/cz/smem.h);
 * COPY: it decodes into its own memory and sends each picture over VCHIQ.  cz_video_open() takes AUTO:
 * ZERO, or COPY where the firmware refuses that or the setting video.zero_copy is 0.  An explicit ZERO
 * fails instead of falling back. */
typedef enum { CZ_VIDEO_WAY_AUTO = 0, CZ_VIDEO_WAY_COPY, CZ_VIDEO_WAY_ZERO } cz_video_way_t;
int cz_video_open_way(cz_video_session_t **out, int present, cz_video_way_t way);
cz_video_way_t cz_video_way(const cz_video_session_t *s);      /* COPY or ZERO */
void cz_video_close(cz_video_session_t *s);

/* One Annex-B chunk toward the decoder (one access unit at a time is what the
 * VideoCore expects; `flags` uses CZ_MMAL_BH_FLAG_* values).  Blocks until the
 * transfer is accepted.                                                   */
int cz_video_feed(cz_video_session_t *s, const u8 *data, u32 len, u32 flags,
                  int timeout_ms);

/* Wait for one decoded frame: *img points into the session's DMA buffer and
 * stays valid until the next call.  Returns 0, CZ_E* status, or
 * -CZ_ETIMEDOUT.  EOS arrives as *eos = true with img->width == 0.        */
int cz_video_next(cz_video_session_t *s, cz_i420_t *img, bool *eos, int timeout_ms);

/* The visible part of a picture of this session. */
cz_i420_t cz_video_visible(const cz_video_session_t *s, const cz_i420_t *img);

/* Draw the current frame onto `fb` (dst_stride pixels per row) honouring the
 * presentation mode this session was opened with.                        */
int cz_video_render(cz_video_session_t *s, const cz_i420_t *img, u16 *fb,
                    int dst_w, int dst_h, int dst_stride);

/* Whole-stream convenience used by the shell: feed, collect, optionally draw.
 * `present == CZ_VIDEO_PRESENT_NONE` skips the LCD push entirely.  cb may be
 * NULL; returning non-zero from it stops the run early.  stats is filled when
 * given.  Poll `cancel` (a callback returning true) to abort.            */
typedef bool (*cz_video_cancel_fn)(void *arg);
typedef int (*cz_video_frame_fn)(const cz_i420_t *img, void *arg);
int cz_video_run_mem(cz_video_session_t *s, const u8 *annexb, size_t size,
                     cz_video_present_t present, cz_video_frame_fn cb, void *arg,
                     cz_video_cancel_fn cancel, void *cancel_arg,
                     cz_video_stats_t *stats);
