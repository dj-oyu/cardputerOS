/* Portable audio DSP helpers: resampler, channel conversion, volume, mixing,
 * tone generator.  Builds for the kernel and for the host unit tests
 * (tests/host/audio), so it only uses cz/types.h, string.h and an allocator.
 * No libm: the few transcendental values needed (sinc table, sine table) are
 * computed with local series expansions at init time. */
#include <cz/audio_util.h>
#include <string.h>

#ifdef __CARDPUTER_OS__
#include <cz/mem.h>
#define AU_MALLOC(n) cz_malloc(n)
#define AU_FREE(p)   cz_free(p)
#else
#include <stdlib.h>
#define AU_MALLOC(n) malloc(n)
#define AU_FREE(p)   free(p)
#endif

#if defined(__ARM_NEON) && defined(__aarch64__) && !defined(CZ_AUDIO_NO_NEON)
#include <arm_neon.h>
#define AU_NEON 1
#endif

#define AU_PI 3.14159265358979323846

/* ---- small math (double, init-time only) ---------------------------------- */
static double au_sin(double x)
{
    double k = x / (2.0 * AU_PI);
    long n = (long)(k + (k >= 0 ? 0.5 : -0.5));
    x -= (double)n * 2.0 * AU_PI;                 /* [-pi, pi]   */
    if (x > AU_PI / 2)
        x = AU_PI - x;
    else if (x < -AU_PI / 2)
        x = -AU_PI - x;                          /* [-pi/2, pi/2] */
    double x2 = x * x, term = x, sum = x;
    for (int i = 1; i < 12; i++) {
        term *= -x2 / (double)((2 * i) * (2 * i + 1));
        sum += term;
    }
    return sum;
}

static double au_sqrt(double v)
{
    if (v <= 0)
        return 0;
    double x = v > 1 ? v : 1;
    for (int i = 0; i < 64; i++) {
        double nx = 0.5 * (x + v / x);
        if (nx == x)
            break;
        x = nx;
    }
    return x;
}

static double au_bessel_i0(double x)
{
    double sum = 1, term = 1, q = x * x / 4;
    for (int k = 1; k < 64; k++) {
        term *= q / ((double)k * k);
        sum += term;
        if (term < sum * 1e-15)
            break;
    }
    return sum;
}

