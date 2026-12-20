/* services/video: VideoCore IV hardware JPEG decoder (`ril.image_decode`).
 *
 * Feeds a JPEG image in 64 KiB DMA chunks to MMAL `ril.image_decode`, handles
 * the output FORMAT_CHANGED event to allocate the exact cacheable I420 frame
 * buffer, receives the decoded picture via VCHIQ bulk RX, and letterboxes it
 * into the caller's RGB565 surface using cz_video_i420_letterbox_rgb565(). */
#include <cz/types.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/mmal.h>
#include <cz/video.h>
#include <string.h>

#define JPG_TAG        "jpeg"
#define JPG_IN_CHUNK   (80u * 1024u) /* ril.image_decode buffer_size_min = 81920 */
#define JPG_TIMEOUT_MS 3000

static int jpg_setup_ports(cz_mmal_port_t *in, cz_mmal_port_t *out)
{
    in->fmt_type = CZ_MMAL_ES_VIDEO;
    in->encoding = CZ_MMAL_ENC_JPEG;
    in->encoding_variant = 0;
    in->buffer_num = in->buffer_num_min ? in->buffer_num_min : 2u;
    in->buffer_size = in->buffer_size_min > JPG_IN_CHUNK ? in->buffer_size_min : JPG_IN_CHUNK;
    int r = cz_mmal_port_info_set(in);
    if (r < 0) { CZ_LOGW(JPG_TAG, "in info_set failed (%d)", r); return r; }
    r = cz_mmal_port_enable(in);
    if (r < 0) { CZ_LOGW(JPG_TAG, "in enable failed (%d)", r); return r; }

    out->fmt_type = CZ_MMAL_ES_VIDEO;
    out->encoding = CZ_MMAL_ENC_I420;
    out->buffer_num = 1;
    out->buffer_size = out->buffer_size_recommended ? out->buffer_size_recommended : 406272u;
    r = cz_mmal_port_info_set(out);
    if (r < 0) { CZ_LOGW(JPG_TAG, "out info_set failed (%d)", r); return r; }
    r = cz_mmal_port_enable(out);
    if (r < 0) CZ_LOGW(JPG_TAG, "out enable failed (%d)", r);
    return r;
}

static int jpg_alloc_queue_out(cz_mmal_port_t *out, void **buf_p, u32 *size_p)
{
    cz_free(*buf_p);
    *buf_p = NULL;
    u32 want = out->buffer_size_recommended ? out->buffer_size_recommended : out->buffer_size;
    if (want < 4096u) want = 406272u;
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
    return cz_mmal_buf_send(out, &b, NULL, JPG_TIMEOUT_MS);
}

static int jpg_feed_all(cz_mmal_port_t *in, void *in_dma, const u8 *jpeg, size_t len)
{
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > JPG_IN_CHUNK) chunk = JPG_IN_CHUNK;
        memcpy(in_dma, jpeg + off, chunk);
        cz_mmal_buffer_t b;
        memset(&b, 0, sizeof b);
        b.data_bus = CZ_PHYS_TO_BUS(in_dma);
        b.alloc_size = JPG_IN_CHUNK;
        b.length = (u32)chunk;
        b.pts = b.dts = CZ_MMAL_TIME_UNKNOWN;
        if (off == 0) b.flags |= CZ_MMAL_BH_FLAG_FRAME_START;
        if (off + chunk == len) b.flags |= CZ_MMAL_BH_FLAG_FRAME_END | CZ_MMAL_BH_FLAG_EOS;
        int r = cz_mmal_buf_send(in, &b, in_dma, JPG_TIMEOUT_MS);
        if (r < 0) return r;
        off += chunk;
    }
    return 0;
}

