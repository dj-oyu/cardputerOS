/* Opaque WebGL canvas transfer. The V3D surface is CPU-readable, so
 * read sequential vectors and write straight to the page's RGBA array. */
#pragma once
#include <cz/types.h>
#ifdef __ARM_NEON
#include <arm_neon.h>

static inline void web_gl_expand8(u32 *out, uint16x8_t p)
{
    /* Align each channel at bit 7, then replicate its high bits into
     * the low ones. SRI replaces the unrelated bits in each byte. */
    uint8x8_t r = vshrn_n_u16(p, 8);
    uint8x8_t g = vshrn_n_u16(p, 3);
    uint8x8_t b = vshl_n_u8(vmovn_u16(p), 3);
    uint8x8x4_t rgba;
    rgba.val[0] = vsri_n_u8(r, r, 5);
    rgba.val[1] = vsri_n_u8(g, g, 6);
    rgba.val[2] = vsri_n_u8(b, b, 5);
    rgba.val[3] = vdup_n_u8(255);
    vst4_u8((u8 *)out, rgba);
}
#endif

static inline void web_gl_expand565(u32 *out, const u16 *src, int n)
{
#ifdef __ARM_NEON
    for (; n >= 32; n -= 32, src += 32, out += 32) {
        uint16x8x4_t v = vld1q_u16_x4(src);
        /* Constant lanes keep GCC from spilling the four input vectors. */
        web_gl_expand8(out,      v.val[0]);
        web_gl_expand8(out + 8,  v.val[1]);
        web_gl_expand8(out + 16, v.val[2]);
        web_gl_expand8(out + 24, v.val[3]);
    }
    for (; n >= 8; n -= 8, src += 8, out += 8)
        web_gl_expand8(out, vld1q_u16(src));
#endif
    for (int i = 0; i < n; ++i) {
        u32 p = src[i], r = p >> 11, g = p >> 5 & 63, b = p & 31;
        out[i] = 0xff000000u | (b << 3 | b >> 2) << 16 |
                 (g << 2 | g >> 4) << 8 | (r << 3 | r >> 2);
    }
}

/* The canvas rounds page_w up to a multiple of eight (both <= 512).
 * In the padded case the 16.16 source index is always >= x, so fit()
 * can run in place. Only the final vector needs separate storage. */
static void web_gl_present565(u32 *out, const u16 *src, int width, int page_w, int h)
{
    if (width == page_w) {
        web_gl_expand565(out, src, width * h);
        return;
    }
    const u32 step = ((u32)width << 16) / (u32)page_w;
    const u32 mask = 0xff00ff, split = (u32)width - 8;
    for (int y = 0; y < h; ++y, src += width, out += page_w) {
        u32 tail[9];
        web_gl_expand565(out, src, split);
        web_gl_expand565(tail, src + split, 8);
        tail[8] = tail[7];
        u32 at = (step - 0x10000) / 2;
        for (int x = 0; x < page_w; ++x, at += step) {
            u32 i = at >> 16, k = at >> 8 & 255;
            u32 a = i < split ? out[i] : tail[i - split];
            u32 b = i+1 < split ? out[i+1] : tail[i+1 - split];
            out[x] = (((a & mask) * (256-k) + (b & mask) * k) >> 8 & mask) |
                     (((a >> 8 & mask) * (256-k) + (b >> 8 & mask) * k) & ~mask);
        }
    }
}
