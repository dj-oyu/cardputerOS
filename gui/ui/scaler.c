/* Shrinking the HDMI desktop for fractional scales (owner: gui/ui).
 *
 * At a fractional scale f (1.25, 1.5, ...) the window manager draws the
 * desktop at the next integer scale K (2 for 1.5) into a buffer K / f times
 * the monitor's size, and this shrinks every damaged rectangle into the
 * scan-out buffer.  Each output pixel is the area average of the source
 * pixels under it: with K / f below 2 that is at most 3 x 3 of them.  Text
 * drawn at K and shrunk keeps its shape (as macOS does for its scaled
 * modes); an upscale of a 1x desktop would blur it.
 *
 * The average is kept with 16 fraction bits and dithered back to RGB565 with
 * interleaved gradient noise (Jimenez 2014) in integer arithmetic, so the
 * wallpaper's gradients stay free of bands and a flat colour stays exact.
 *
 * 1.5 on a 1080p (or 4K) monitor shrinks 4 source pixels to 3 along both
 * axes, always with the same weights: 3/4 + 1/4, 1/2 + 1/2, 1/4 + 3/4.
 * That case has a fast path (NEON on AArch64: about seven times faster than
 * the generic loop on the device), which gives the same pixels bit for bit:
 * the weights are whole quarters, so the sums are whole sixteenths and the
 * dither needs only the top 4 bits of the noise.  It is separable: each
 * source row is shrunk along x once (kept for the next output row), then
 * two such rows are blended along y.
 *
 * Portable (host-tested: tests/host/gui, which compares both paths). */
#include "scaler.h"
#include <string.h>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define SC_NEON 1
#endif

int ui_scaler_taps(ui_taps_t *t, int out_n, int in_n)
{
    if (out_n <= 0 || in_n < out_n || in_n >= 2 * out_n || in_n > 65535)
        return -1;
    /* positions in units of 1/out_n source pixel: output o covers
     * [o in_n, (o + 1) in_n), source i covers [i out_n, (i + 1) out_n) */
    for (int o = 0; o < out_n; o++) {
        u32 a = (u32)o * (u32)in_n, b = a + (u32)in_n;
        u32 s0 = a / (u32)out_n, s1 = (b - 1) / (u32)out_n;
        ui_taps_t *p = &t[o];
        p->s0 = (u16)s0;
        p->n = (u16)(s1 - s0 + 1);
        int sum = 0, big = 0;
        for (u32 i = s0, k = 0; i <= s1; i++, k++) {
            u32 lo = i * (u32)out_n, hi = lo + (u32)out_n;
            u32 c = (hi < b ? hi : b) - (lo > a ? lo : a);
            p->w[k] = (u16)((c * 256u + (u32)in_n / 2) / (u32)in_n);
            sum += p->w[k];
            if (p->w[k] > p->w[big])
                big = (int)k;
        }
        p->w[big] = (u16)(p->w[big] + 256 - sum);     /* exactly 256: flat colours stay */
        for (int k = p->n; k < 3; k++)
            p->w[k] = 0;
    }
    return 0;
}

void ui_scaler_span(int in_n, int out_n, int s0, int s1, int *o0, int *o1)
{
    long a = (long)s0 * out_n / in_n, b = ((long)s1 * out_n + in_n - 1) / in_n;
    *o0 = (int)(a < 0 ? 0 : a > out_n ? out_n : a);
    *o1 = (int)(b < *o0 ? *o0 : b > out_n ? out_n : b);
}

/* fract(0.06711056 x + 0.00583715 y) as a 32-bit fraction; then
 * fract(52.9829189 * that) as 16 bits */
#define IGN_X 0x112E285Cu
#define IGN_Y 0x017E8B20u
#define IGN_M 3472289u

void ui_scaler_rect_ref(const u16 *src, int sstride, u16 *dst, int dstride, const ui_taps_t *tx,
                        const ui_taps_t *ty, int x0, int y0, int x1, int y1)
{
    for (int oy = y0; oy < y1; oy++) {
        const ui_taps_t *vy = &ty[oy];
        const u16 *srow = src + (size_t)vy->s0 * sstride;
        u16 *o = dst + (size_t)oy * dstride;
        u32 f = (u32)x0 * IGN_X + (u32)oy * IGN_Y;
        for (int ox = x0; ox < x1; ox++, f += IGN_X) {
            const ui_taps_t *vx = &tx[ox];
            u32 r = 0, g = 0, b = 0;
            const u16 *s = srow + vx->s0;
            for (int j = 0; j < vy->n; j++, s += sstride) {
                for (int i = 0; i < vx->n; i++) {
                    u32 w = (u32)vy->w[j] * vx->w[i];
                    u32 p = s[i];
                    r += (p >> 11) * w;
                    g += ((p >> 5) & 63) * w;
                    b += (p & 31) * w;
                }
            }
            u32 n = (u32)(((u64)f * IGN_M) >> 32) & 0xFFFFu;
            o[ox] = (u16)(((r + n) >> 16) << 11 | ((g + n) >> 16) << 5 | ((b + n) >> 16));
        }
    }
}