static void jpg_build_i420(const cz_mmal_port_t *out, const cz_mmal_buffer_t *hdr,
                           const u8 *base, cz_i420_t *img)
{
    const cz_mm_video_format_t *v = &out->es.video;
    int cw = (int)(v->width & ~1u), ch = (int)(v->height & ~1u);
    int vw = (v->crop.width > 0 && v->crop.width <= cw) ? (v->crop.width & ~1) : cw;
    int vh = (v->crop.height > 0 && v->crop.height <= ch) ? (v->crop.height & ~1) : ch;
    u32 yp = (hdr->ts_valid && hdr->ts_pitch[0]) ? hdr->ts_pitch[0] : (u32)cw;
    u32 cp = (hdr->ts_valid && hdr->ts_pitch[1]) ? hdr->ts_pitch[1] : (u32)(cw / 2);
    memset(img, 0, sizeof *img);
    img->width = vw;
    img->height = vh;
    img->y_stride = (int)yp;
    img->c_stride = (int)cp;
    if (hdr->ts_valid && hdr->ts_planes >= 3u) {
        img->y = base + hdr->offset + hdr->ts_offset[0];
        img->u = base + hdr->offset + hdr->ts_offset[1];
        img->v = base + hdr->offset + hdr->ts_offset[2];
    } else {
        img->y = base + hdr->offset;
        img->u = img->y + (size_t)yp * (size_t)ch;
        img->v = img->u + (size_t)cp * (size_t)(ch / 2);
    }
}

static int jpg_reconfig_out(cz_mmal_port_t *out, void **out_buf, u32 *out_size)
{
    int r = cz_mmal_port_disable(out);
    if (r < 0) return r;
    out->encoding = CZ_MMAL_ENC_I420;
    out->buffer_num = 1;
    out->buffer_size = out->buffer_size_recommended ? out->buffer_size_recommended : out->buffer_size;
    r = cz_mmal_port_info_set(out);
    if (r < 0) return r;
    r = cz_mmal_port_enable(out);
    if (r < 0) return r;
    return jpg_alloc_queue_out(out, out_buf, out_size);
}

int cz_video_decode_jpeg(const u8 *jpeg, size_t len, u16 *dst_rgb565,
                         int dst_w, int dst_h, int dst_stride)
{
    if (!jpeg || len < 4u || !dst_rgb565 || dst_w <= 0 || dst_h <= 0)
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
    void *in_dma = cz_dma_alloc(JPG_IN_CHUNK, 32);
    void *out_buf = NULL;
    u32 out_size = 0;
    if (!in || !out || !in_dma) {
        r = -CZ_ENOMEM;
        goto cleanup;
    }
    if ((r = jpg_setup_ports(in, out)) < 0 ||
        (r = jpg_alloc_queue_out(out, &out_buf, &out_size)) < 0 ||
        (r = jpg_feed_all(in, in_dma, jpeg, len)) < 0)
        goto cleanup;

    for (int tries = 0; tries < 8; tries++) {
        cz_mmal_buffer_t hdr;
        cz_mm_fmt_changed_t fc;
        cz_dcache_invalidate(out_buf, out_size);
        int w = cz_mmal_port_wait(out, &hdr, out_buf, out_size, &fc, JPG_TIMEOUT_MS);
        if (w == 0 || w == CZ_MM_IN_EVENT)
            continue;
        if (w == CZ_MM_IN_FORMAT_CHANGED) {
            r = jpg_reconfig_out(out, &out_buf, &out_size);
            if (r < 0) break;
            continue;
        }
        if (w == CZ_MM_IN_FRAME && hdr.length > 0) {
            cz_dcache_invalidate(out_buf, out_size);
            cz_i420_t img;
            jpg_build_i420(out, &hdr, (const u8 *)out_buf, &img);
            CZ_LOGI(JPG_TAG, "hw jpeg decoded %dx%d (%u bytes)", img.width, img.height, hdr.length);
            cz_video_i420_letterbox_rgb565(&img, dst_rgb565, dst_w, dst_h, dst_stride, 0);
            r = 0;
            break;
        }
        r = w < 0 ? w : -CZ_EIO;
        break;
    }

cleanup:
    if (out) (void)cz_mmal_port_disable(out);
    if (in) (void)cz_mmal_port_disable(in);
    cz_free(out_buf);
    cz_free(in_dma);
    cz_mmal_component_destroy(comp);
    cz_mmal_session_release();
    return r;
}
