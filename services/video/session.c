/* services/video: an H.264 decode session over the generic MMAL client.
 *
 * 'video_decode' takes Annex-B access units on its input port and answers with
 * I420 pictures on its output port; the conversion to the panel lives in
 * csc.c.  isp is not registered in this firmware (docs/modules/vc.md), so the
 * ARM does the colour conversion and the scaling.
 *
 * Input uses the DMA pool. Output uses whole cache lines on the ARM heap.
 * With zero copy each output buffer is lent to the VPU (drivers/vc/smem.c),
 * which writes its pictures there; out_at_vpu then says who may touch it.
 * Otherwise a picture arrives by bulk RX, for which VCHIQ does the cache work.
 * Waiting sleeps on the VCHIQ doorbell inside
 * cz_mmal_port_wait(); there is no polling loop and no timer here.        */
#include <cz/types.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/mmal.h>
#include <cz/services.h>
#include <cz/smem.h>
#include <cz/video.h>
#include "csc_priv.h"
#include <string.h>

#define VID_TAG        "video"
#define VID_IN_DMA     (96u * 1024u)     /* one access unit, generously     */
#define VID_OUT_BUFS   6u                /* a deeper queue hides VPU latency and the SPI write */
#define VID_MIN_OUT    (320u * 240u * 3u / 2u)
#define VID_OPEN_MS    1500
#define VID_WAIT_MS    3000

struct cz_video_session {
    bool in_use;
    int present;
    cz_mmal_component_t *comp;
    cz_mmal_port_t *in, *out;
    void *in_dma;                       /* bitstream scratch               */
    void *out_dma[VID_OUT_BUFS];        /* decoded frames                  */
    void *pending_rx;                   /* no bulk DONE, held through close */
    u8 out_at_vpu;                      /* bit i: buffer i is queued there */
    bool zero;                          /* zero copy                       */
    u32 lent[VID_OUT_BUFS];             /* zero: the SMEM handles          */
    int held;                           /* zero: what the caller looks at, or -1 */
    u32 out_size;                       /* bytes per output buffer         */
    cz_i420_t img;                      /* last frame, valid until next()  */
    const u8 *img_base;                 /* its DMA buffer                  */
    u32 coded_w, coded_h;
    u32 disp_x, disp_y, disp_w, disp_h; /* visible region the decoder wants */
    cz_video_stats_t st;
};

static cz_video_session_t g_sess;       /* one decode session at a time     */

/* Geometry comes from the port cache, which cz_mmal_port_wait() refreshes on
 * every FORMAT_CHANGED.  A crop rectangle of zero means "the whole frame". */
static void vid_geom(cz_video_session_t *s)
{
    const cz_mm_video_format_t *v = &s->out->es.video;
    s->coded_w = v->width ? v->width : VID_MIN_OUT / 2u;
    s->coded_h = v->height ? v->height : (VID_MIN_OUT / 2u) / 2u;
    if (v->crop.width > 0 && v->crop.height > 0) {
        int x = v->crop.x < 0 ? 0 : v->crop.x;
        int y = v->crop.y < 0 ? 0 : v->crop.y;
        int w = v->crop.width, h = v->crop.height;
        if (x + w > (int)s->coded_w) w = (int)s->coded_w - x;
        if (y + h > (int)s->coded_h) h = (int)s->coded_h - y;
        /* chroma is subsampled 2x2, so the visible rect moves in even steps */
        x &= ~1; y &= ~1; w &= ~1; h &= ~1;
        if (w <= 0 || h <= 0) { x = y = 0; w = (int)s->coded_w; h = (int)s->coded_h; }
        s->disp_x = (u32)x; s->disp_y = (u32)y; s->disp_w = (u32)w; s->disp_h = (u32)h;
    } else {
        s->disp_x = s->disp_y = 0;
        s->disp_w = s->coded_w; s->disp_h = s->coded_h;
    }
}

static void vid_free_out(cz_video_session_t *s)
{
    for (unsigned i = 0; i < VID_OUT_BUFS; i++) {
        if (s->lent[i]) {
            int r = cz_smem_take_back(s->lent[i], VID_WAIT_MS);
            if (r < 0) {                /* the VPU may still write there    */
                CZ_LOGE(VID_TAG, "output buffer %u not released (%d): %u bytes stay reserved", i, r, s->out_size);
                s->out_dma[i] = NULL;
            }
            s->lent[i] = 0;
        }
        if (s->out_dma[i]) {
            cz_free(s->out_dma[i]);
            s->out_dma[i] = NULL;
        }
    }
    s->out_at_vpu = 0;
    s->out_size = 0;
    s->held = -1;
}

