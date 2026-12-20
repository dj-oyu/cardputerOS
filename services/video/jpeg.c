/* services/video: VideoCore IV hardware JPEG decoder (`ril.image_decode`).
 *
 * Streams a JPEG image in `in->buffer_size` DMA chunks (80 KiB min) to MMAL
 * `ril.image_decode` with strict 1-in-flight input ownership tracked via
 * CZ_MM_IN_OTHER_PORT, handles output FORMAT_CHANGED to allocate the exact
 * cacheable I420 frame buffer, receives the decoded picture via VCHIQ bulk RX,
 * and letterboxes it into the caller's RGB565 surface. */
#include <cz/types.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/mmal.h>
#include <cz/video.h>
#include <string.h>

#define JPG_TAG        "jpeg"
#define JPG_IN_CHUNK   (80u * 1024u) /* ril.image_decode buffer_size_min = 81920 */
#define JPG_WAIT_MS    3000

static int jpg_setup_ports(cz_mmal_port_t *in, cz_mmal_port_t *out)
{
    in->fmt_type = CZ_MMAL_ES_VIDEO;
    in->encoding = CZ_MMAL_ENC_JPEG;
    in->encoding_variant = 0;
    in->buffer_num = in->buffer_num_min > 2u ? in->buffer_num_min : 2u;
    in->buffer_size = in->buffer_size_min > JPG_IN_CHUNK ? in->buffer_size_min : JPG_IN_CHUNK;
    int r = cz_mmal_port_info_set(in);
    if (r < 0) {
        CZ_LOGW(JPG_TAG, "in info_set failed (%d)", r);
        return r;
    }
    r = cz_mmal_port_enable(in);
    if (r < 0) {
        CZ_LOGW(JPG_TAG, "in enable failed (%d)", r);
        return r;
    }

    out->fmt_type = CZ_MMAL_ES_VIDEO;
    out->encoding = CZ_MMAL_ENC_I420;
    out->buffer_num = out->buffer_num_min ? out->buffer_num_min : 1u;
    out->buffer_size = out->buffer_size_recommended ? out->buffer_size_recommended
                       : (out->buffer_size_min ? out->buffer_size_min : 406272u);
    r = cz_mmal_port_info_set(out);
    if (r < 0) {
        CZ_LOGW(JPG_TAG, "out info_set failed (%d)", r);
        return r;
    }
    r = cz_mmal_port_enable(out);
    if (r < 0)
        CZ_LOGW(JPG_TAG, "out enable failed (%d)", r);
    return r;
}

static int jpg_alloc_queue_out(cz_mmal_port_t *out, void **buf_p, u32 *size_p)
{
    cz_free(*buf_p);
    *buf_p = NULL;
    u32 want = out->buffer_size_recommended ? out->buffer_size_recommended : out->buffer_size;
    if (want < 4096u)
        want = 406272u;
    want = (want + 63u) & ~63u;
    void *mem = cz_memalign(64, want);
    if (!mem)
        return -CZ_ENOMEM;
    cz_dcache_invalidate(mem, want);
    *buf_p = mem;
    *size_p = want;

    cz_mmal_buffer_t b;
    memset(&b, 0, sizeof b);
    b.data_bus = CZ_PHYS_TO_BUS(mem);
    b.alloc_size = want;
    b.pts = b.dts = CZ_MMAL_TIME_UNKNOWN;
    return cz_mmal_buf_send(out, &b, NULL, 0);
}

static int jpg_feed_one(cz_mmal_port_t *in, void *in_dma, u32 in_cap,
                        const u8 *jpeg, size_t len, size_t *off_p)
{
    size_t off = *off_p;
    if (off >= len)
        return 0;
    size_t chunk = len - off;
    if (chunk > in_cap)
        chunk = in_cap;
    memcpy(in_dma, jpeg + off, chunk);
    cz_mmal_buffer_t b;
    memset(&b, 0, sizeof b);
    b.data_bus = CZ_PHYS_TO_BUS(in_dma);
    b.alloc_size = in_cap;
    b.length = (u32)chunk;
    b.pts = b.dts = CZ_MMAL_TIME_UNKNOWN;
    if (off == 0)
        b.flags |= CZ_MMAL_BH_FLAG_FRAME_START;
    if (off + chunk == len)
        b.flags |= CZ_MMAL_BH_FLAG_FRAME_END | CZ_MMAL_BH_FLAG_EOS;
    /* Use default bulk timeout (MM_BULK_MS) so a busy VPU never poisons TX FIFO. */
    int r = cz_mmal_buf_send(in, &b, in_dma, 0);
    if (r == 0)
        *off_p = off + chunk;
    CZ_LOGD(JPG_TAG, "feed %u/%u -> %d", (unsigned)*off_p, (unsigned)len, r);
    return r;
}

