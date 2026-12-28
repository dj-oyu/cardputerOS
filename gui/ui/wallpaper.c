/* The HDMI desktop's wallpaper (owner: gui/ui), computed once per desktop
 * size and theme into a buffer that composition copies from (wm.c).
 *
 * Painted in linear light (gamma 2) from the theme's accent and a second
 * hue next to it, turned 50 degrees towards violet:
 *   - a vertical gradient: accent-tinted night blue at the top, the second
 *     hue faintly in the middle, near black at the bottom;
 *   - a wide soft glow of the accent from the top right corner and a
 *     smaller one of the second hue at the bottom left;
 *   - a ribbon of light across the upper half (an aurora: a sharp lower
 *     edge, a long fade upwards), going from the second hue to the accent;
 *   - a gentle vignette.
 * RGB565 has 32 (red, blue) and 64 (green) levels: a smooth gradient over a
 * thousand rows would show bands.  Each pixel is dithered with interleaved
 * gradient noise (Jimenez 2014) before it is cut to 5/6/5 bits, so the steps
 * turn into a fine grain the eye averages out.
 *
 * The picture is smooth (the thinnest strand is about 13 pixels wide), so it
 * is computed at half the resolution in each direction and interpolated:
 * a quarter of the work.  The dithering is done per pixel.
 *
 * Portable (host-tested: tests/host/gui).  One allocation (column and lookup
 * tables, a two-row cache); the caller renders in bands and yields in
 * between. */
#include "wallpaper.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI2 6.2831853f
#define COLS 10                 /* floats per column */
#define LN   4096               /* intervals in each table */
#define RLO  (-1.0f)            /* the ribbon tables span -1 .. 1 */
#define RSC  (LN / 2.0f)

typedef struct { float r, g, b; } rgb_t;

static rgb_t from565(cz_color_t c)
{
    return (rgb_t){ (float)((c >> 11) & 31) / 31.0f, (float)((c >> 5) & 63) / 63.0f, (float)(c & 31) / 31.0f };
}

static rgb_t lin(rgb_t c) { return (rgb_t){ c.r * c.r, c.g * c.g, c.b * c.b }; }
static rgb_t mixc(rgb_t a, rgb_t b, float t)
{
    return (rgb_t){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t };
}
static rgb_t scale(rgb_t a, float k) { return (rgb_t){ a.r * k, a.g * k, a.b * k }; }
static float smooth(float t)
{
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3 - 2 * t);
}

/* the hue next to the accent: 50 degrees towards violet (270) */
static rgb_t second_hue(rgb_t c)
{
    float mx = fmaxf(c.r, fmaxf(c.g, c.b)), mn = fminf(c.r, fminf(c.g, c.b)), d = mx - mn;
    if (d < 1e-4f)
        return c;                                   /* grey: no hue to turn */
    float h;
    if (mx == c.r)
        h = (c.g - c.b) / d;
    else if (mx == c.g)
        h = 2 + (c.b - c.r) / d;
    else
        h = 4 + (c.r - c.g) / d;
    h *= 60;
    if (h < 0)
        h += 360;
    float to = 270 - h;                             /* shortest way to violet */
    if (to > 180)
        to -= 360;
    if (to < -180)
        to += 360;
    float step = fabsf(to) < 20 ? (to >= 0 ? -50.0f : 50.0f) : (to > 0 ? 50.0f : -50.0f);
    h = fmodf(h + step + 360, 360);
    float s = d / mx, v = mx;
    float hh = h / 60, f = hh - floorf(hh);
    float p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    switch ((int)hh % 6) {
    case 0: return (rgb_t){ v, t, p };
    case 1: return (rgb_t){ q, v, p };
    case 2: return (rgb_t){ p, v, t };
    case 3: return (rgb_t){ p, q, v };
    case 4: return (rgb_t){ t, p, v };
    default: return (rgb_t){ v, p, q };
    }
}

/* the ribbons across a column, by the distance from their centre line:
 * a soft band (wider above) with a thin bright core and a fainter band
 * below it; and the second strand, thin with a little glow */
static float ribbon1(float dr)
{
    float q = dr * (dr < 0 ? 1 / 0.085f : 1 / 0.045f), qc = dr * (1 / 0.0065f), q2 = (dr - 0.085f) * (1 / 0.05f);
    float p = 1 / (1 + q * q), pc = 1 / (1 + qc * qc), p2 = 1 / (1 + q2 * q2);
    return p * p * 0.15f + pc * 0.20f + p2 * p2 * 0.05f;
}

static float ribbon2(float ds)
{
    float q = ds * (1 / 0.005f), qg = ds * (1 / 0.03f);
    float p = 1 / (1 + q * q), pg = 1 / (1 + qg * qg);
    return p * 0.11f + pg * pg * 0.045f;
}