static int vid_alloc_out(cz_video_session_t *s, u32 size)
{
    u32 want = size ? size : VID_MIN_OUT;
    /* Round up to 64-byte Cortex-A53 cache lines so cacheable output buffers
     * can be invalidated cleanly without sharing lines with adjacent heap. */
    u32 unit = s->zero ? CZ_SMEM_ALIGN : 64u;
    want = (want + unit - 1u) & ~(unit - 1u);
    if (want == s->out_size && s->out_dma[0])
        return 0;
    vid_free_out(s);
    for (unsigned i = 0; i < VID_OUT_BUFS; i++) {
        u32 align = s->out->buffer_alignment_min ? s->out->buffer_alignment_min : 64u;
        if (align < unit)
            align = unit;
        s->out_dma[i] = cz_memalign(align, want);
        if (!s->out_dma[i]) {
            CZ_LOGE(VID_TAG, "no memory for output buffer %u (%u bytes)", i, want);
            vid_free_out(s);
            return -CZ_ENOMEM;
        }
        int r = s->zero ? cz_smem_lend(s->out_dma[i], want, &s->lent[i]) : 0;
        if (r < 0) {
            CZ_LOGW(VID_TAG, "output buffer %u not taken by the VPU (%d)", i, r);
            if (r == -CZ_ETIMEDOUT)
                s->out_dma[i] = NULL;   /* or was it: never reuse it       */
            vid_free_out(s);
            return r;
        }
    }
    s->out_size = want;
    CZ_LOGI(VID_TAG, "%u cacheable output buffers of %u bytes", VID_OUT_BUFS, want);
    return 0;
}

/* Luma plane bytes when the VPU does not describe pitches: packed I420. */
static size_t luma_bytes(int w, int h) { return (size_t)w * (size_t)h; }

/* Hand one of our own DMA ranges to the VPU with length 0. */
static int vid_queue_one(cz_video_session_t *s, unsigned i)
{
    cz_mmal_buffer_t b;
    memset(&b, 0, sizeof b);
    b.data_bus = s->zero ? s->lent[i] : CZ_PHYS_TO_BUS(s->out_dma[i]);
    b.alloc_size = s->out_size;
    b.pts = b.dts = CZ_MMAL_TIME_UNKNOWN;
    int r = cz_mmal_buf_send(s->out, &b, NULL, VID_OPEN_MS);
    if (r == 0)
        s->out_at_vpu |= (u8)(1u << i);
    return r;
}

/* Keep at most one buffer locally so a picture always has a place to land.
 * The bytes of an arriving frame travel as a whole plane set, so receiving
 * into any of our equally-sized DMA ranges keeps the plane layout valid.  */
static void vid_queue_out(cz_video_session_t *s)
{
    if (s->zero) {                      /* all but the one being looked at */
        for (unsigned i = 0; i < VID_OUT_BUFS; i++)
            if (!(s->out_at_vpu & (1u << i)) && (int)i != s->held)
                (void)vid_queue_one(s, i);
        return;
    }
    unsigned at_vpu = 0;
    for (unsigned i = 0; i < VID_OUT_BUFS; i++)
        if (s->out_at_vpu & (1u << i))
            at_vpu++;
    for (unsigned i = 0; i < VID_OUT_BUFS && at_vpu + 1 < VID_OUT_BUFS; i++)
        if (!(s->out_at_vpu & (1u << i))) {
            if (vid_queue_one(s, i) == 0)
                at_vpu++;
        }
}

static void vid_release_buffers(cz_video_session_t *s)
{
    cz_mmal_component_destroy(s->comp);
    int rc = cz_mmal_session_release_checked();
    if (rc && s->pending_rx) {
        /* No confirmation the peer stopped writing. Keep only that
         * destination out of the allocator until reboot. */
        for (unsigned i = 0; i < VID_OUT_BUFS; i++)
            if (s->out_dma[i] == s->pending_rx)
                s->out_dma[i] = NULL;
        CZ_LOGW(VID_TAG, "bulk RX unresolved, retaining one output buffer");
    }
    vid_free_out(s);
    if (s->zero)
        cz_smem_close();
    cz_dma_free(s->in_dma);
    s->in_dma = NULL;
}

static void vid_free(void)
{
    g_sess.in_use = false;
}