static u32 au_gcd(u32 a, u32 b)
{
    while (b) {
        u32 t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static inline i16 au_round_sat(float v)
{
    i32 i = (i32)(v + (v >= 0 ? 0.5f : -0.5f));
    return cz_audio_sat16(i);
}

/* ---- sine table ------------------------------------------------------------ */
#define SIN_BITS 10
#define SIN_SIZE (1 << SIN_BITS)
static i16 sin_tab[SIN_SIZE + 1];
static bool sin_ready;

static void sin_init(void)
{
    for (int i = 0; i <= SIN_SIZE; i++) {
        double v = au_sin(2.0 * AU_PI * i / SIN_SIZE) * 32767.0;
        sin_tab[i] = (i16)(v + (v >= 0 ? 0.5 : -0.5));
    }
    sin_ready = true;
}

i32 cz_audio_sin_q15(u32 phase)
{
    if (CZ_UNLIKELY(!sin_ready))
        sin_init();
    u32 idx = phase >> (32 - SIN_BITS);
    i32 frac = (i32)((phase >> (16 - SIN_BITS)) & 0xFFFF);
    i32 a = sin_tab[idx], b = sin_tab[idx + 1];
    return a + (((b - a) * frac) >> 16);
}

/* ---- tone generator -------------------------------------------------------- */
void cz_tone_init(cz_tone_t *t, u32 freq, u32 rate, u32 len_frames, int amp, u32 fade_frames)
{
    memset(t, 0, sizeof(*t));
    if (!rate)
        rate = 48000;
    t->rate = rate;
    t->step = (u32)(((u64)freq << 32) / rate);
    t->amp = CZ_CLAMP(amp, 0, 32767);
    t->len = len_frames;
    t->fade = fade_frames;
    if (len_frames && fade_frames * 2 > len_frames)
        t->fade = len_frames / 2;
}

size_t cz_tone_render(cz_tone_t *t, i16 *out, size_t frames, int channels, bool mix)
{
    size_t n = frames;
    if (t->len) {
        u32 left = t->len > t->pos ? t->len - t->pos : 0;
        if (n > left)
            n = left;
    }
    for (size_t i = 0; i < n; i++) {
        i32 g = t->amp;
        u32 p = t->pos;
        if (t->fade) {
            if (p < t->fade)
                g = (i32)((i64)g * p / t->fade);
            else if (t->len && t->len - p <= t->fade)
                g = (i32)((i64)g * (t->len - p - 1) / t->fade);
        }
        i32 s = (cz_audio_sin_q15(t->phase) * g) >> 15;
        t->phase += t->step;
        t->pos++;
        i16 *o = out + i * (size_t)channels;
        for (int c = 0; c < channels; c++)
            o[c] = mix ? cz_audio_sat16(o[c] + s) : (i16)s;
    }
    return n;
}

/* ---- channels ---------------------------------------------------------------- */
void cz_audio_mono_to_stereo(const i16 *in, i16 *out, size_t frames)
{
    for (size_t i = frames; i-- > 0;) {
        i16 s = in[i];
        out[2 * i] = s;
        out[2 * i + 1] = s;
    }
}

void cz_audio_stereo_to_mono(const i16 *in, i16 *out, size_t frames)
{
    for (size_t i = 0; i < frames; i++)
        out[i] = (i16)(((i32)in[2 * i] + in[2 * i + 1]) >> 1);
}

void cz_audio_downmix_stereo(i16 *buf, size_t frames)
{
    for (size_t i = 0; i < frames; i++) {
        i16 m = (i16)(((i32)buf[2 * i] + buf[2 * i + 1]) >> 1);
        buf[2 * i] = m;
        buf[2 * i + 1] = m;
    }
}

/* ---- volume / mixing ----------------------------------------------------------- */
/* round(65536 * 10^((p-100)/40)): 0.5 dB per percent, 1% = -49.5 dB */
static const u32 vol_q16[101] = {
    0, 220, 233, 246, 261, 276, 293, 310, 328, 348,
    369, 390, 414, 438, 464, 491, 521, 551, 584, 619,
    655, 694, 735, 779, 825, 874, 926, 981, 1039, 1100,
    1165, 1234, 1308, 1385, 1467, 1554, 1646, 1744, 1847, 1957,
    2072, 2195, 2325, 2463, 2609, 2764, 2927, 3101, 3285, 3479,
    3685, 3904, 4135, 4380, 4640, 4915, 5206, 5514, 5841, 6187,
    6554, 6942, 7353, 7789, 8250, 8739, 9257, 9806, 10387, 11002,
    11654, 12345, 13076, 13851, 14672, 15541, 16462, 17437, 18471, 19565,
    20724, 21952, 23253, 24631, 26090, 27636, 29274, 31008, 32846, 34792,
    36854, 39037, 41350, 43801, 46396, 49145, 52057, 55142, 58409, 61870,
    65536,
};

u32 cz_audio_volume_gain_q16(int percent)
{
    return vol_q16[CZ_CLAMP(percent, 0, 100)];
}

int cz_audio_volume_db_x2(int percent)
{
    percent = CZ_CLAMP(percent, 0, 100);
    return percent == 0 ? -1000 : percent - 100;
}

void cz_audio_scale(i16 *buf, size_t samples, u32 gain_q16)
{
    if (gain_q16 == 65536)
        return;
    for (size_t i = 0; i < samples; i++)
        buf[i] = cz_audio_sat16((i32)(((i64)buf[i] * gain_q16) >> 16));
}

void cz_audio_apply_volume(i16 *buf, size_t samples, int percent)
{
    cz_audio_scale(buf, samples, cz_audio_volume_gain_q16(percent));
}

void cz_audio_mix(i16 *dst, const i16 *src, size_t samples, u32 gain_q16)
{
    if (gain_q16 == 65536) {
        for (size_t i = 0; i < samples; i++)
            dst[i] = cz_audio_sat16((i32)dst[i] + src[i]);
    } else {
        for (size_t i = 0; i < samples; i++)
            dst[i] = cz_audio_sat16((i32)dst[i] + (i32)(((i64)src[i] * gain_q16) >> 16));
    }
}

static inline u32 ramp(u32 g, u32 target, u32 up, u32 down)
{
    if (g < target)
        return target - g > up ? g + up : target;
    return g - target > down ? g - down : target;
}

/* (gains are at most 65536: the products fit 32 bits) */
void cz_audio_scale_ramp(i16 *buf, size_t frames, u32 *gain, u32 target, u32 up, u32 down)
{
    u32 g = CZ_MIN(*gain, 65536u);
    target = CZ_MIN(target, 65536u);
    size_t i = 0;
    for (; i < frames && g != target; i++) {
        g = ramp(g, target, up, down);
        buf[2 * i] = (i16)((buf[2 * i] * (i32)g) >> 16);
        buf[2 * i + 1] = (i16)((buf[2 * i + 1] * (i32)g) >> 16);
    }
    if (g != 65536)
        for (i *= 2; i < 2 * frames; i++)
            buf[i] = (i16)((buf[i] * (i32)g) >> 16);
    *gain = g;
}

void cz_audio_mix_ramp(i32 *acc, const i16 *src, size_t frames, u32 *gain, u32 target, u32 up, u32 down)
{
    u32 g = CZ_MIN(*gain, 65536u);
    target = CZ_MIN(target, 65536u);
    size_t i = 0;
    for (; i < frames && g != target; i++) {
        g = ramp(g, target, up, down);
        acc[2 * i] += (src[2 * i] * (i32)g) >> 16;
        acc[2 * i + 1] += (src[2 * i + 1] * (i32)g) >> 16;
    }
    if (g == 65536)
        for (i *= 2; i < 2 * frames; i++)
            acc[i] += src[i];
    else
        for (i *= 2; i < 2 * frames; i++)
            acc[i] += (src[i] * (i32)g) >> 16;
    *gain = g;
}

void cz_audio_sat_block(i16 *dst, const i32 *acc, size_t samples)
{
    for (size_t i = 0; i < samples; i++)
        dst[i] = cz_audio_sat16(acc[i]);
}

/* ---- resampler ---------------------------------------------------------------
 * Streaming polyphase interpolator.  Position = ipos (integer, in the internal
 * buffer) + acc/out_rate (exact rational fraction, rates reduced by gcd: no
 * drift).  The internal buffer starts with taps/2-1 frames before the first
 * input frame, so output frame 0 is aligned with input frame 0.
 *
 * Ends: the filter reaches over the first and the last frame.  The signal is
 * continued there by reflection about its end point (2 x[0] - x[k]), which
 * keeps value and slope, so that a stream that starts or ends in the middle of
 * a wave (one track of a gapless set) has no click there.
 *
 * Sinc: Kaiser window, one table row per phase when the reduced output rate
 * is at most RS_EXACT (all usual pairs: 44.1k <-> 48k has 160 or 147), else
 * RS_PHASES rows with linear interpolation between them.                      */
#define RS_SINC_TAPS   64      /* up/same rate; scaled by in/out when decimating */
#define RS_SINC_MAX_TAPS 160
#define RS_EXACT       640
#define RS_PHASES      512
#define RS_SINC_BETA   9.6
#define RS_BLOCK       512
#define RS_WIN         2048

struct cz_resampler {
    u32 in_orig, out_orig;
    u32 in_rate, out_rate;      /* reduced */
    int ch, quality, taps;
    bool exact;                 /* sinc: a coefficient row per phase */
    bool primed;                /* the frames before the first are set */
    u32 acc;                    /* 0 .. out_rate-1 */
    size_t ipos, buf_len, cap;  /* frames */
    u64 in_total, out_total;    /* real input frames fed / frames produced */
    float frac_scale;           /* 1/out_rate (or PHASES/out_rate for sinc) */
    float *coef;                /* sinc: rows of taps */
    i16 *buf;                   /* cap * ch */
    i16 *tail;                  /* flush: taps/2 frames after the last one */
    int  tail_len, tail_pos;    /* tail_len 0: not flushing */
};

static float rs_win[RS_WIN + 2];        /* the window's right half */

static void rs_window_init(void)
{
    if (rs_win[0] != 0)
        return;
    double i0b = au_bessel_i0(RS_SINC_BETA);
    for (int i = RS_WIN; i >= 0; i--) {
        double u = (double)i / RS_WIN;
        rs_win[i] = (float)(au_bessel_i0(RS_SINC_BETA * au_sqrt(1 - u * u)) / i0b);
    }
}

static void rs_build_sinc(cz_resampler_t *r)
{
    const int taps = r->taps, half = taps / 2;
    const int rows = r->exact ? (int)r->out_rate : RS_PHASES + 1;
    const double ratio = (double)r->out_orig / r->in_orig;
    const double w = AU_PI * (ratio < 1.0 ? ratio : 1.0);        /* cutoff, rad per input frame */
    const double cw = au_sin(w + AU_PI / 2), sw = au_sin(w);
    rs_window_init();
    for (int j = 0; j < rows; j++) {
        double d = (double)j / (r->exact ? r->out_rate : RS_PHASES);
        float *row = r->coef + (size_t)j * taps;
        double x = -(double)(half - 1) - d;                       /* distance tap -> point */
        double sn = au_sin(w * x), cs = au_sin(w * x + AU_PI / 2), sum = 0;
        for (int k = 0; k < taps; k++, x += 1) {
            double u = (x < 0 ? -x : x) / half * RS_WIN;
            int iu = (int)u;
            double win = iu >= RS_WIN ? 0 : rs_win[iu] + (u - iu) * (rs_win[iu + 1] - rs_win[iu]);
            double c = (x > -1e-9 && x < 1e-9 ? w : sn / x) * win;
            row[k] = (float)c;
            sum += c;
            double t = sn * cw + cs * sw;                         /* sin, cos of w (x + 1) */
            cs = cs * cw - sn * sw;
            sn = t;
        }
        float g = (float)(1 / sum);                               /* unity DC gain */
        for (int k = 0; k < taps; k++)
            row[k] *= g;
    }
}

static void rs_prefill(cz_resampler_t *r)
{
    r->acc = 0;
    r->ipos = 0;
    r->buf_len = (size_t)(r->taps / 2 - 1);
    memset(r->buf, 0, r->cap * r->ch * sizeof(i16));
    r->in_total = r->out_total = 0;
    r->primed = false;
    r->tail_len = r->tail_pos = 0;
}

cz_resampler_t *cz_resampler_create(u32 in_rate, u32 out_rate, int channels, int quality)
{
    if (in_rate < 1000 || in_rate > 192000 || out_rate < 1000 || out_rate > 192000 ||
        channels < 1 || channels > 2)
        return NULL;
    if (quality < CZ_RESAMPLE_LINEAR || quality > CZ_RESAMPLE_SINC)
        quality = CZ_RESAMPLE_SINC;
    cz_resampler_t *r = AU_MALLOC(sizeof(*r));
    if (!r)
        return NULL;
    memset(r, 0, sizeof(*r));
    u32 g = au_gcd(in_rate, out_rate);
    r->in_orig = in_rate;
    r->out_orig = out_rate;
    r->in_rate = in_rate / g;
    r->out_rate = out_rate / g;
    r->ch = channels;
    r->quality = quality;
    r->taps = quality == CZ_RESAMPLE_LINEAR ? 2 : quality == CZ_RESAMPLE_CUBIC ? 4 : RS_SINC_TAPS;
    if (quality == CZ_RESAMPLE_SINC && out_rate < in_rate) {
        /* keep the transition band constant relative to the output rate */
        u32 t = (u32)(((u64)RS_SINC_TAPS * in_rate + out_rate - 1) / out_rate);
        r->taps = (int)CZ_MIN((t + 7) & ~7u, (u32)RS_SINC_MAX_TAPS);
    }
    r->exact = quality == CZ_RESAMPLE_SINC && r->out_rate <= RS_EXACT;
    r->cap = (size_t)r->taps + RS_BLOCK;
    r->buf = AU_MALLOC((r->cap + (size_t)r->taps / 2) * channels * sizeof(i16));
    if (quality == CZ_RESAMPLE_SINC)
        r->coef = AU_MALLOC(sizeof(float) * (r->exact ? r->out_rate : RS_PHASES + 1) * r->taps);
    if (!r->buf || (quality == CZ_RESAMPLE_SINC && !r->coef)) {
        cz_resampler_destroy(r);
        return NULL;
    }
    r->tail = r->buf + r->cap * channels;
    if (quality == CZ_RESAMPLE_SINC)
        rs_build_sinc(r);
    r->frac_scale = (quality == CZ_RESAMPLE_SINC ? (float)RS_PHASES : 1.0f) / (float)r->out_rate;
    rs_prefill(r);
    return r;
}

void cz_resampler_destroy(cz_resampler_t *r)
{
    if (!r)
        return;
    AU_FREE(r->coef);
    AU_FREE(r->buf);
    AU_FREE(r);
}

void cz_resampler_reset(cz_resampler_t *r)
{
    if (r)
        rs_prefill(r);
}

u32 cz_resampler_in_rate(const cz_resampler_t *r) { return r->in_orig; }
u32 cz_resampler_out_rate(const cz_resampler_t *r) { return r->out_orig; }

size_t cz_resampler_max_out(const cz_resampler_t *r, size_t in_frames)
{
    u64 n = (u64)(r->buf_len + in_frames) * r->out_rate / r->in_rate;
    return (size_t)n + 2;
}

/* sum of c[k] x[k] for taps (a multiple of 8) frames of ch channels */
static inline void rs_fir(const float *c, const i16 *x, int taps, int ch, i16 *o)
{
#ifdef AU_NEON
    if (ch == 2) {
        float32x4_t l0 = vdupq_n_f32(0), l1 = l0, r0 = l0, r1 = l0;
        for (int k = 0; k < taps; k += 8, x += 16) {
            int16x8x2_t v = vld2q_s16(x);
            float32x4_t c0 = vld1q_f32(c + k), c1 = vld1q_f32(c + k + 4);
            l0 = vfmaq_f32(l0, c0, vcvtq_f32_s32(vmovl_s16(vget_low_s16(v.val[0]))));
            l1 = vfmaq_f32(l1, c1, vcvtq_f32_s32(vmovl_s16(vget_high_s16(v.val[0]))));
            r0 = vfmaq_f32(r0, c0, vcvtq_f32_s32(vmovl_s16(vget_low_s16(v.val[1]))));
            r1 = vfmaq_f32(r1, c1, vcvtq_f32_s32(vmovl_s16(vget_high_s16(v.val[1]))));
        }
        o[0] = au_round_sat(vaddvq_f32(vaddq_f32(l0, l1)));
        o[1] = au_round_sat(vaddvq_f32(vaddq_f32(r0, r1)));
    } else {
        float32x4_t a = vdupq_n_f32(0), b = a;
        for (int k = 0; k < taps; k += 8) {
            int16x8_t v = vld1q_s16(x + k);
            a = vfmaq_f32(a, vld1q_f32(c + k), vcvtq_f32_s32(vmovl_s16(vget_low_s16(v))));
            b = vfmaq_f32(b, vld1q_f32(c + k + 4), vcvtq_f32_s32(vmovl_s16(vget_high_s16(v))));
        }
        o[0] = au_round_sat(vaddvq_f32(vaddq_f32(a, b)));
    }
#else
    float s[2] = { 0, 0 };
    for (int k = 0; k < taps; k++)
        for (int i = 0; i < ch; i++)
            s[i] += c[k] * x[k * ch + i];
    for (int i = 0; i < ch; i++)
        o[i] = au_round_sat(s[i]);
#endif
}

/* one output frame from taps frames at x */
static inline void rs_emit(cz_resampler_t *r, const i16 *x, i16 *o)
{
    const int ch = r->ch;
    if (r->exact) {
        rs_fir(r->coef + (size_t)r->acc * r->taps, x, r->taps, ch, o);
        return;
    }
    float f = (float)r->acc * r->frac_scale;
    switch (r->quality) {
    case CZ_RESAMPLE_LINEAR:
        for (int c = 0; c < ch; c++) {
            float a = x[c], b = x[ch + c];
            o[c] = au_round_sat(a + f * (b - a));
        }
        break;
    case CZ_RESAMPLE_CUBIC:
        for (int c = 0; c < ch; c++) {
            float y0 = x[c], y1 = x[ch + c], y2 = x[2 * ch + c], y3 = x[3 * ch + c];
            float a = -0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3;
            float b = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
            float cc = -0.5f * y0 + 0.5f * y2;
            o[c] = au_round_sat(((a * f + b) * f + cc) * f + y1);
        }
        break;
    default: {
        u32 p = (u32)f;
        if (p >= RS_PHASES)
            p = RS_PHASES - 1;
        float t = f - (float)p, row[RS_SINC_MAX_TAPS];
        const float *c0 = r->coef + (size_t)p * r->taps, *c1 = c0 + r->taps;
        for (int k = 0; k < r->taps; k++)
            row[k] = c0[k] + t * (c1[k] - c0[k]);
        rs_fir(row, x, r->taps, ch, o);
        break;
    }
    }
}

/* the frames before the first one: called with taps/2+1 real frames at hand */
static void rs_prime(cz_resampler_t *r)
{
    const int ch = r->ch, hist = r->taps / 2 - 1;
    i16 *x0 = r->buf + (size_t)hist * ch;
    for (int k = 1; k <= hist; k++)
        for (int c = 0; c < ch; c++)
            x0[c - k * ch] = cz_audio_sat16(2 * (i32)x0[c] - x0[c + k * ch]);
    r->primed = true;
}

/* the frames after the last one */
static void rs_make_tail(cz_resampler_t *r)
{
    const int ch = r->ch;
    const i32 n = (i32)r->buf_len;
    r->tail_len = r->taps / 2;
    r->tail_pos = 0;
    if (!n) {
        memset(r->tail, 0, (size_t)r->tail_len * ch * sizeof(i16));
        return;
    }
    const i16 *last = r->buf + (size_t)(n - 1) * ch;
    for (int k = 1; k <= r->tail_len; k++) {
        i32 back = CZ_MIN(CZ_MIN(k, CZ_MAX(r->tail_len - 1, 1)), n - 1);
        for (int c = 0; c < ch; c++)
            r->tail[(k - 1) * ch + c] = cz_audio_sat16(2 * (i32)last[c] - last[c - back * ch]);
    }
}

/* core loop; limit = max frames to produce (also bounded by out_cap) */
static size_t rs_run(cz_resampler_t *r, const i16 *in, size_t *in_frames, i16 *out, size_t out_cap,
                     bool count_input)
{
    const int ch = r->ch;
    size_t avail = *in_frames, used = 0, produced = 0;
    for (;;) {
        if (!r->primed && r->ipos + (size_t)r->taps <= r->buf_len)
            rs_prime(r);
        while (produced < out_cap && r->ipos + (size_t)r->taps <= r->buf_len) {
            rs_emit(r, r->buf + r->ipos * ch, out + produced * ch);
            produced++;
            r->acc += r->in_rate;
            if (r->acc >= r->out_rate) {
                u32 adv = r->acc / r->out_rate;
                r->acc -= adv * r->out_rate;
                r->ipos += adv;
            }
        }
        size_t drop = r->ipos < r->buf_len ? r->ipos : r->buf_len;
        if (drop && r->primed) {
            memmove(r->buf, r->buf + drop * ch, (r->buf_len - drop) * ch * sizeof(i16));
            r->buf_len -= drop;
            r->ipos -= drop;
        }
        if (produced >= out_cap)
            break;
        if (r->primed && r->ipos > 0) {         /* downsampling: skip input */
            size_t s = CZ_MIN(r->ipos, avail - used);
            used += s;
            r->ipos -= s;
            if (r->ipos)
                break;
        }
        size_t take = CZ_MIN(r->cap - r->buf_len, avail - used);
        if (!take)
            break;
        memcpy(r->buf + r->buf_len * ch, in + used * ch, take * ch * sizeof(i16));
        r->buf_len += take;
        used += take;
    }
    *in_frames = used;
    if (count_input)
        r->in_total += used;
    r->out_total += produced;
    return produced;
}

size_t cz_resampler_process(cz_resampler_t *r, const i16 *in, size_t *in_frames,
                            i16 *out, size_t out_cap)
{
    if (!r || !in_frames)
        return 0;
    return rs_run(r, in, in_frames, out, out_cap, true);
}

size_t cz_resampler_flush(cz_resampler_t *r, i16 *out, size_t out_cap)
{
    if (!r)
        return 0;
    /* frames the whole stream should have: ceil(in_total * out / in) */
    u64 want = (r->in_total * r->out_rate + r->in_rate - 1) / r->in_rate;
    if (want <= r->out_total)
        return 0;
    u64 left = want - r->out_total;
    if (left < out_cap)
        out_cap = (size_t)left;
    if (!r->tail_len) {
        /* what the last calls left for want of room in `out` first */
        size_t none = 0, got = rs_run(r, r->buf, &none, out, out_cap, false);
        if (got == out_cap)
            return got;
        rs_make_tail(r);
        return got + cz_resampler_flush(r, out + got * r->ch, out_cap - got);
    }
    size_t produced = 0;
    for (int guard = 0; guard < 256 && produced < out_cap; guard++) {
        int at = CZ_MIN(r->tail_pos, r->tail_len - 1);
        size_t n = (size_t)(r->tail_len - at);
        size_t got = rs_run(r, r->tail + (size_t)at * r->ch, &n, out + produced * r->ch, out_cap - produced, false);
        r->tail_pos += (int)n;                  /* beyond the end: the last frame again */
        produced += got;
        if (!got && !n)
            break;
    }
    return produced;
}
