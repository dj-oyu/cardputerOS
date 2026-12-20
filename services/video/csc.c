/* services/video: I420 -> RGB565 conversion and the geometry that places a
 * decoded picture on the panel (M3).
 *
 * The VideoCore hands us planar YUV420 (the isp component is not registered in
 * this firmware, see docs/modules/vc.md), so this file does the colour
 * conversion and the crop on the Cortex-A53.  Geometry follows the arithmetic
 * formal/cbmc_video_frame.c proves for any source between 16x16 and 1920x1080:
 * a crop-to-fill source rectangle inside the picture, or a letterbox destination
 * rectangle inside the panel - never a write past dst_w x dst_h pixels.
 *
 * Colour maths is ITU-R BT.601 limited range in fixed point (x256):
 *   R = 1.1644*(Y-16) + 1.5960*(Cr-128)
 *   G = 1.1644*(Y-16) - 0.8132*(Cb-128) - 0.3910*(Cr-128)
 *   B = 1.1644*(Y-16) + 2.0172*(Cb-128)
 * which rounds to 298 / 409 / -208 / -100 / 516 with a +128 bias before >>8.
 * Chroma is sampled nearest (every second luma column and row), which is what
 * a 4:2:0 picture means at 1:1 scale.
 *
 * The row itself is a weak symbol so an AArch64 build can install the NEON
 * version from csc_neon.c; this file alone must stay portable because
 * tests/host/video compiles it under ASan/UBSan.                     */
#include <cz/video.h>
#include "csc_priv.h"
#include <string.h>

/* The fast row is optional: linking without csc_neon.c leaves this NULL, which
 * is exactly how the host suite runs.                                   */
extern __typeof__(cz_csc_row_fast) cz_csc_row_fast __attribute__((weak));

const char *cz_video_csc_name(void) { return cz_csc_row_fast ? "neon" : "scalar"; }

static inline int clamp8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return v;
}

static inline u16 pack565(int r, int g, int b)
{
    return (u16)(((clamp8(r) >> 3) << 11) | ((clamp8(g) >> 2) << 5) | (clamp8(b) >> 3));
}

/* Chroma contribution tables, built once: BT.601 limited range in x256 fixed
 * point, exactly the products the per-pixel path would compute, so results are
 * bit-identical while the inner loop only adds and shifts.               */
struct chroma_lut {
    int r_cr[256];   /*  409 * (Cr - 128)                       */
    int g_cb[256];   /* -208 * (Cb - 128)                       */
    int g_cr[256];   /* -100 * (Cr - 128)                       */
    int b_cb[256];   /*  516 * (Cb - 128)                       */
};

static struct chroma_lut g_chroma;
static bool g_chroma_ready;

static const struct chroma_lut *chroma_lut(void)
{
    if (!g_chroma_ready) {
        for (int i = 0; i < 256; i++) {
            int d = i - 128;
            g_chroma.r_cr[i] = 409 * d;
            g_chroma.g_cb[i] = -208 * d;
            g_chroma.g_cr[i] = -100 * d;
            g_chroma.b_cb[i] = 516 * d;
        }
        g_chroma_ready = true;
    }
    return &g_chroma;
}

/* One pixel of BT.601 limited-range YUV420 -> RGB565. */
static inline u16 yuv420_to_565(u8 y, u8 cb, u8 cr)
{
    const struct chroma_lut *t = chroma_lut();
    int yy = 298 * ((int)y - 16) + 128;
    return pack565((yy + t->r_cr[cr]) >> 8,
                   (yy + t->g_cb[cb] + t->g_cr[cr]) >> 8,
                   (yy + t->b_cb[cb]) >> 8);
}

/* The portable row: one nearest sample per destination pixel.  `step` and
 * `cstep` are source bytes per destination pixel, so a 1:1 row walks
 * contiguously and this is the reference a vector version must reproduce.  */