static int vid_configure_input(cz_video_session_t *s)
{
    cz_mmal_port_t *p = s->in;
    /* Keep the geometry and colour space the component reported; only the
     * encoding identity, framing and our buffering are pushed.  Overwriting
     * es with zeros/ guesses makes the worker accept the port but decode
     * nothing (measured on hardware).                                    */
    p->fmt_type = CZ_MMAL_ES_VIDEO;
    p->encoding = CZ_MMAL_ENC_H264;
    p->encoding_variant = CZ_MMAL_ENC_VARIANT_H264_DEFAULT;
    p->flags |= CZ_MMAL_ES_FLAG_FRAMED;
    /* Ask for our own input buffering: the port reports only 1 x 2048, which
     * is too small for one access unit, and the worker refuses anything
     * larger than what the port was configured with.                    */
    p->buffer_num = 4;
    p->buffer_size = VID_IN_DMA;
    int r = cz_mmal_port_info_set(p);
    if (r < 0) {
        CZ_LOGE(VID_TAG, "input format refused (%d)", r);
        return r;
    }
    return cz_mmal_port_enable(p);
}

static int vid_which(cz_video_session_t *s, const cz_mmal_buffer_t *hdr);

/* After the port was disabled: wait until the VPU has returned every buffer. */
static void vid_collect(cz_video_session_t *s, int ms)
{
    u64 end = cz_time_ms() + (u64)ms;
    while (s->out_at_vpu) {
        i64 left = (i64)(end - cz_time_ms());
        cz_mmal_buffer_t hdr;
        void *dst = s->zero ? NULL : s->out_dma[0];
        int w = left > 0 ? cz_mmal_port_wait(s->out, &hdr, dst, s->out_size, NULL, (int)left) : -CZ_ETIMEDOUT;
        if (w == -CZ_ESHUTDOWN)
            s->pending_rx = dst;
        if (w < 0) {
            CZ_LOGW(VID_TAG, "buffers %02x not returned (%d)", s->out_at_vpu, w);
            s->out_at_vpu = 0;          /* taking them back decides         */
        } else if (w == CZ_MM_IN_FRAME) {
            int j = vid_which(s, &hdr);
            if (j >= 0)
                s->out_at_vpu &= (u8)~(1u << j);
        }
    }
}

/* The port must be disabled to change its buffers.  Disabling re-reads
 * the port and so loses the announced format, which has to be committed after it. */
static int vid_stop_out(cz_video_session_t *s)
{
    if (s->out->buffer_size < s->out->buffer_size_min)      /* already the new minimum */
        s->out->buffer_size = s->out->buffer_size_min;
    cz_mmal_port_t want = *s->out;
    int r = cz_mmal_port_disable(s->out);
    if (r < 0)
        return r;
    want.enabled = false;
    *s->out = want;
    vid_collect(s, VID_OPEN_MS);
    return s->pending_rx ? -CZ_ESHUTDOWN : 0;
}

/* The decoder reports its real geometry in an EVENT_FORMAT_CHANGED.  The port
 * is disabled by then, so push what it asked for and re-arm the buffers.   */
static int vid_reconfig(cz_video_session_t *s)
{
    s->st.events_format++;
    int r = vid_stop_out(s);
    if (r < 0)
        return r;
    s->held = -1;
    vid_geom(s);
    u32 size = s->out->buffer_size_recommended ? s->out->buffer_size_recommended
                                               : s->coded_w * s->coded_h * 3u / 2u;
    r = vid_alloc_out(s, size);
    if (r < 0)
        return r;
    s->out->buffer_num = VID_OUT_BUFS;
    s->out->buffer_size = s->out_size;
    /* Upstream pushes the announced format before re-enabling; without this the
     * worker keeps its old surface and never fills a picture.              */
    r = cz_mmal_port_info_set(s->out);
    if (r < 0) {
        CZ_LOGE(VID_TAG, "output format push after change failed (%d)", r);
        return r;
    }
    r = cz_mmal_port_enable(s->out);
    if (r < 0) {
        CZ_LOGE(VID_TAG, "output enable after format change failed (%d)", r);
        return r;
    }
    vid_queue_out(s);
    CZ_LOGI(VID_TAG, "geometry %ux%u visible %ux%u at (%u,%u)", s->coded_w, s->coded_h,
            s->disp_w, s->disp_h, s->disp_x, s->disp_y);
    return 0;
}

