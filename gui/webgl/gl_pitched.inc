/* The render control list writes whole spans. Never hand an unaligned
 * public surface to V3D. Keep a tight CPU view and pad only the submitted
 * planes. An extra raster row aligns derivative quads with the GL origin. */
static void pitched_rows(void *dst, int dst_pitch, const void *src, int src_pitch,
                         int row, int h)
{
    for (int y = 0; y < h; ++y)
        memcpy((u8 *)dst + y*dst_pitch, (const u8 *)src + y*src_pitch, row);
}

static int submit_pitched(const cz_v3d_linked_draw_t *draw, bool align_quad)
{
    const int w = draw->width, h = draw->height;
    int pitch = CZ_ALIGN_UP(w, 8), top = align_quad && (h & 1);
    if (!top && pitch == w) return cz_v3d_submit_linked(draw);
    cz_v3d_linked_draw_t d = *draw;
    d.width = pitch;
    d.height += top;
    d.vp_y += top;
    if (d.clip_h) d.clip_y += top;
    int bpp = d.rgba ? 4 : 2;
    int size = pitch * CZ_ALIGN_UP(d.height, 4);
    float *rgba = gl_depth_plane(size);
    if (!rgba) return -CZ_ENOMEM;
    float *depth = draw->depth_out ? gl_depth_plane(size) : NULL;
    if (draw->depth_out && !depth) { gl_depth_release(rgba); return -CZ_ENOMEM; }
    d.out = (u16 *)rgba;
    d.depth_out = depth;
    u8 *row = (u8 *)rgba + top*pitch*bpp;
    if (d.retain) {
        memset(rgba, 0, size*bpp);
        pitched_rows(row, pitch*bpp, draw->out, w*bpp, w*bpp, h);
    }
    if (d.reload_depth && depth) {
        memset(depth, 0, size*4);
        pitched_rows(depth + top*pitch, pitch*4, draw->depth_out, w*4, w*4, h);
    }
    int rc = cz_v3d_submit_linked(&d);
    if (!rc) {
        pitched_rows(draw->out, w*bpp, row, pitch*bpp, w*bpp, h);
        if (depth) pitched_rows(draw->depth_out, w*4, depth + top*pitch, pitch*4, w*4, h);
    }
    if (depth) gl_depth_release(depth);
    gl_depth_release(rgba);
    return rc;
}