void cz_csc_row_scalar(const u8 *y, const u8 *u, const u8 *v, int step,
                       u16 *dst, int count)
{
    /* 4:2:0 holds one chroma sample per two luma columns: handle a pair of
     * destination pixels from one chroma fetch, which halves the chroma
     * memory traffic on a contiguous row.  Arithmetic is unchanged.      */
    const struct chroma_lut *t = chroma_lut();
    int i = 0;
    if (step == 1) {
        for (; i + 1 < count; i += 2) {
            u8 cb = u[i >> 1], cr = v[i >> 1];
            int rcr = t->r_cr[cr], gcr = t->g_cr[cr], bcb = t->b_cb[cb], gcb = t->g_cb[cb];
            int y0 = 298 * ((int)y[i] - 16) + 128;
            int y1 = 298 * ((int)y[i + 1] - 16) + 128;
            dst[i] = pack565((y0 + rcr) >> 8, (y0 + gcb + gcr) >> 8, (y0 + bcb) >> 8);
            dst[i + 1] = pack565((y1 + rcr) >> 8, (y1 + gcb + gcr) >> 8, (y1 + bcb) >> 8);
        }
    }
    for (; i < count; i++) {          /* a scaled row samples chroma per pixel */
        int x = i * step;
        int yy = 298 * ((int)y[x] - 16) + 128;
        u8 cb = u[x >> 1], cr = v[x >> 1];
        dst[i] = pack565((yy + t->r_cr[cr]) >> 8,
                         (yy + t->g_cb[cb] + t->g_cr[cr]) >> 8,
                         (yy + t->b_cb[cb]) >> 8);
    }
}

static void row_convert(const u8 *y, const u8 *u, const u8 *v, int step,
                        u16 *dst, int count)
{
    /* The fast row reproduces this sampling exactly; it is only eligible for a
     * contiguous 1:1 walk, everything else keeps the reference path.     */
    if (cz_csc_row_fast && step == 1 && count >= 8) {
        cz_csc_row_fast(y, u, v, step, dst, count);
        return;
    }
    cz_csc_row_scalar(y, u, v, step, dst, count);
}

cz_box_t cz_video_fill_crop(int src_w, int src_h, int dst_w, int dst_h)
{
    cz_box_t c = { 0, 0, src_w, src_h };
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
        return c;
    long long lhs = (long long)src_w * dst_h;
    long long rhs = (long long)dst_w * src_h;
    if (lhs > rhs) {                    /* wider than the panel: crop columns */
        int w = (int)((long long)src_h * dst_w / dst_h);
        if (w < 1)
            w = 1;
        if (w > src_w)
            w = src_w;
        c.w = w;
        c.h = src_h;
        c.x = (src_w - w) / 2;
        c.y = 0;
    } else if (lhs < rhs) {             /* taller: crop rows                   */
        int h = (int)((long long)src_w * dst_h / dst_w);
        if (h < 1)
            h = 1;
        if (h > src_h)
            h = src_h;
        c.h = h;
        c.w = src_w;
        c.x = 0;
        c.y = (src_h - h) / 2;
    }
    return c;
}

cz_box_t cz_video_letterbox(int src_w, int src_h, int dst_w, int dst_h)
{
    cz_box_t r = { 0, 0, dst_w, dst_h };
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
        return r;
    long long lhs = (long long)src_w * dst_h;
    long long rhs = (long long)dst_w * src_h;
    if (lhs >= rhs) {                   /* fit the width, pad rows vertically  */
        int h = (int)((long long)dst_w * src_h / src_w);
        if (h < 1)
            h = 1;
        if (h > dst_h)
            h = dst_h;
        r.w = dst_w;
        r.h = h;
        r.x = 0;
        r.y = (dst_h - h) / 2;
    } else {                            /* fit the height, pad columns         */
        int w = (int)((long long)dst_h * src_w / src_h);
        if (w < 1)
            w = 1;
        if (w > dst_w)
            w = dst_w;
        r.h = dst_h;
        r.w = w;
        r.y = 0;
        r.x = (dst_w - w) / 2;
    }
    return r;
}

/* Convert one destination row from a source row: nearest sampling with integer
 * steps, so a 1:1 crop walks the weak fast row and anything scaled samples. */