static int vid_configure_output(cz_video_session_t *s)
{
    cz_mmal_port_t *p = s->out;
    /* The decoder answers with I420 already on this firmware; ask for it only
     * when the port came up OPAQUE/unknown.  Everything else - geometry,
     * crop, frame rate, colour space, extradata - stays exactly as reported:
     * a zeroed es was accepted by PORT_INFO_SET but produced no pictures. */
    if (p->encoding == CZ_MMAL_ENC_OPAQUE || p->encoding == 0)
        p->encoding = CZ_MMAL_ENC_I420;
    p->fmt_type = CZ_MMAL_ES_VIDEO;
    u32 want_num = p->buffer_num_recommended ? p->buffer_num_recommended : VID_OUT_BUFS;
    if (want_num < VID_OUT_BUFS)
        want_num = VID_OUT_BUFS;
    p->buffer_num = want_num;
    if (!p->buffer_size)
        p->buffer_size = p->buffer_size_recommended ? p->buffer_size_recommended : VID_MIN_OUT;
    int r = cz_mmal_port_info_set(p);
    if (r < 0) {
        CZ_LOGE(VID_TAG, "output format refused (%d)", r);
        return r;
    }
    /* Measured on hardware: enabling without a prior PORT_INFO_SET is refused
     * (-CZ_EINVAL), so the push above is required, not optional.         */
    return cz_mmal_port_enable(p);
}

extern __typeof__(cz_setting_get_int) cz_setting_get_int __attribute__((weak));

/* Asks the firmware for zero copy; the output port is still disabled. */
static int vid_zero_on(cz_video_session_t *s)
{
    int r = cz_smem_open();
    if (r < 0)
        return r;
    r = cz_mmal_port_zero_copy(s->out, true);
    if (r < 0)
        cz_smem_close();
    else
        s->zero = true;
    return r;
}

/* Back to copies, when the firmware took the mode but not the memory. */
static int vid_zero_off(cz_video_session_t *s)
{
    vid_free_out(s);
    int r = cz_mmal_port_disable(s->out);
    if (r == 0)
        r = cz_mmal_port_zero_copy(s->out, false);
    s->zero = false;
    cz_smem_close();
    return r < 0 ? r : cz_mmal_port_enable(s->out);
}

cz_video_way_t cz_video_way(const cz_video_session_t *s)
{
    return s && s->zero ? CZ_VIDEO_WAY_ZERO : CZ_VIDEO_WAY_COPY;
}

int cz_video_open(cz_video_session_t **out, int present)
{
    return cz_video_open_way(out, present, CZ_VIDEO_WAY_AUTO);
}