/* table lookup with linear interpolation: t has LN + 1 samples of [lo, lo + LN / sc] */
static inline float lut(const float *t, float x, float lo, float sc)
{
    float i = (x - lo) * sc;
    if (i <= 0)
        return t[0];
    if (i >= LN)
        return t[LN];
    int k = (int)i;
    return t[k] + (t[k + 1] - t[k]) * (i - (float)k);
}

int ui_wallpaper_init(ui_wallpaper_t *wp, int w, int h, cz_color_t accent, cz_color_t bg)
{
    memset(wp, 0, sizeof(*wp));
    if (w <= 0 || h <= 0)
        return -1;
    /* samples every second pixel, at the even pixel edges: x = 2 i */
    int lw = w / 2 + 2;
    wp->col = malloc(((size_t)lw * COLS + 3 * (LN + 1) + (size_t)lw * 3 * 3) * sizeof(float));
    if (!wp->col)
        return -1;
    wp->rib1 = wp->col + (size_t)lw * COLS;
    wp->rib2 = wp->rib1 + LN + 1;
    wp->gamma = wp->rib2 + LN + 1;
    wp->rows = wp->gamma + LN + 1;
    wp->row_j[0] = wp->row_j[1] = -1;
    wp->w = w;
    wp->h = h;
    wp->lw = lw;
    wp->accent = accent;
    wp->bg = bg;
    rgb_t a = from565(accent), b = from565(bg), s = second_hue(a);
    /* the sky is night blue whatever the accent (a dim wash of a warm accent
     * reads as brown); the accent only lights it */
    rgb_t night = { 26 / 255.0f, 52 / 255.0f, 92 / 255.0f };
    rgb_t top = mixc(mixc(b, night, 0.90f), a, 0.06f), mid = mixc(mixc(b, night, 0.18f), s, 0.06f), bot = scale(b, 0.55f);
    /* bright colours are toned down to the brightness (luminance) of azure:
     * yellow would otherwise light twice as much */
    rgb_t la = lin(a), ls = lin(s);
    float ya = 0.2126f * la.r + 0.7152f * la.g + 0.0722f * la.b;
    float ys = 0.2126f * ls.r + 0.7152f * ls.g + 0.0722f * ls.b;
    la = scale(la, fminf(1.0f, 0.32f / fmaxf(ya, 0.05f)));
    ls = scale(ls, fminf(1.0f, 0.32f / fmaxf(ys, 0.05f)));
    float *f = wp->k;
    /* 0..8: the three stops of the gradient; 9..11 the accent, 12..14 the second hue */
    rgb_t st[5] = { lin(top), lin(mid), lin(bot), la, ls };
    for (int i = 0; i < 5; i++) {
        f[i * 3] = st[i].r;
        f[i * 3 + 1] = st[i].g;
        f[i * 3 + 2] = st[i].b;
    }
    for (int i = 0; i <= LN; i++) {
        float d = RLO + (float)i / RSC;
        wp->rib1[i] = ribbon1(d);
        wp->rib2[i] = ribbon2(d);
        wp->gamma[i] = sqrtf((float)i / LN);
    }
    /* per sample column (COLS floats): the ribbon's centre and strength, the
     * vignette's horizontal part, the second strand's centre and strength, the
     * glows' horizontal distances, the ribbons' colour (the second hue on the
     * left, the accent on the right) */
    for (int i = 0; i < lw; i++) {
        float u = 2.0f * i / w;
        float amp = 0.55f + 0.45f * sinf(PI2 * (1.15f * u + 0.05f));
        amp *= smooth(u / 0.18f) * (0.6f + 0.4f * smooth((1 - u) / 0.25f));
        float du = u - 0.5f, du1 = (u - 0.86f) / 0.66f, du2 = (u - 0.04f) / 0.40f;
        rgb_t rc = mixc(ls, la, smooth(u * 1.1f - 0.05f));
        float *c = wp->col + i * COLS;
        c[0] = 0.38f + 0.065f * sinf(PI2 * (0.85f * u + 0.15f)) + 0.025f * sinf(PI2 * (2.2f * u + 0.55f));
        c[1] = amp;
        c[2] = 1 - 0.70f * du * du;
        c[3] = 0.46f + 0.05f * sinf(PI2 * (0.62f * u + 0.62f)) + 0.03f * sinf(PI2 * (1.7f * u + 0.1f));
        c[4] = (0.5f + 0.5f * sinf(PI2 * (0.9f * u + 0.55f))) * smooth(u / 0.3f) * smooth((1 - u) / 0.2f);
        c[5] = du1 * du1;
        c[6] = du2 * du2;
        c[7] = rc.r;
        c[8] = rc.g;
        c[9] = rc.b;
    }
    return 0;
}

void ui_wallpaper_free(ui_wallpaper_t *wp)
{
    free(wp->col);
    wp->col = wp->rib1 = wp->rib2 = wp->gamma = wp->rows = NULL;
}