static void convert_row(const cz_i420_t *src, int sy, const cz_box_t *crop,
                        u16 *dst, int dst_w)
{
    const u8 *y = src->y + (size_t)sy * (size_t)src->y_stride + (size_t)crop->x;
    const u8 *u = src->u + (size_t)(sy >> 1) * (size_t)src->c_stride + (size_t)(crop->x >> 1);
    const u8 *v = src->v + (size_t)(sy >> 1) * (size_t)src->c_stride + (size_t)(crop->x >> 1);
    if (crop->w == dst_w) {
        row_convert(y, u, v, 1, dst, dst_w);
        return;
    }
    /* Horizontal scale: map each destination column into the crop.  The source
     * x is always inside the picture because the crop came out of it.      */
    for (int dx = 0; dx < dst_w; dx++) {
        int sx = (int)(((long long)dx * crop->w + dst_w / 2) / dst_w);
        if (sx >= crop->w)
            sx = crop->w - 1;
        int x = crop->x + sx, cx = x >> 1;
        dst[dx] = yuv420_to_565(src->y[(size_t)sy * (size_t)src->y_stride + (size_t)x],
                                src->u[(size_t)(sy >> 1) * (size_t)src->c_stride + (size_t)cx],
                                src->v[(size_t)(sy >> 1) * (size_t)src->c_stride + (size_t)cx]);
    }
}

/* Two destination rows that sit on the same chroma row of a 4:2:0 picture:
 * one chroma fetch serves both, which roughly halves chroma traffic for the
 * common 1:1 and down-scaled-by-two cases.  Anything else falls back to the
 * single-row path, so results are identical either way.                  */
static void convert_rows2(const cz_i420_t *src, int sy0, int sy1,
                          const cz_box_t *crop, u16 *d0, u16 *d1, int dst_w)
{
    if (crop->w != dst_w) {
        convert_row(src, sy0, crop, d0, dst_w);
        convert_row(src, sy1, crop, d1, dst_w);
        return;
    }
    /* A vector row beats the paired scalar path when it is linked in, so it
     * takes priority; the sharing below stays the portable fallback.      */
    if (cz_csc_row_fast) {
        const u8 *u = src->u + (size_t)(sy0 >> 1) * (size_t)src->c_stride + (size_t)(crop->x >> 1);
        const u8 *v = src->v + (size_t)(sy0 >> 1) * (size_t)src->c_stride + (size_t)(crop->x >> 1);
        row_convert(src->y + (size_t)sy0 * (size_t)src->y_stride + (size_t)crop->x, u, v, 1, d0, dst_w);
        row_convert(src->y + (size_t)sy1 * (size_t)src->y_stride + (size_t)crop->x, u, v, 1, d1, dst_w);
        return;
    }
    const struct chroma_lut *t = chroma_lut();
    const u8 *y0 = src->y + (size_t)sy0 * (size_t)src->y_stride + (size_t)crop->x;
    const u8 *y1 = src->y + (size_t)sy1 * (size_t)src->y_stride + (size_t)crop->x;
    const u8 *u = src->u + (size_t)(sy0 >> 1) * (size_t)src->c_stride + (size_t)(crop->x >> 1);
    const u8 *v = src->v + (size_t)(sy0 >> 1) * (size_t)src->c_stride + (size_t)(crop->x >> 1);
    int x = 0;
    for (; x + 1 < dst_w; x += 2) {
        u8 cb = u[x >> 1], cr = v[x >> 1];
        int rcr = t->r_cr[cr], gcb = t->g_cb[cb], gcr = t->g_cr[cr], bcb = t->b_cb[cb];
        int a0 = 298 * ((int)y0[x] - 16) + 128, a1 = 298 * ((int)y0[x + 1] - 16) + 128;
        int b0 = 298 * ((int)y1[x] - 16) + 128, b1 = 298 * ((int)y1[x + 1] - 16) + 128;
        d0[x] = pack565((a0 + rcr) >> 8, (a0 + gcb + gcr) >> 8, (a0 + bcb) >> 8);
        d0[x + 1] = pack565((a1 + rcr) >> 8, (a1 + gcb + gcr) >> 8, (a1 + bcb) >> 8);
        d1[x] = pack565((b0 + rcr) >> 8, (b0 + gcb + gcr) >> 8, (b0 + bcb) >> 8);
        d1[x + 1] = pack565((b1 + rcr) >> 8, (b1 + gcb + gcr) >> 8, (b1 + bcb) >> 8);
    }
    if (x < dst_w) {
        u8 cb = u[x >> 1], cr = v[x >> 1];
        int a = 298 * ((int)y0[x] - 16) + 128, b = 298 * ((int)y1[x] - 16) + 128;
        int rcr = t->r_cr[cr], gcb = t->g_cb[cb], gcr = t->g_cr[cr], bcb = t->b_cb[cb];
        d0[x] = pack565((a + rcr) >> 8, (a + gcb + gcr) >> 8, (a + bcb) >> 8);
        d1[x] = pack565((b + rcr) >> 8, (b + gcb + gcr) >> 8, (b + bcb) >> 8);
    }
}