int cz_video_open_way(cz_video_session_t **out, int present, cz_video_way_t way)
{
    if (!out)
        return -CZ_EINVAL;
    *out = NULL;
    if (cz_platform() != CZ_PLATFORM_HW)
        return -CZ_ENODEV;              /* PV builds have no VideoCore      */
    if (g_sess.in_use) {
        CZ_LOGW(VID_TAG, "a session is already running");
        return -CZ_EBUSY;
    }
    memset(&g_sess, 0, sizeof g_sess);
    g_sess.present = present;
    g_sess.held = -1;
    bool must = way == CZ_VIDEO_WAY_ZERO;
    if (way == CZ_VIDEO_WAY_AUTO && cz_setting_get_int && !cz_setting_get_int("video.zero_copy", 1))
        way = CZ_VIDEO_WAY_COPY;

    int r = cz_mmal_session_acquire();
    if (r < 0) {
        CZ_LOGE(VID_TAG, "mmal open failed (%d)", r);
        return r;
    }
    r = cz_mmal_component_create("video_decode", &g_sess.comp);
    if (r < 0) {
        CZ_LOGE(VID_TAG, "video_decode create failed (%d)", r);
        cz_mmal_session_release();
        return r;
    }
    g_sess.in = cz_mmal_port(g_sess.comp, CZ_MMAL_PORT_INPUT, 0);
    g_sess.out = cz_mmal_port(g_sess.comp, CZ_MMAL_PORT_OUTPUT, 0);
    if (!g_sess.in || !g_sess.out) {
        CZ_LOGE(VID_TAG, "video_decode has no input/output port");
        cz_mmal_component_destroy(g_sess.comp);
        cz_mmal_session_release();
        vid_free();
        return -CZ_ENODEV;
    }
    r = cz_mmal_component_enable(g_sess.comp);
    if (r < 0) {
        CZ_LOGE(VID_TAG, "component enable failed (%d)", r);
        cz_mmal_component_destroy(g_sess.comp);
        cz_mmal_session_release();
        vid_free();
        return r;
    }
    if (way != CZ_VIDEO_WAY_COPY) {
        r = vid_zero_on(&g_sess);
        if (r < 0) {
            CZ_LOGW(VID_TAG, "no zero copy (%d)", r);
            if (must)
                goto fail;
        }
    }
    g_sess.in_dma = cz_dma_alloc(VID_IN_DMA, 32);
    if (!g_sess.in_dma) {
        r = -CZ_ENOMEM;
        goto fail;
    }

    /* Start from whatever the port reported; a FORMAT_CHANGED later replaces
     * it with the real coded size and buffer requirement.                 */
    vid_geom(&g_sess);
    r = vid_configure_input(&g_sess);
    if (r < 0)
        goto fail;
    r = vid_configure_output(&g_sess);
    if (r < 0)
        goto fail;
    r = vid_alloc_out(&g_sess, g_sess.out->buffer_size_recommended);
    if (r < 0 && g_sess.zero && !must) {
        r = vid_zero_off(&g_sess);
        if (r == 0)
            r = vid_alloc_out(&g_sess, g_sess.out->buffer_size_recommended);
    }
    if (r < 0)
        goto fail;
    vid_queue_out(&g_sess);

    /* Some builds hold a decoder idle until its clock input is live; enabling
     * it is harmless when unneeded, so we try and only report the result. */
    cz_mmal_port_t *clk = cz_mmal_port(g_sess.comp, CZ_MMAL_PORT_CLOCK, 0);
    if (clk) {
        int cr = cz_mmal_port_enable(clk);
        CZ_LOGI(VID_TAG, "clock port enable -> %d", cr);
    }

    /* Give the decoder a moment to announce its geometry before any data. */
    cz_mmal_buffer_t hdr;
    cz_mm_fmt_changed_t fc;
    int w = cz_mmal_port_wait(g_sess.out, &hdr, g_sess.zero ? NULL : g_sess.out_dma[0], g_sess.out_size,
                              &fc, VID_OPEN_MS / 3);
    if (w == -CZ_ESHUTDOWN) {
        g_sess.pending_rx = g_sess.out_dma[0];
        r = w;
        goto fail;
    }
    if (w == CZ_MM_IN_FORMAT_CHANGED) {
        if (vid_reconfig(&g_sess) < 0) {
            r = -CZ_EIO;
            goto fail;
        }
    } else if (w == CZ_MM_IN_FRAME) {
        int j = g_sess.zero ? vid_which(&g_sess, &hdr) : 0;
        if (j >= 0)
            vid_queue_one(&g_sess, (unsigned)j);    /* nothing changed: put it back */
    }
    g_sess.in_use = true;
    *out = &g_sess;
    CZ_LOGI(VID_TAG, "session open: coded %ux%u, csc=%s, %s", g_sess.coded_w,
            g_sess.coded_h, cz_video_csc_name(), g_sess.zero ? "zero copy" : "bulk copies");
    return 0;

fail:
    vid_release_buffers(&g_sess);
    vid_free();
    return r;
}

void cz_video_close(cz_video_session_t *s)
{
    if (!s || s != &g_sess || !s->in_use)
        return;
    (void)cz_mmal_port_disable(s->out);
    vid_collect(s, VID_OPEN_MS / 3);
    (void)cz_mmal_port_disable(s->in);
    vid_release_buffers(s);
    s->in_use = false;
    CZ_LOGI(VID_TAG, "session closed after %u frames", s->st.frames);
}

int cz_video_feed(cz_video_session_t *s, const u8 *data, u32 len, u32 flags,
                  int timeout_ms)
{
    if (!s || s != &g_sess || !s->in_use)
        return -CZ_EINVAL;
    if (s->pending_rx)
        return -CZ_ESHUTDOWN;
    if (len && (!data || len > VID_IN_DMA))
        return -CZ_EINVAL;
    cz_mmal_buffer_t b;
    memset(&b, 0, sizeof b);
    if (len)
        memcpy(s->in_dma, data, len);
    b.data_bus = CZ_PHYS_TO_BUS(s->in_dma);
    b.alloc_size = VID_IN_DMA;
    b.length = len;
    b.flags = flags;
    b.pts = b.dts = CZ_MMAL_TIME_UNKNOWN;
    int r = cz_mmal_buf_send(s->in, &b, s->in_dma, timeout_ms > 0 ? timeout_ms : VID_WAIT_MS);
    if (r == 0)
        CZ_LOGD(VID_TAG, "fed %u bytes flags 0x%x", len, flags);
    return r;
}

