/* Linked FBOs already have a top-down RGB565 DMA plane. Preserve all
 * four channels in the bottom-up texture and, for RGBA, split off the
 * alpha and low RGB bits needed by top-down readback and blending. */
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

static void native_store_rgba(gl_image_t *im, const u8 *src)
{
    const int w = im->w, h = im->h;
    for (int y = 0; y < h; ++y, src += 4*w) {
        const int row = y*w;
        u8 *dst = im->rgba + 4*(h-1-y)*w;
        int x = 0;
#ifdef __ARM_NEON
        /* Native widths are multiples of eight. Keep the DMA writes
         * naturally aligned even if a future caller has a short row. */
        if (!((uintptr_t)(im->dma + row) & 15)) {
            for (; x + 8 <= w; x += 8) {
                uint8x8x4_t p = vld4_u8(src + 4*x);
                uint16x8_t rgb = vshll_n_u8(p.val[0], 8);
                rgb = vsriq_n_u16(rgb, vshll_n_u8(p.val[1], 8), 5);
                rgb = vsriq_n_u16(rgb, vshll_n_u8(p.val[2], 8), 11);
                vst4_u8(dst + 4*x, p);
                vst1q_u16(im->dma + row + x, rgb);
                if (im->alpha) {
                    uint8x8_t low = vsli_n_u8(p.val[2], p.val[1], 3);
                    low = vsli_n_u8(low, p.val[0], 5);
                    vst1_u8(im->alpha + row + x, p.val[3]);
                    vst1_u8(im->low + row + x, low);
                }
            }
        }
#endif
        for (; x < w; ++x) {
            const u8 *p = src + 4*x;
            memcpy(dst + 4*x, p, 4);
            im->dma[row+x] = tex_pack565(p);
            if (im->alpha) {
                im->alpha[row+x] = p[3];
                im->low[row+x] = tex_pack_low(p);
            }
        }
    }
}
