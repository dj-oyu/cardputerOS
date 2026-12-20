/* services/video: the NEON row of I420 -> RGB565 (M3 perf stage 3).
 *
 * Same BT.601 limited-range fixed-point maths as csc.c: products are summed
 * first, then +128 and >>8 exactly as the portable row does, so output is
 * bit-for-bit identical to the reference.  Eight destination pixels travel
 * through int32x4 lanes; chroma deltas are duplicated pairwise because 4:2:0
 * shares one sample between two luma columns.
 *
 * AArch64 only.  csc.c keeps the reference row and uses this optional strong
 * symbol when it is linked in; tests/host/video never compiles this file, so
 * the ASan/UBSan suite stays portable.                                    */
#include <cz/types.h>
#include <arm_neon.h>
#include "csc_priv.h"

/* Three clamped channel vectors (int32 lanes) -> packed RGB565 in int32 lanes.
 * The channel fields do not overlap, so addition packs them exactly.      */
static inline int32x4_t pack_rgb565(int32x4_t acc_r, int32x4_t acc_g, int32x4_t acc_b)
{
    const int32x4_t bias = vdupq_n_s32(128);
    const int32x4_t zero = vdupq_n_s32(0), top = vdupq_n_s32(255);
    const uint32x4_t m_r = vdupq_n_u32(0xF8u), m_g = vdupq_n_u32(0xFCu);
    uint32x4_t r = vreinterpretq_u32_s32(vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(acc_r, bias), 8), zero), top));
    uint32x4_t g = vreinterpretq_u32_s32(vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(acc_g, bias), 8), zero), top));
    uint32x4_t b = vreinterpretq_u32_s32(vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(acc_b, bias), 8), zero), top));
    /* ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3), bit-exact with scalar. */
    uint32x4_t packed = vorrq_u32(vorrq_u32(vshlq_n_u32(vandq_u32(r, m_r), 8),
                                            vshlq_n_u32(vandq_u32(g, m_g), 3)),
                                  vshrq_n_u32(b, 3));
    return vreinterpretq_s32_u32(packed);
}

void cz_csc_row_fast(const u8 *y, const u8 *u, const u8 *v, int step,
                     u16 *dst, int count)
{
    /* row_convert() calls this only for a contiguous row; anything else keeps
     * the reference path.  The vector loop stops 16 pixels short of the end so
     * its eight-byte chroma load can never pass the row's last sample.     */
    if (step != 1) {
        cz_csc_row_scalar(y, u, v, step, dst, count);
        return;
    }
    const int32x4_t kY = vdupq_n_s32(298), kR = vdupq_n_s32(409);
    const int32x4_t kG1 = vdupq_n_s32(-208), kG2 = vdupq_n_s32(-100), kB = vdupq_n_s32(516);
    const int32x4_t sub16 = vdupq_n_s32(16), sub128 = vdupq_n_s32(128);

    int i = 0;
    for (; i + 16 <= count; i += 8) {
        uint16x8_t yl = vmovl_u8(vld1_u8(y + i));
        int32x4_t y0 = vsubq_s32(vmovl_s16(vreinterpret_s16_u16(vget_low_u16(yl))), sub16);
        int32x4_t y1 = vsubq_s32(vmovl_s16(vreinterpret_s16_u16(vget_high_u16(yl))), sub16);

        int32x4_t cb = vsubq_s32(
            vmovl_s16(vreinterpret_s16_u16(vget_low_u16(vmovl_u8(vld1_u8(u + (i >> 1)))) )), sub128);
        int32x4_t cr = vsubq_s32(
            vmovl_s16(vreinterpret_s16_u16(vget_low_u16(vmovl_u8(vld1_u8(v + (i >> 1)))) )), sub128);

        int32x4_t pr = vmulq_s32(cr, kR);
        int32x4_t pg = vaddq_s32(vmulq_s32(cb, kG1), vmulq_s32(cr, kG2));
        int32x4_t pb = vmulq_s32(cb, kB);

        /* Lanes 0,1 feed pixels i..i+3 as [c0,c0,c1,c1], lanes 2,3 feed
         * pixels i+4..i+7 as [c2,c2,c3,c3] (pairwise 4:2:0 duplication).   */
        int32x4_t ly0 = vmulq_s32(y0, kY), ly1 = vmulq_s32(y1, kY);
        int32x4_t p0 = pack_rgb565(vaddq_s32(ly0, vzip1q_s32(pr, pr)),
                                   vaddq_s32(ly0, vzip1q_s32(pg, pg)),
                                   vaddq_s32(ly0, vzip1q_s32(pb, pb)));
        int32x4_t p1 = pack_rgb565(vaddq_s32(ly1, vzip2q_s32(pr, pr)),
                                   vaddq_s32(ly1, vzip2q_s32(pg, pg)),
                                   vaddq_s32(ly1, vzip2q_s32(pb, pb)));
        uint16x8_t out = vcombine_u16(vmovn_u32(vreinterpretq_u32_s32(p0)),
                                      vmovn_u32(vreinterpretq_u32_s32(p1)));
        vst1q_u16(dst + i, out);
    }
    if (i < count)
        cz_csc_row_scalar(y + i, u + (i >> 1), v + (i >> 1), 1, dst + i, count - i);
}