/* ---- the 4:3 path ----------------------------------------------------------- */
#define Q_COLS 4096                     /* output columns it handles (4K) */
#define Q_GROUPS (Q_COLS / 3)

/* t[a..b) is the 4:3 pattern: output o reads source o / 3 * 4 + o % 3 and the
 * next one with 192/64, 128/128, 64/192 */
static bool is43(const ui_taps_t *t, int a, int b)
{
    static const u16 w0[3] = { 192, 128, 64 };
    for (int o = a; o < b; o++) {
        int k = o % 3;
        if (t[o].n != 2 || t[o].s0 != o / 3 * 4 + k || t[o].w[0] != w0[k] || t[o].w[1] != 256 - w0[k])
            return false;
    }
    return true;
}

/* One source row shrunk along x, per channel, in units of 1/4 of a source
 * pixel: 3 c0 + c1, 2 (c1 + c2), c2 + 3 c3 for each group of 4 pixels.
 * Groups g0 .. g1 - 1 go to h[0 ..). */
static void h43(const u16 *row, int g0, int g1, u16 *hr, u16 *hg, u16 *hb)
{
    int g = g0;
    u16 *r = hr, *gr = hg, *b = hb;
#ifdef SC_NEON
    const uint16x8_t m63 = vdupq_n_u16(63), m31 = vdupq_n_u16(31);
    for (; g + 8 <= g1; g += 8, r += 24, gr += 24, b += 24) {
        uint16x8x4_t s = vld4q_u16(row + 4 * g);
        uint16x8_t cr[4], cg[4], cb[4];
        for (int k = 0; k < 4; k++) {
            cr[k] = vshrq_n_u16(s.val[k], 11);
            cg[k] = vandq_u16(vshrq_n_u16(s.val[k], 5), m63);
            cb[k] = vandq_u16(s.val[k], m31);
        }
        uint16x8x3_t o;
        o.val[0] = vmlaq_n_u16(cr[1], cr[0], 3);
        o.val[1] = vshlq_n_u16(vaddq_u16(cr[1], cr[2]), 1);
        o.val[2] = vmlaq_n_u16(cr[2], cr[3], 3);
        vst3q_u16(r, o);
        o.val[0] = vmlaq_n_u16(cg[1], cg[0], 3);
        o.val[1] = vshlq_n_u16(vaddq_u16(cg[1], cg[2]), 1);
        o.val[2] = vmlaq_n_u16(cg[2], cg[3], 3);
        vst3q_u16(gr, o);
        o.val[0] = vmlaq_n_u16(cb[1], cb[0], 3);
        o.val[1] = vshlq_n_u16(vaddq_u16(cb[1], cb[2]), 1);
        o.val[2] = vmlaq_n_u16(cb[2], cb[3], 3);
        vst3q_u16(b, o);
    }
#endif
    for (; g < g1; g++, r += 3, gr += 3, b += 3) {
        const u16 *p = row + 4 * g;
        u16 c[4][3];
        for (int k = 0; k < 4; k++) {
            c[k][0] = p[k] >> 11;
            c[k][1] = (p[k] >> 5) & 63;
            c[k][2] = p[k] & 31;
        }
        u16 *dsts[3] = { r, gr, b };
        for (int ch = 0; ch < 3; ch++) {
            dsts[ch][0] = (u16)(3 * c[0][ch] + c[1][ch]);
            dsts[ch][1] = (u16)(2 * (c[1][ch] + c[2][ch]));
            dsts[ch][2] = (u16)(c[2][ch] + 3 * c[3][ch]);
        }
    }
}

/* two shrunk source rows, by row parity, for each slot */
static u16 q_rows[UI_SCALER_SLOTS][2][3][Q_GROUPS * 3];

/* The 4:3 path for output rows y0..y1, columns x0..x1, both multiples of 3
 * (whole groups; the caller checked the taps).  Calls that run at the same
 * time need different slots. */