static bool dims_ok(const cz_i420_t *src)
{
    return src && src->y && src->u && src->v && src->width > 0 && src->height > 0 &&
           src->y_stride >= src->width && src->c_stride >= src->width / 2 &&
           (src->width & 1) == 0 && (src->height & 1) == 0;
}

int cz_video_i420_to_rgb565(const cz_i420_t *src, u16 *dst, int dst_w, int dst_h,
                            int dst_stride)
{
    if (!dims_ok(src) || !dst || dst_w <= 0 || dst_h <= 0 || dst_stride < dst_w)
        return -CZ_EINVAL;
    cz_box_t crop = cz_video_fill_crop(src->width, src->height, dst_w, dst_h);
    /* Vertical mapping of the crop onto the destination rows; neighbouring
     * destination rows usually read one chroma row, so pair them.         */
    int rows = 0;
    for (int dy = 0; dy < dst_h; dy++) {
        int sy = crop.y + (int)(((long long)dy * crop.h + dst_h / 2) / dst_h);
        if (sy >= src->height)
            sy = src->height - 1;
        if (dy + 1 < dst_h) {
            int sy2 = crop.y + (int)(((long long)(dy + 1) * crop.h + dst_h / 2) / dst_h);
            if (sy2 >= src->height)
                sy2 = src->height - 1;
            if ((sy >> 1) == (sy2 >> 1)) {
                convert_rows2(src, sy, sy2, &crop,
                              dst + (size_t)dy * (size_t)dst_stride,
                              dst + (size_t)(dy + 1) * (size_t)dst_stride, dst_w);
                dy++;                              /* both rows are done     */
                rows += 2;
                continue;
            }
        }
        convert_row(src, sy, &crop, dst + (size_t)dy * (size_t)dst_stride, dst_w);
        rows++;
    }
    return rows;
}

int cz_video_i420_letterbox_rgb565(const cz_i420_t *src, u16 *dst, int dst_w,
                                  int dst_h, int dst_stride, u16 bg)
{
    if (!dims_ok(src) || !dst || dst_w <= 0 || dst_h <= 0 || dst_stride < dst_w)
        return -CZ_EINVAL;
    cz_box_t box = cz_video_letterbox(src->width, src->height, dst_w, dst_h);
    /* Pad first: everything outside the picture gets the background colour. */
    for (int y = 0; y < dst_h; y++) {
        u16 *row = dst + (size_t)y * (size_t)dst_stride;
        int in_y = (y >= box.y && y < box.y + box.h);
        if (!in_y) {
            for (int x = 0; x < dst_w; x++)
                row[x] = bg;
            continue;
        }
        for (int x = 0; x < box.x; x++)
            row[x] = bg;
        for (int x = box.x + box.w; x < dst_w; x++)
            row[x] = bg;
    }
    int drawn = 0;
    for (int dy = 0; dy < box.h; dy++) {
        int sy = (int)(((long long)dy * src->height + box.h / 2) / box.h);
        if (sy >= src->height)
            sy = src->height - 1;
        if (dy + 1 < box.h) {
            int sy2 = (int)(((long long)(dy + 1) * src->height + box.h / 2) / box.h);
            if (sy2 >= src->height)
                sy2 = src->height - 1;
            if ((sy >> 1) == (sy2 >> 1)) {
                cz_box_t whole = { 0, 0, src->width, src->height };
                u16 *row = dst + (size_t)(box.y + dy) * (size_t)dst_stride + box.x;
                convert_rows2(src, sy, sy2, &whole, row,
                              row + (size_t)dst_stride, box.w);
                dy++;
                drawn += 2;
                continue;
            }
        }
        cz_box_t whole = { 0, 0, src->width, src->height };
        u16 *row = dst + (size_t)(box.y + dy) * (size_t)dst_stride + box.x;
        convert_row(src, sy, &whole, row, box.w);
        drawn++;
    }
    return drawn;
}