/* Point an i420 view at the planes of a received picture. */
static void vid_view(cz_video_session_t *s, const cz_mmal_buffer_t *hdr, const u8 *base)
{
    cz_i420_t img;
    memset(&img, 0, sizeof img);
    int w = (int)(s->coded_w & ~1u), h = (int)(s->coded_h & ~1u);
    u32 y_pitch, c_pitch;
    if (hdr->ts_valid && hdr->ts_planes >= 2u) {
        y_pitch = hdr->ts_pitch[0] ? hdr->ts_pitch[0] : (u32)w;
        c_pitch = hdr->ts_pitch[1] ? hdr->ts_pitch[1] : (u32)(w / 2);
        img.y = base + hdr->offset + hdr->ts_offset[0];
        img.u = base + hdr->offset + hdr->ts_offset[1];
        img.v = base + hdr->offset + hdr->ts_offset[2];
    } else {
        /* A packed planar fallback: y | u | v in that order.            */
        y_pitch = (u32)w;
        c_pitch = (u32)(w / 2);
        img.y = base + hdr->offset;
        img.u = img.y + luma_bytes(w, h);
        img.v = img.u + (size_t)(w / 2) * (size_t)(h / 2);
    }
    img.width = w;
    img.height = h;
    img.y_stride = (int)y_pitch;
    img.c_stride = (int)c_pitch;
    s->img = img;
    s->img_base = base;
}

/* Which of our own buffers the VPU echoed back; -1 when it did not match. */
static int vid_which(cz_video_session_t *s, const cz_mmal_buffer_t *hdr)
{
    if (s->zero) {                      /* the bytes are in that one, no other */
        for (unsigned i = 0; i < VID_OUT_BUFS; i++)
            if ((s->out_at_vpu & (1u << i)) && s->lent[i] == hdr->data_bus)
                return (int)i;
        return -1;
    }
    for (unsigned i = 0; i < VID_OUT_BUFS; i++)
        if ((s->out_at_vpu & (1u << i)) && CZ_PHYS_TO_BUS(s->out_dma[i]) == hdr->data_bus)
            return (int)i;
    for (unsigned i = 0; i < VID_OUT_BUFS; i++)   /* fall back: any queued one */
        if (s->out_at_vpu & (1u << i))
            return (int)i;
    return -1;
}

/* One wait on the output port.  Returns 0 when a picture is ready (*img /
 * *eos filled), 1 when there was traffic for another port and we should keep
 * waiting, and <0 for a real failure or a timeout.                       */
static int vid_take_frame(cz_video_session_t *s, cz_i420_t *img, bool *eos, int left_ms)
{
    cz_mmal_buffer_t hdr;
    cz_mm_fmt_changed_t fc;
    unsigned free_i = VID_OUT_BUFS;
    if (s->zero && s->held >= 0) {      /* the caller is done with it       */
        s->held = -1;
        vid_queue_out(s);
    }
    for (unsigned i = 0; i < VID_OUT_BUFS && !s->zero; i++)
        if (!(s->out_at_vpu & (1u << i))) { free_i = i; break; }
    void *dst = free_i < VID_OUT_BUFS ? s->out_dma[free_i] : NULL;
    int w = cz_mmal_port_wait(s->out, &hdr, dst, s->out_size, &fc, left_ms);
    if (w == -CZ_ESHUTDOWN) {
        s->pending_rx = dst;
        return w;
    }
    if (w == 0 || w == CZ_MM_IN_OTHER_PORT)
        return 1;                       /* traffic for another port           */
    if (w == CZ_MM_IN_FORMAT_CHANGED) {
        (void)fc;
        return vid_reconfig(s) < 0 ? -CZ_EIO : 1;
    }
    if (w == CZ_MM_IN_EVENT) {
        s->st.events_other++;
        CZ_LOGW(VID_TAG, "event 0x%08x", cz_mmal_last_event());
        return 1;
    }
    if (w != CZ_MM_IN_FRAME)
        return w < 0 ? w : -CZ_EIO;

    int j = vid_which(s, &hdr);
    if (j < 0) {
        CZ_LOGW(VID_TAG, "frame with no matching buffer");
        return -CZ_EPROTO;
    }
    s->out_at_vpu &= (u8)~(1u << j);      /* the VPU released that one     */
    if ((hdr.flags & CZ_MMAL_BH_FLAG_EOS) && hdr.length == 0) {
        *eos = true;
        img->width = img->height = 0;
        vid_queue_out(s);
        return 0;
    }
    if (s->zero) {
        if (!hdr.length) {              /* given back unused                */
            vid_queue_out(s);
            return 1;
        }
        if (hdr.offset > s->out_size || hdr.length > s->out_size - hdr.offset) {
            CZ_LOGE(VID_TAG, "a picture of %u bytes at %u in a buffer of %u", hdr.length, hdr.offset, s->out_size);
            return -CZ_EPROTO;
        }
        dst = s->out_dma[j];
        s->held = j;
        cz_dcache_invalidate(dst, hdr.offset + hdr.length);   /* lines read ahead while it was lent */
    }
    /* Otherwise MMAL returns CPU-visible bytes, including short inline messages. */
    vid_view(s, &hdr, dst ? dst : s->out_dma[j]);
    *img = s->img;
    s->st.frames++;
    s->st.src_w = s->coded_w;
    s->st.src_h = s->coded_h;
    s->st.out_w = s->disp_w;
    s->st.out_h = s->disp_h;
    vid_queue_out(s);                     /* keep the VPU supplied         */
    /* A zero-length buffer without EOS is a stall, not a picture.     */
    if (hdr.length == 0)
        return -CZ_EAGAIN;
    cz_yield();                       /* let other threads convert      */
    return 0;
}