static bool jpg_build_i420(const cz_mmal_port_t *out, const cz_mmal_buffer_t *hdr,
                           const u8 *base, u32 buf_size, cz_i420_t *img)
{
    const cz_mm_video_format_t *v = &out->es.video;
    int cw = (int)(v->width & ~1u), ch = (int)(v->height & ~1u);
    if (cw <= 0 || ch <= 0)
        return false;
    int vw = (v->crop.width > 0 && v->crop.width <= cw) ? (v->crop.width & ~1) : cw;
    int vh = (v->crop.height > 0 && v->crop.height <= ch) ? (v->crop.height & ~1) : ch;
    u32 yp = (hdr->ts_valid && hdr->ts_pitch[0]) ? hdr->ts_pitch[0] : (u32)cw;
    u32 cp = (hdr->ts_valid && hdr->ts_pitch[1]) ? hdr->ts_pitch[1] : (u32)(cw / 2);
    if (vw <= 0 || vh <= 0 || yp < (u32)vw || cp < (u32)(vw / 2))
        return false;
    size_t y_off, u_off, v_off;
    if (hdr->ts_valid && hdr->ts_planes >= 3u) {
        y_off = (size_t)hdr->offset + (size_t)hdr->ts_offset[0];
        u_off = (size_t)hdr->offset + (size_t)hdr->ts_offset[1];
        v_off = (size_t)hdr->offset + (size_t)hdr->ts_offset[2];
    } else {
        y_off = (size_t)hdr->offset;
        u_off = y_off + (size_t)yp * (size_t)ch;
        v_off = u_off + (size_t)cp * (size_t)(ch / 2);
    }
    size_t y_end = y_off + (size_t)yp * (size_t)vh;
    size_t u_end = u_off + (size_t)cp * (size_t)(vh / 2);
    size_t v_end = v_off + (size_t)cp * (size_t)(vh / 2);
    if (y_end > buf_size || u_end > buf_size || v_end > buf_size) {
        CZ_LOGW(JPG_TAG, "i420 planes exceed buf_size=%u (y=%u u=%u v=%u)",
                buf_size, (unsigned)y_end, (unsigned)u_end, (unsigned)v_end);
        return false;
    }
    memset(img, 0, sizeof *img);
    img->width = vw;
    img->height = vh;
    img->y_stride = (int)yp;
    img->c_stride = (int)cp;
    img->y = base + y_off;
    img->u = base + u_off;
    img->v = base + v_off;
    return true;
}

static int jpg_reconfig_out(cz_mmal_port_t *out, const cz_mm_fmt_changed_t *fc,
                            void **out_buf, u32 *out_size)
{
    int r = cz_mmal_port_disable(out);
    if (r < 0)
        return r;
    /* cz_mmal_port_disable() refreshes the port cache via PORT_INFO_GET, so
     * re-apply the FORMAT_CHANGED geometry and buffer size before info_set(). */
    out->fmt_type = fc->format.type ? fc->format.type : CZ_MMAL_ES_VIDEO;
    out->encoding = CZ_MMAL_ENC_I420;
    out->encoding_variant = 0;
    out->es = fc->es;
    out->buffer_num_min = fc->buffer_num_min ? fc->buffer_num_min : out->buffer_num_min;
    out->buffer_num = out->buffer_num_min ? out->buffer_num_min : 1u;
    out->buffer_size_min = fc->buffer_size_min;
    out->buffer_size_recommended = fc->buffer_size_recommended;
    out->buffer_size = fc->buffer_size_recommended ? fc->buffer_size_recommended
                                                   : fc->buffer_size_min;
    r = cz_mmal_port_info_set(out);
    if (r < 0)
        return r;
    r = cz_mmal_port_enable(out);
    if (r < 0)
        return r;
    return jpg_alloc_queue_out(out, out_buf, out_size);
}