/* Sample row j (at y = 2 j): r, g, b per sample, in gamma space and in
 * units of the 5/6/5 steps.  No divisions or square roots per sample (the
 * A53's are slow and not pipelined): the ribbons and the gamma come from
 * tables. */
static void sample_row(const ui_wallpaper_t *wp, int j, float *out)
{
    const float *k = wp->k;
    const rgb_t top = { k[0], k[1], k[2] }, mid = { k[3], k[4], k[5] }, bot = { k[6], k[7], k[8] };
    const rgb_t la = { k[9] * 0.13f, k[10] * 0.13f, k[11] * 0.13f }, ls = { k[12] * 0.06f, k[13] * 0.06f, k[14] * 0.06f };
    float v = 2.0f * j / wp->h;
    rgb_t base = v < 0.55f ? mixc(top, mid, smooth(v / 0.55f)) : mixc(mid, bot, smooth((v - 0.55f) / 0.45f));
    float dv1 = (v + 0.10f) / 0.85f, dv2 = (v - 0.92f) / 0.62f, dvv = v - 0.42f;
    float e1 = dv1 * dv1, e2 = dv2 * dv2, vy = 0.45f * dvv * dvv;
    const float *c = wp->col;
    for (int i = 0; i < wp->lw; i++, c += COLS, out += 3) {
        /* glows: (1 - d^2)^3 inside an ellipse */
        float d1 = c[5] + e1, g1 = d1 < 1 ? (1 - d1) * (1 - d1) * (1 - d1) : 0;
        float d2 = c[6] + e2, g2 = d2 < 1 ? (1 - d2) * (1 - d2) * (1 - d2) : 0;
        float ra = lut(wp->rib1, v - c[0], RLO, RSC) * c[1] + lut(wp->rib2, v - c[3], RLO, RSC) * c[4];
        float vig = c[2] - vy;
        float r = (base.r + la.r * g1 + ls.r * g2 + c[7] * ra) * vig;
        float g = (base.g + la.g * g1 + ls.g * g2 + c[8] * ra) * vig;
        float b = (base.b + la.b * g1 + ls.b * g2 + c[9] * ra) * vig;
        out[0] = lut(wp->gamma, r, 0, LN) * 31.0f;
        out[1] = lut(wp->gamma, g, 0, LN) * 63.0f;
        out[2] = lut(wp->gamma, b, 0, LN) * 31.0f;
    }
}

/* sample row j from the two-row cache (any band order gives the same picture) */
static const float *row(ui_wallpaper_t *wp, int j, int keep)
{
    for (int s = 0; s < 2; s++)
        if (wp->row_j[s] == j)
            return wp->rows + (size_t)s * wp->lw * 3;
    int s = wp->row_j[0] == keep ? 1 : 0;
    sample_row(wp, j, wp->rows + (size_t)s * wp->lw * 3);
    wp->row_j[s] = j;
    return wp->rows + (size_t)s * wp->lw * 3;
}

/* Every pixel is the bilinear mix of the four samples around it (weights
 * 1/4 and 3/4: pixel x lies at 2 i + 1/4 or + 3/4 in sample units),
 * dithered with interleaved gradient noise and cut to 5/6/5 bits. */
void ui_wallpaper_rows(ui_wallpaper_t *wp, u16 *px, int stride, int y0, int y1)
{
    int w = wp->w, lw = wp->lw;
    float *mix = wp->rows + (size_t)2 * lw * 3;
    for (int y = y0; y < y1 && y < wp->h; y++) {
        int j = y >> 1;
        float fy = (y & 1) ? 0.75f : 0.25f;
        const float *a = row(wp, j, j + 1), *b = row(wp, j + 1, j);
        for (int i = 0; i < lw * 3; i++)
            mix[i] = a[i] + (b[i] - a[i]) * fy;
        float n0 = 0.00583715f * y;
        u16 *o = px + (size_t)(y - y0) * stride;
        for (int x = 0; x < w; x++) {
            const float *p = mix + (x >> 1) * 3;
            float fx = (x & 1) ? 0.75f : 0.25f;
            float n = 0.06711056f * x + n0;
            n -= floorf(n);
            n *= 52.9829189f;               /* fract(52.98 * fract(0.067 x + 0.0058 y)) */
            n -= floorf(n);
            int ri = (int)(p[0] + (p[3] - p[0]) * fx + n);
            int gi = (int)(p[1] + (p[4] - p[1]) * fx + n);
            int bi = (int)(p[2] + (p[5] - p[2]) * fx + n);
            ri = ri > 31 ? 31 : ri;
            gi = gi > 63 ? 63 : gi;
            bi = bi > 31 ? 31 : bi;
            o[x] = (u16)(ri << 11 | gi << 5 | bi);
        }
    }
}