int cz_video_next(cz_video_session_t *s, cz_i420_t *img, bool *eos, int timeout_ms)
{
    if (!s || s != &g_sess || !s->in_use || !img || !eos)
        return -CZ_EINVAL;
    if (s->pending_rx)
        return -CZ_ESHUTDOWN;
    *img = s->img;
    *eos = false;
    if (timeout_ms == 0) {
        for (;;) {
            int r = vid_take_frame(s, img, eos, 0);
            if (r != 1)
                return r;
        }
    }
    int to = timeout_ms < 0 ? VID_WAIT_MS : timeout_ms;
    u64 deadline = cz_time_us() + (u64)to * 1000u;
    for (;;) {
        int left_ms = (cz_time_us() >= deadline) ? 0
                       : (int)((deadline - cz_time_us()) / 1000u);
        if (left_ms <= 0) {
            CZ_LOGW(VID_TAG, "nothing on the output port (%d ms): frames=%u format events=%u other=%u",
                    to, s->st.frames, s->st.events_format, s->st.events_other);
            return -CZ_ETIMEDOUT;
        }
        int r = vid_take_frame(s, img, eos, left_ms);
        if (r != 1)
            return r;
    }
}

/* A view of just the visible region, so presentation maths uses the display
 * size rather than the coded one.                                          */
cz_i420_t cz_video_visible(const cz_video_session_t *s, const cz_i420_t *full)
{
    cz_i420_t v = *full;
    u32 x = s->disp_x & ~1u, y = s->disp_y & ~1u;
    u32 w = s->disp_w & ~1u, h = s->disp_h & ~1u;
    if (!w || !h || x + w > (u32)full->width || y + h > (u32)full->height)
        return v;
    v.y = full->y + (size_t)y * (size_t)full->y_stride + x;
    v.u = full->u + (size_t)(y / 2) * (size_t)full->c_stride + (x / 2);
    v.v = full->v + (size_t)(y / 2) * (size_t)full->c_stride + (x / 2);
    v.width = (int)w;
    v.height = (int)h;
    return v;
}

int cz_video_render(cz_video_session_t *s, const cz_i420_t *img, u16 *fb,
                    int dst_w, int dst_h, int dst_stride)
{
    if (!s || s != &g_sess || !img || !img->width || !fb || dst_w <= 0 || dst_h <= 0)
        return -CZ_EINVAL;
    cz_i420_t vis = cz_video_visible(s, img);
    switch (s->present) {
    case CZ_VIDEO_PRESENT_LETTERBOX:
        return cz_video_i420_letterbox_rgb565(&vis, fb, dst_w, dst_h, dst_stride, 0);
    case CZ_VIDEO_PRESENT_FILLED:
        return cz_video_i420_to_rgb565(&vis, fb, dst_w, dst_h, dst_stride);
    default:
        return 0;                       /* NONE: benchmark only            */
    }
}