int cz_video_decode_jpeg(const u8 *jpeg, size_t len, u16 *dst_rgb565,
                         int dst_w, int dst_h, int dst_stride)
{
    if (!jpeg || len < 4u || !dst_rgb565 || dst_w <= 0 || dst_h <= 0 || dst_stride < dst_w)
        return -CZ_EINVAL;
    int r = cz_mmal_session_acquire();
    if (r < 0)
        return r;
    cz_mmal_drain();

    cz_mmal_component_t *comp = NULL;
    r = cz_mmal_component_create("ril.image_decode", &comp);
    if (r < 0) {
        cz_mmal_session_release();
        return r;
    }
    cz_mmal_port_t *in = cz_mmal_port(comp, CZ_MMAL_PORT_INPUT, 0);
    cz_mmal_port_t *out = cz_mmal_port(comp, CZ_MMAL_PORT_OUTPUT, 0);
    void *in_dma = NULL;
    void *out_buf = NULL;
    u32 out_size = 0;
    if (!in || !out) {
        r = -CZ_ENODEV;
        goto cleanup;
    }
    if ((r = cz_mmal_component_enable(comp)) < 0) {
        CZ_LOGW(JPG_TAG, "component enable failed (%d)", r);
        goto cleanup;
    }
    if ((r = jpg_setup_ports(in, out)) < 0)
        goto cleanup;
    u32 in_cap = in->buffer_size ? in->buffer_size : JPG_IN_CHUNK;
    in_dma = cz_dma_alloc(in_cap, 32);
    if (!in_dma) {
        r = -CZ_ENOMEM;
        goto cleanup;
    }
    if ((r = jpg_alloc_queue_out(out, &out_buf, &out_size)) < 0)
        goto cleanup;

    size_t off = 0;
    int in_inflight = 0;
    if ((r = jpg_feed_one(in, in_dma, in_cap, jpeg, len, &off)) < 0)
        goto cleanup;
    in_inflight = 1;

    r = -CZ_ETIMEDOUT;
    for (int tries = 0; tries < 32; tries++) {
        cz_mmal_buffer_t hdr;
        cz_mm_fmt_changed_t fc;
        memset(&hdr, 0, sizeof hdr);
        cz_dcache_invalidate(out_buf, out_size);
        int w = cz_mmal_port_wait(out, &hdr, out_buf, out_size, &fc, JPG_WAIT_MS);
        if (w == CZ_MM_IN_OTHER_PORT) {
            if (in_inflight > 0)
                in_inflight--;
            if (off < len && in_inflight == 0) {
                int fr = jpg_feed_one(in, in_dma, in_cap, jpeg, len, &off);
                if (fr < 0) {
                    r = fr;
                    break;
                }
                in_inflight = 1;
            }
            continue;
        }
        if (w == 0 || w == CZ_MM_IN_EVENT)
            continue;
        if (w == CZ_MM_IN_FORMAT_CHANGED) {
            r = jpg_reconfig_out(out, &fc, &out_buf, &out_size);
            CZ_LOGI(JPG_TAG, "reconfig -> %d (out_size=%u)", r, out_size);
            if (r < 0)
                break;
            continue;
        }
        if (w == CZ_MM_IN_FRAME) {
            if (hdr.length == 0)
                continue; /* flushed empty output buffer from port_disable(out) */
            cz_dcache_invalidate(out_buf, out_size);
            cz_i420_t img;
            if (!jpg_build_i420(out, &hdr, (const u8 *)out_buf, out_size, &img)) {
                r = -CZ_EPROTO;
                break;
            }
            CZ_LOGI(JPG_TAG, "hw jpeg decoded %dx%d (%u bytes)",
                    img.width, img.height, hdr.length);
            int cr = cz_video_i420_letterbox_rgb565(&img, dst_rgb565,
                                                    dst_w, dst_h, dst_stride, 0);
            r = cr >= 0 ? 0 : cr;
            break;
        }
        r = w < 0 ? w : -CZ_EIO;
        break;
    }

cleanup:
    if (out)
        (void)cz_mmal_port_disable(out);
    if (in)
        (void)cz_mmal_port_disable(in);
    cz_free(out_buf);
    cz_dma_free(in_dma);
    cz_mmal_component_destroy(comp);
    cz_mmal_session_release();
    return r;
}