static void rect43(int slot_nr, const u16 *src, int sstride, u16 *dst, int dstride, const ui_taps_t *ty, int x0, int y0,
                   int x1, int y1)
{
    int g0 = x0 / 3, g1 = x1 / 3, n = x1 - x0;
    int q_tag[2] = { -1, -1 };
    u16(*q_h)[3][Q_GROUPS * 3] = q_rows[slot_nr];
    for (int oy = y0; oy < y1; oy++) {
        const ui_taps_t *vy = &ty[oy];
        int s0 = vy->s0;
        for (int j = 0; j < 2; j++) {
            int sy = s0 + j, slot = sy & 1;
            if (q_tag[slot] != sy) {
                h43(src + (size_t)sy * sstride, g0, g1, q_h[slot][0], q_h[slot][1], q_h[slot][2]);
                q_tag[slot] = sy;
            }
        }
        u16(*a)[Q_GROUPS * 3] = q_h[s0 & 1], (*b)[Q_GROUPS * 3] = q_h[(s0 + 1) & 1];
        u16 wa = (u16)(vy->w[0] / 64), wb = (u16)(vy->w[1] / 64);   /* quarters */
        u16 *o = dst + (size_t)oy * dstride + x0;
        u32 f = (u32)x0 * IGN_X + (u32)oy * IGN_Y;
        int i = 0;
#ifdef SC_NEON
        const uint32x4_t step = vdupq_n_u32(4u * IGN_X);
        uint32x4_t fl = { f, f + IGN_X, f + 2 * IGN_X, f + 3 * IGN_X };
        const uint32x2_t m = vdup_n_u32(IGN_M);
        const uint16x8_t m15 = vdupq_n_u16(15);
        for (; i + 8 <= n; i += 8) {
            uint32x4_t fh = vaddq_u32(fl, step);
            /* the top 4 bits of the 16-bit noise, (f * IGN_M) >> 32 & 0xFFFF */
            uint32x4_t nl = vcombine_u32(vshrn_n_u64(vmull_u32(vget_low_u32(fl), m), 32),
                                         vshrn_n_u64(vmull_u32(vget_high_u32(fl), m), 32));
            uint32x4_t nh = vcombine_u32(vshrn_n_u64(vmull_u32(vget_low_u32(fh), m), 32),
                                         vshrn_n_u64(vmull_u32(vget_high_u32(fh), m), 32));
            uint16x8_t nz = vandq_u16(vcombine_u16(vshrn_n_u32(nl, 12), vshrn_n_u32(nh, 12)), m15);
            uint16x8_t c[3];
            for (int ch = 0; ch < 3; ch++) {
                uint16x8_t v = vmulq_n_u16(vld1q_u16(a[ch] + i), wa);
                v = vmlaq_n_u16(v, vld1q_u16(b[ch] + i), wb);
                c[ch] = vshrq_n_u16(vaddq_u16(v, nz), 4);
            }
            vst1q_u16(o + i, vorrq_u16(vorrq_u16(vshlq_n_u16(c[0], 11), vshlq_n_u16(c[1], 5)), c[2]));
            fl = vaddq_u32(fh, step);
        }
        f += (u32)i * IGN_X;
#endif
        for (; i < n; i++, f += IGN_X) {
            u32 nz = (((u32)(((u64)f * IGN_M) >> 32)) & 0xFFFFu) >> 12;
            u32 r = (wa * a[0][i] + wb * b[0][i] + nz) >> 4;
            u32 g = (wa * a[1][i] + wb * b[1][i] + nz) >> 4;
            u32 bl = (wa * a[2][i] + wb * b[2][i] + nz) >> 4;
            o[i] = (u16)(r << 11 | g << 5 | bl);
        }
    }
}

void ui_scaler_rect_slot(int slot, const u16 *src, int sstride, u16 *dst, int dstride, const ui_taps_t *tx,
                         const ui_taps_t *ty, int x0, int y0, int x1, int y1)
{
    if (x1 <= x0 || y1 <= y0)
        return;
    /* whole groups of 3 output columns take the 4:3 path, a column or two
     * at either end the generic one */
    int xa = (x0 + 2) / 3 * 3, xb = x1 / 3 * 3;
    if (xb - xa >= 24 && xb - xa <= Q_COLS && is43(tx, xa, xb) && is43(ty, y0, y1)) {
        rect43(slot, src, sstride, dst, dstride, ty, xa, y0, xb, y1);
        if (x0 < xa)
            ui_scaler_rect_ref(src, sstride, dst, dstride, tx, ty, x0, y0, xa, y1);
        if (xb < x1)
            ui_scaler_rect_ref(src, sstride, dst, dstride, tx, ty, xb, y0, x1, y1);
        return;
    }
    ui_scaler_rect_ref(src, sstride, dst, dstride, tx, ty, x0, y0, x1, y1);
}

void ui_scaler_rect(const u16 *src, int sstride, u16 *dst, int dstride, const ui_taps_t *tx,
                    const ui_taps_t *ty, int x0, int y0, int x1, int y1)
{
    ui_scaler_rect_slot(0, src, sstride, dst, dstride, tx, ty, x0, y0, x1, y1);
}