/* One access unit is one buffer.  An IDR starts the picture as a keyframe. */
static bool au_is_idr(const u8 *p, u32 len)
{
    size_t cur = 0;
    cz_nal_t nal;
    while (cz_nal_next(p, len, &cur, &nal) == 0)
        if (nal.type == 5)
            return true;
    return false;
}

static u32 au_flags(const u8 *p, u32 len)
{
    u32 f = CZ_MMAL_BH_FLAG_FRAME_START | CZ_MMAL_BH_FLAG_FRAME_END;
    if (au_is_idr(p, len))
        f |= CZ_MMAL_BH_FLAG_KEYFRAME;
    return f;
}

/* Pull every picture that is available: the first wait is generous because a
 * decoder buffers ahead, later ones stay short so an idle pipeline stops fast.
 * Returns 0 when the queue ran dry or EOS arrived, <0 on a real error.    */
static int vid_drain(cz_video_session_t *s, cz_video_frame_fn cb, void *arg,
                     cz_video_cancel_fn cancel, void *cancel_arg,
                     int first_ms, int later_ms, bool *eos_hit)
{
    int wait = first_ms;
    for (;;) {
        if (cancel && cancel(cancel_arg))
            return -CZ_ECANCELED;
        cz_i420_t img;
        bool eos = false;
        int w = cz_video_next(s, &img, &eos, wait);
        if (eos) {
            *eos_hit = true;
            return 0;
        }
        if (w == -CZ_ETIMEDOUT)
            return 0;                  /* nothing more right now             */
        if (w < 0)
            return w;
        if (cb) {
            int cb_r = cb(&img, arg);
            if (cb_r)
                return cb_r < 0 ? cb_r : -CZ_ECANCELED;
        }
        wait = later_ms;
    }
}

int cz_video_run_mem(cz_video_session_t *s, const u8 *annexb, size_t size,
                     cz_video_present_t present, cz_video_frame_fn cb, void *arg,
                     cz_video_cancel_fn cancel, void *cancel_arg,
                     cz_video_stats_t *stats)
{
    if (!s || s != &g_sess || !annexb || !size)
        return -CZ_EINVAL;
    s->present = (int)present;
    memset(&s->st, 0, sizeof s->st);
    u64 t0 = cz_time_us();

    static const unsigned caps[] = { 256u, 1024u, 4096u };
    cz_au_t *aus = NULL;
    int n = -CZ_ENOSPC;
    for (unsigned c = 0; c < CZ_ARRAY_SIZE(caps); c++) {
        aus = cz_malloc(caps[c] * sizeof *aus);
        if (!aus)
            return -CZ_ENOMEM;
        n = cz_au_split(annexb, size, aus, caps[c]);
        if (n >= 0)
            break;
        cz_free(aus);
        aus = NULL;
    }
    if (n < 0) {
        cz_free(aus);
        CZ_LOGE(VID_TAG, "no access units (%d)", n);
        return n;
    }

    int r = 0;
    bool eos = false;
    for (int i = 0; i < n; i++) {
        if (cancel && cancel(cancel_arg)) {
            r = -CZ_ECANCELED;
            break;
        }
        r = cz_video_feed(s, annexb + aus[i].off, aus[i].len,
                          au_flags(annexb + aus[i].off, aus[i].len), VID_WAIT_MS);
        if (r < 0)
            break;
        /* Keep up to 2 AUs in flight so the VPU decodes frame N+1 while the
         * ARM converts frame N; poll non-blocking for extra buffered frames.
         * Those shorten the lead, so the next AUs must not wait for a picture. */
        int first_ms = (u32)i + 1u - s->st.frames < 3u ? 0 : 120;
        r = vid_drain(s, cb, arg, cancel, cancel_arg, first_ms, 0, &eos);
        if (r < 0 || eos)
            break;
    }
    cz_free(aus);
    if (r == -CZ_ETIMEDOUT)
        r = 0;

    /* End of stream so the decoder releases its last pictures cleanly.   */
    if (r >= 0 && !eos) {
        (void)cz_video_feed(s, NULL, 0, CZ_MMAL_BH_FLAG_EOS, VID_WAIT_MS);
        r = vid_drain(s, cb, arg, cancel, cancel_arg, 1500, 300, &eos);
        if (r == -CZ_ETIMEDOUT)
            r = 0;
    }
    s->st.total_us = cz_time_us() - t0;
    if (stats)
        *stats = s->st;
    return r;
}
