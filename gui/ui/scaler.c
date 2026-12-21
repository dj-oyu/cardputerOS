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
 * Portable (host-tested: tests/host/gui). */
#include "scaler.h"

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

void ui_scaler_rect(const u16 *src, int sstride, u16 *dst, int dstride, const ui_taps_t *tx,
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
