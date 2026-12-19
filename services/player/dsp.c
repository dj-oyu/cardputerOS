/* Player DSP helpers: 512-point FFT spectrum (16 log bands), natural sort,
 * PRNG, fast log2/sin.  Portable C, no libm (host tested). */
#include <string.h>
#include <ctype.h>
#include "dsp.h"

#define PI_F 3.14159265358979f

float czp_sinf(float x)
{
    /* reduce to [-pi, pi], then to [-pi/2, pi/2] */
    double d = x;
    const double pi = 3.14159265358979323846;
    while (d > pi) d -= 2 * pi;
    while (d < -pi) d += 2 * pi;
    if (d > pi / 2) d = pi - d;
    if (d < -pi / 2) d = -pi - d;
    double d2 = d * d, term = d, sum = d;
    for (int k = 1; k < 10; k++) {
        term *= -d2 / ((2 * k) * (2 * k + 1));
        sum += term;
    }
    return (float)sum;
}

float czp_log2f(float x)
{
    union { float f; u32 i; } u = { x };
    float e = (float)((int)((u.i >> 23) & 0xFF) - 128);   /* poly below adds 1 */
    u.i = (u.i & 0x007FFFFFu) | 0x3F800000u;       /* mantissa in [1, 2) */
    float m = u.f;
    return e + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f;
}

void czp_spectrum_init(czp_spectrum_t *s)
{
    const int n = CZP_FFT_N;
    int bits = 0;
    while ((1 << bits) < n)
        bits++;
    for (int i = 0; i < n; i++) {
        float sh = czp_sinf(PI_F * (float)i / (float)n);
        s->win[i] = sh * sh;                          /* Hann = sin^2(pi i / N) */
        u32 r = 0;
        for (int b = 0; b < bits; b++)
            if (i & (1 << b))
                r |= 1u << (bits - 1 - b);
        s->rev[i] = (u16)r;
    }
    for (int k = 0; k < n / 2; k++) {
        float a = 2 * PI_F * (float)k / (float)n;
        s->sn[k] = czp_sinf(a);
        s->cs[k] = czp_sinf(a + PI_F / 2);
    }
    /* edges 2^(b/2) bins, strictly increasing: 1 2 3 4 5 6 8 11 16 23 32 45 64 91 128 181 256 */
    s->edge[0] = 1;
    for (int b = 1; b <= CZP_BANDS; b++) {
        float e = 1.0f;
        for (int k = 0; k < b; k++)
            e *= 1.41421356f;
        u16 v = (u16)(e + 0.5f);
        if (v <= s->edge[b - 1])
            v = (u16)(s->edge[b - 1] + 1);
        if (v > n / 2)
            v = n / 2;
        s->edge[b] = v;
    }
}

void czp_spectrum_compute(czp_spectrum_t *s, const i16 *pcm, int frames, int ch, u8 out[CZP_BANDS])
{
    const int n = CZP_FFT_N;
    int m = frames < n ? frames : n;
    float *re = s->re, *im = s->im;
    for (int i = 0; i < n; i++) {
        float v = 0;
        if (i < m)
            v = ch == 2 ? 0.5f * ((float)pcm[2 * i] + (float)pcm[2 * i + 1]) : (float)pcm[i * ch];
        re[s->rev[i]] = v * s->win[i];
        im[s->rev[i]] = 0;
    }
    for (int size = 2; size <= n; size <<= 1) {
        int half = size >> 1, step = n / size;
        for (int i = 0; i < n; i += size) {
            for (int j = 0; j < half; j++) {
                float wr = s->cs[j * step], wi = -s->sn[j * step];
                int a = i + j, b = a + half;
                float tr = re[b] * wr - im[b] * wi;
                float ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
    /* 0 dB = full-scale sine (|X| = 32768 * N / 4 through the Hann window) */
    const float ref = 32768.0f * (float)n / 4.0f;
    const float inv_ref2 = 1.0f / (ref * ref);
    for (int b = 0; b < CZP_BANDS; b++) {
        float p = 0;
        for (int k = s->edge[b]; k < s->edge[b + 1]; k++)
            p += re[k] * re[k] + im[k] * im[k];
        p *= inv_ref2;
        float db = p > 1e-12f ? 3.0103f * czp_log2f(p) : -120.0f;
        db += 0.8f * (float)b;                       /* tilt: highs carry less energy */
        float v = (db + 50.0f) * (255.0f / 50.0f);
        out[b] = (u8)(v <= 0 ? 0 : v >= 255 ? 255 : v);
    }
}

int czp_natcmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0' && isdigit((unsigned char)a[1])) a++;
            while (*b == '0' && isdigit((unsigned char)b[1])) b++;
            const char *ea = a, *eb = b;
            while (isdigit((unsigned char)*ea)) ea++;
            while (isdigit((unsigned char)*eb)) eb++;
            if (ea - a != eb - b)
                return (int)(ea - a) - (int)(eb - b);
            int c = strncmp(a, b, (size_t)(ea - a));
            if (c)
                return c;
            a = ea;
            b = eb;
            continue;
        }
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb)
            return ca - cb;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

u32 czp_rand(u32 *st)
{
    u32 x = *st ? *st : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}
