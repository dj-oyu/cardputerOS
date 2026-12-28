/* chibi-tts: see cz/tts.h and docs/modules/nn.md.
 *
 * Written after the source and the description of chibi-tts and chibi-runtime (Apache-2.0, Copyright 2026 Sakasegawa);
 * no code of theirs is copied.
 *
 *   symbols + pitch + voice -> 4 layers -> how many frames each symbol lasts
 *   the symbols' vectors, repeated for their frames -> 2 layers -> frequency, voiced or not, loudness of each frame
 *   -> 5 layers -> two filters a frame (as cepstra), one for a pulse train, one for noise
 *   -> the sound: pulses and noise through those filters, in the frequency domain
 *
 * A layer is three rounds of items for cz_nn_run: (1) norm and the queries, keys and values, (2) attention and the
 * second norm, (3) the convolution over 7 frames, which needs its neighbours' (2), and the feed-forward part.
 * The sound is made in blocks of 16 frames that need nothing from each other: a block makes the few windows that reach
 * into it once more (a tenth of them), and so blocks run on all cores and in any order.
 *
 * Arithmetic: vectors of four floats of the compiler (GCC, Clang), multiply-adds fused by hand and never by the compiler, and
 * no function of libm that may round differently: a host gets the same bits as the device. */
#include <cz/tts.h>
#include <cz/yomi.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#if defined(__aarch64__) && !defined(CZ_NN_PLAIN)
#include <arm_neon.h>
#define TTS_NEON 1
#else
#define TTS_NEON 0
#endif

#undef INLINE
#define INLINE static inline __attribute__((always_inline))

enum {
    D = 192, HEADS = 4, HD = 48, FF = 640, TAPS = 7, REACH = 3, P = 128 /* the duration predictor's width */,
    ENCODER = 4, MELODY = 2, TIMBRE = 5, LAYERS = ENCODER + MELODY + TIMBRE,
    CAUSAL = 80, ANTI = 16, NOISE = 32, PULSE_OUT = CAUSAL + ANTI + 2, NOISE_OUT = NOISE + 4,
    HOP = CZ_TTS_HOP, MAX_FFT = 512, BINS = MAX_FFT / 2 + 1, SMOOTH = 2,
    CHUNK = 16, MAX_VOICES = 16, NAME = 64, BLOCK_FRAMES = CZ_TTS_BLOCK / HOP
};
#define LOG_MIN 3.91202301f  /* ln 50 Hz */
#define LOG_MAX 7.00306546f  /* ln 1100 Hz */
#define LOG_REF 5.29831737f  /* ln 200 Hz */
#define LEVEL   0.89f        /* the model's peaks are at 0.9, now and then a little above 1 */

/* ================================================================ four floats */

typedef float v4 __attribute__((vector_size(16)));
typedef int32_t i4 __attribute__((vector_size(16)));
typedef uint32_t u4 __attribute__((vector_size(16)));

INLINE v4 load(const float *p)
{
    v4 v;
    memcpy(&v, p, 16);
    return v;
}
INLINE void store(float *p, v4 v) { memcpy(p, &v, 16); }
INLINE v4 all(float x) { return (v4){x, x, x, x}; }
INLINE v4 pick(i4 mask, v4 a, v4 b) { return (v4)((mask & (i4)a) | (~mask & (i4)b)); }
INLINE v4 absolute(v4 a) { return (v4)((i4)a & 0x7fffffff); }
INLINE v4 least(v4 a, v4 b) { return pick(a < b, a, b); }
INLINE v4 most(v4 a, v4 b) { return pick(a > b, a, b); }
INLINE v4 backwards(v4 a) { return __builtin_shufflevector(a, a, 3, 2, 1, 0); }
#if TTS_NEON
INLINE v4 fma4(v4 a, v4 b, v4 c) { return (v4)vfmaq_f32((float32x4_t)c, (float32x4_t)a, (float32x4_t)b); } /* a * b + c */
INLINE v4 nearest(v4 a) { return (v4)vrndnq_f32((float32x4_t)a); }
INLINE v4 down(v4 a) { return (v4)vrndmq_f32((float32x4_t)a); }
INLINE v4 root(v4 a) { return (v4)vsqrtq_f32((float32x4_t)a); }
#else
INLINE v4 fma4(v4 a, v4 b, v4 c)
{
    return (v4){__builtin_fmaf(a[0], b[0], c[0]), __builtin_fmaf(a[1], b[1], c[1]), __builtin_fmaf(a[2], b[2], c[2]), __builtin_fmaf(a[3], b[3], c[3])};
}
INLINE v4 nearest(v4 a) { return (v4){rintf(a[0]), rintf(a[1]), rintf(a[2]), rintf(a[3])}; }
INLINE v4 down(v4 a) { return (v4){floorf(a[0]), floorf(a[1]), floorf(a[2]), floorf(a[3])}; }
INLINE v4 root(v4 a) { return (v4){sqrtf(a[0]), sqrtf(a[1]), sqrtf(a[2]), sqrtf(a[3])}; }
#endif

/* e^x for x in -87 .. 88 */
INLINE v4 exp4(v4 x)
{
    v4 n = nearest(x * all(1.44269504f));
    v4 r = fma4(n, all(-1.42860677e-6f), fma4(n, all(-0.693145752f), x));
    v4 p = fma4(all(0.0013917f), r, all(0.00833345f));
    p = fma4(p, r, all(0.04166642f));
    p = fma4(p, r, all(0.16666667f));
    p = fma4(p, r, all(0.5f));
    p = fma4(p, r, all(1.0f));
    p = fma4(p, r, all(1.0f));
    return p * (v4)((__builtin_convertvector(n, i4) + 127) << 23);
}

/* ln x for x > 0 */
INLINE v4 log4(v4 x)
{
    i4 bits = (i4)x;
    i4 e = ((bits >> 23) & 0xff) - 126;
    v4 m = (v4)((bits & 0x007fffff) | 0x3f000000); /* 0.5 .. 1 */
    i4 low = m < all(0.707106781f);
    e += low;
    m = pick(low, m + m, m) - all(1.0f);
    v4 z = m * m, f = __builtin_convertvector(e, v4);
    v4 p = fma4(all(7.0376836e-2f), m, all(-1.151461e-1f));
    p = fma4(p, m, all(1.1676999e-1f));
    p = fma4(p, m, all(-1.2420141e-1f));
    p = fma4(p, m, all(1.4249323e-1f));
    p = fma4(p, m, all(-1.6668058e-1f));
    p = fma4(p, m, all(2.0000714e-1f));
    p = fma4(p, m, all(-2.4999994e-1f));
    p = fma4(p, m, all(3.333333e-1f));
    p = fma4(p * m, z, fma4(f, all(-2.1219444e-4f), all(-0.5f) * z));
    return fma4(f, all(0.693359375f), m + p);
}

/* sin and cos, to a few 1e-7 for |x| below some thousands */
INLINE void sincos4(v4 x, v4 *sin, v4 *cos)
{
    v4 q = nearest(x * all(0.636619772f));
    v4 r = fma4(q, all(-7.54979e-8f), fma4(q, all(-4.837513e-4f), fma4(q, all(-1.5703125f), x)));
    v4 z = r * r;
    v4 s = fma4(all(-1.9515296e-4f), z, all(8.332161e-3f));
    s = fma4(s, z, all(-1.6666655e-1f));
    s = fma4(s * z, r, r);
    v4 c = fma4(all(2.4433157e-5f), z, all(-1.3887316e-3f));
    c = fma4(c, z, all(4.1666646e-2f));
    c = fma4(c, z, all(-0.5f));
    c = fma4(c, z, all(1.0f));
    i4 quarter = __builtin_convertvector(q, i4), swap = (quarter & 1) != 0;
    v4 a = pick(swap, c, s), b = pick(swap, s, c);
    *sin = (v4)((i4)a ^ (i4)((u4)(quarter & 2) << 30));
    *cos = (v4)((i4)b ^ (i4)((u4)((quarter + 1) & 2) << 30));
}

INLINE float exp1(float x) { return exp4(all(x))[0]; }
INLINE float log1(float x) { return log4(all(x))[0]; }
INLINE float cos1(float x)
{
    v4 s, c;
    sincos4(all(x), &s, &c);
    return c[0];
}
INLINE float clamp(float x, float lo, float hi) { return x > lo ? x < hi ? x : hi : lo; } /* not a number: lo */

/* x * (the normal distribution up to x), what PyTorch calls GELU, to 3e-7: erfc after Abramowitz and Stegun 7.1.26 */
static void gelu(float *x, int n)
{
    for (int i = 0; i < n; i += 4) {
        v4 v = load(x + i), a = absolute(v), t = all(1.0f) / fma4(a, all(0.23164189f), all(1.0f));
        v4 p = fma4(all(1.061405429f), t, all(-1.453152027f));
        p = fma4(p, t, all(1.421413741f));
        p = fma4(p, t, all(-0.284496736f));
        p = fma4(p, t, all(0.254829592f));
        v4 e = exp4(most(all(-0.5f) * a * a, all(-80.0f)));
        store(x + i, fma4(p * t * e, all(-0.5f) * a, most(v, all(0.0f))));
    }
}

/* ================================================================ FFT */

/* Forward, not scaled, of 256 or 512 complex values: 4 rounds that each make a quarter of the length (Stockham: the
 * values come out in order), and one that halves for 512.  tw: for each round, p = 0 .. m - 1, the cosines and sines of
 * -2 pi (p, 2p, 3p) / length. */
typedef struct {
    int n;
    float *tw;     /* the first round's six rows of n / 4 values, then six values for each p of the others */
    float *window; /* a Hann window; a second time divided by its share: overlapped squares add up to 1.5 */
    float *share;
} fft;

static void fft_run(const fft *f, float *re, float *im, float *re2, float *im2)
{
    int n = f->n, m = n / 4;
    const float *w = f->tw;
    float *a = re, *b = im, *c = re2, *d = im2;
#define FOUR(x0, y0, x1, y1, x2, y2, x3, y3)                                                       \
    v4 pr = x0 + x2, pi = y0 + y2, mr = x0 - x2, mi = y0 - y2, qr = x1 + x3, qi = y1 + y3,         \
       jr = y3 - y1, ji = x1 - x3, r0 = pr + qr, i0 = pi + qi, tr1 = mr - jr, ti1 = mi - ji,       \
       tr2 = pr - qr, ti2 = pi - qi, tr3 = mr + jr, ti3 = mi + ji;
#define TURN(r, i, tr, ti, c_, s_) v4 r = fma4(-(ti), s_, (tr) * (c_)), i = fma4(ti, c_, (tr) * (s_));
    for (int p = 0; p < m; p += 4) { /* one after the other: results interleave */
        FOUR(load(a + p), load(b + p), load(a + p + m), load(b + p + m), load(a + p + 2 * m), load(b + p + 2 * m), load(a + p + 3 * m),
             load(b + p + 3 * m))
        TURN(r1, i1, tr1, ti1, load(w + p), load(w + m + p))
        TURN(r2, i2, tr2, ti2, load(w + 2 * m + p), load(w + 3 * m + p))
        TURN(r3, i3, tr3, ti3, load(w + 4 * m + p), load(w + 5 * m + p))
#define MIX(to, x0, x1, x2, x3)                                                                                        \
    {                                                                                                                  \
        v4 l0 = __builtin_shufflevector(x0, x1, 0, 4, 1, 5), h0 = __builtin_shufflevector(x0, x1, 2, 6, 3, 7),         \
           l1 = __builtin_shufflevector(x2, x3, 0, 4, 1, 5), h1 = __builtin_shufflevector(x2, x3, 2, 6, 3, 7);         \
        store((to), __builtin_shufflevector(l0, l1, 0, 1, 4, 5));                                                      \
        store((to) + 4, __builtin_shufflevector(l0, l1, 2, 3, 6, 7));                                                  \
        store((to) + 8, __builtin_shufflevector(h0, h1, 0, 1, 4, 5));                                                  \
        store((to) + 12, __builtin_shufflevector(h0, h1, 2, 3, 6, 7));                                                 \
    }
        MIX(c + 4 * p, r0, r1, r2, r3)
        MIX(d + 4 * p, i0, i1, i2, i3)
#undef MIX
    }
    w += 6 * m;
    for (int s = 4, len = m; len >= 4; s *= 4, len /= 4) {
        float *t = a;
        a = c, c = t, t = b, b = d, d = t;
        int q4 = len / 4;
        for (int p = 0; p < q4; p++, w += 6) {
            const float *xr = a + s * p, *xi = b + s * p;
            float *yr = c + 4 * s * p, *yi = d + 4 * s * p;
            v4 c1 = all(w[0]), s1 = all(w[1]), c2 = all(w[2]), s2 = all(w[3]), c3 = all(w[4]), s3 = all(w[5]);
            int g = s * q4;
            for (int q = 0; q < s; q += 4) {
                FOUR(load(xr + q), load(xi + q), load(xr + q + g), load(xi + q + g), load(xr + q + 2 * g), load(xi + q + 2 * g),
                     load(xr + q + 3 * g), load(xi + q + 3 * g))
                TURN(r1, i1, tr1, ti1, c1, s1)
                TURN(r2, i2, tr2, ti2, c2, s2)
                TURN(r3, i3, tr3, ti3, c3, s3)
                store(yr + q, r0), store(yi + q, i0);
                store(yr + q + s, r1), store(yi + q + s, i1);
                store(yr + q + 2 * s, r2), store(yi + q + 2 * s, i2);
                store(yr + q + 3 * s, r3), store(yi + q + 3 * s, i3);
            }
        }
    }
    if (n == 512)
        for (int q = 0; q < 256; q += 4) {
            v4 xr = load(c + q), xi = load(d + q), yr = load(c + q + 256), yi = load(d + q + 256);
            store(re + q, xr + yr), store(im + q, xi + yi);
            store(re + q + 256, xr - yr), store(im + q + 256, xi - yi);
        }
}

/* the cosine or sine of -2 pi i / n */
static float turned(int i, int n, int sine)
{
    v4 s, c;
    sincos4(all(-6.28318531f * (float)i / (float)n), &s, &c);
    return sine ? s[0] : c[0];
}

static bool fft_init(fft *f, cz_nn_pool *pool, int n)
{
    f->n = n;
    f->tw = cz_nn_pool_alloc(pool, (size_t)n * 2 * 4 + 64);
    f->window = cz_nn_pool_alloc(pool, (size_t)n * 4);
    f->share = cz_nn_pool_alloc(pool, (size_t)n * 4);
    if (pool->failed)
        return false;
    for (int i = 0; i < n; i++) {
        f->window[i] = 0.5f - 0.5f * turned(i, n, 0);
        f->share[i] = f->window[i] / (1.5f * (float)n);
    }
    float *w = f->tw;
    for (int p = 0; p < n / 4; p++)
        for (int k = 0; k < 6; k++)
            w[k * (n / 4) + p] = turned((k / 2 + 1) * p, n, k & 1);
    w += 6 * (n / 4);
    for (int len = n / 4; len >= 4; len /= 4)
        for (int p = 0; p < len / 4; p++)
            for (int k = 0; k < 6; k++)
                *w++ = turned((k / 2 + 1) * p, len, k & 1);
    return true;
}

/* ================================================================ the model */

typedef struct {
    const float *gain, *bias;
} norm;

typedef struct {
    norm n1, n2;
    cz_nn_linear qkv, proj, up, down;
    const float *conv;      /* [TAPS][D] */
    const float *conv_bias; /* [D] */
} layer;

enum { PHONE = 1, VOWEL = 2, EDGE = 4, ENDS_MORA = 8, VOICELESS = 16, FRICATIVE = 32, FINAL = 64, SPLIT = 128 };

struct cz_tts {
    cz_nn_pool pool;
    layer layers[LAYERS];
    norm norms[3];
    cz_nn_tensor tokens, pitches, voices, frame_voices;
    cz_nn_linear conv1, conv2, last;
    norm norm1, norm2;
    cz_nn_linear place, prosody, told, pulse, noise;
    fft fft512, fft256;
    float phase[MAX_VOICES]; /* radians of phase noise */
    int n_voices;
    char name[MAX_VOICES][24];
    uint8_t id[CZ_YOMI_SYMBOLS];   /* the model's number of a symbol */
    uint8_t kind[CZ_YOMI_SYMBOLS];
};

typedef struct {
    const cz_nn_gguf *g;
    cz_tts *t;
    char name[NAME];
    size_t at; /* where the part after the layer's name goes */
    bool ok;
} loader;

static const cz_nn_tensor *tensor(loader *l, const char *what, const char *kind, int cols, int rows)
{
    size_t a = strlen(what), b = strlen(kind);
    const cz_nn_tensor *t = NULL;
    if (l->at + a + b < NAME) {
        memcpy(l->name + l->at, what, a);
        memcpy(l->name + l->at + a, kind, b + 1);
        t = cz_nn_gguf_tensor(l->g, l->name);
    }
    if (!t || t->cols != (uint32_t)cols || t->rows != (uint32_t)rows)
        l->ok = false;
    return l->ok ? t : NULL;
}

static void linear(loader *l, cz_nn_linear *to, const char *what, int in, int out)
{
    const cz_nn_tensor *w = tensor(l, what, ".weight", in, out), *b = tensor(l, what, ".bias", out, 1);
    l->ok = l->ok && cz_nn_linear_load(to, &l->t->pool, w, b);
}

static const float *floats(loader *l, const char *what, const char *kind, int cols, int rows)
{
    const cz_nn_tensor *t = tensor(l, what, kind, cols, rows);
    size_t n = (size_t)cols * (size_t)rows * 4;
    float *to = NULL;
    l->ok = l->ok && t->type == CZ_NN_F32 && (to = cz_nn_pool_alloc(&l->t->pool, n));
    if (l->ok)
        memcpy(to, t->data, n);
    return to;
}

static void norm_of(loader *l, norm *to, const char *what, int width)
{
    to->gain = floats(l, what, ".weight", width, 1);
    to->bias = floats(l, what, ".bias", width, 1);
}

/* a table whose rows are looked up: copied as it is */
static void table(loader *l, cz_nn_tensor *to, const char *what, int rows)
{
    const cz_nn_tensor *t = tensor(l, what, ".weight", D, rows);
    uint8_t *copy;
    if (!l->ok)
        return;
    size_t n = (size_t)D * (size_t)rows;
    n = t->type == CZ_NN_Q4_1 ? n / 32 * 20 : t->type == CZ_NN_Q8_0 ? n / 32 * 34 : t->type == CZ_NN_F16 ? n * 2 : n * 4;
    if (!(l->ok = (copy = cz_nn_pool_alloc(&l->t->pool, n)) != NULL))
        return;
    memcpy(copy, t->data, n);
    *to = *t;
    to->data = copy;
}

static void stack_of(loader *l, layer *to, norm *last, const char *of, int count)
{
    size_t a = strlen(of);
    for (int i = 0; i < count; i++, to++) {
        memcpy(l->name, of, a);
        memcpy(l->name + a, ".blocks.0.", 11);
        l->name[a + 8] = (char)('0' + i);
        l->at = a + 10;
        norm_of(l, &to->n1, "norm1", D);
        norm_of(l, &to->n2, "norm2", D);
        linear(l, &to->qkv, "attention.qkv", D, 3 * D);
        linear(l, &to->proj, "attention.out", D, D);
        linear(l, &to->up, "expand", D, FF);
        linear(l, &to->down, "project", FF, D);
        to->conv_bias = floats(l, "depthwise", ".bias", D, 1);
        const cz_nn_tensor *t = tensor(l, "depthwise", ".weight", TAPS, D);
        float *w = cz_nn_pool_alloc(&l->t->pool, TAPS * D * 4);
        if (!(l->ok = l->ok && w && t->type == CZ_NN_F32))
            return;
        for (int c = 0; c < D; c++)
            for (int k = 0; k < TAPS; k++)
                memcpy(w + k * D + c, t->data + (c * TAPS + k) * 4, 4);
        to->conv = w;
    }
    memcpy(l->name, of, a);
    l->at = a;
    norm_of(l, last, ".norm", D);
    l->at = 0;
}

static bool in_list(const char *list, const char *s)
{
    size_t n = strlen(s);
    for (const char *p = list; *p; p += *p == ' ') {
        const char *e = p;
        while (*e && *e != ' ')
            e++;
        if ((size_t)(e - p) == n && !memcmp(p, s, n))
            return true;
        p = e;
    }
    return false;
}

/* The model's numbers and the classes of the symbols, by name. */
static bool symbols_of(cz_tts *t, const cz_nn_gguf *g, int *count)
{
    bool seen[CZ_YOMI_SYMBOLS] = {false};
    cz_nn_value v;
    const uint8_t *s;
    size_t n;
    int i = 0, found = 0;
    if (!cz_nn_gguf_find(g, "chibi-tts.input.symbols", &v))
        return false;
    for (; i < 256 && cz_nn_value_string(&v, &s, &n); i++)
        for (int k = 0; k < CZ_YOMI_SYMBOLS; k++) {
            const char *name = cz_yomi_symbol_name(k);
            if (!seen[k] && strlen(name) == n && !memcmp(name, s, n))
                seen[k] = true, t->id[k] = (uint8_t)i, found++;
        }
    for (int k = 0; k < CZ_YOMI_SYMBOLS; k++) {
        const char *name = cz_yomi_symbol_name(k);
        t->kind[k] = (uint8_t)((in_list("<pad> <bos> <eos> <sp> _ ? !", name) ? 0 : PHONE) | (in_list("a i u e o", name) ? VOWEL : 0) |
                               (in_list("<bos> <eos>", name) ? EDGE : 0) | (in_list("a i u e o N cl", name) ? ENDS_MORA : 0) |
                               (in_list("k s t h p f sh ch ts ky hy py fy ty kw", name) ? VOICELESS : 0) |
                               (in_list("s sh h f hy fy", name) ? FRICATIVE : 0) | (in_list("_ ? ! <eos>", name) ? FINAL : 0) |
                               (in_list("<sp> _ ? ! <eos>", name) ? SPLIT : 0));
    }
    *count = i;
    return found == CZ_YOMI_SYMBOLS;
}

/* What this code has as constants must be what the file says. */
static bool settings(const cz_nn_gguf *g)
{
    static const struct {
        const char *key;
        uint32_t value;
    } whole[] = {{"sample_rate", CZ_TTS_RATE}, {"hop", HOP}, {"channels", D}, {"heads", HEADS}, {"feedforward", FF}, {"kernel", TAPS},
                 {"encoder_layers", ENCODER}, {"prosody_layers", MELODY}, {"acoustic_layers", TIMBRE}, {"predictor_channels", P},
                 {"synth_fft", 512}, {"synth_hop", 128}, {"noise_fft", 256}, {"noise_hop", 64}, {"cep_causal", CAUSAL}, {"cep_anti", ANTI},
                 {"noise_cep", NOISE}, {"phase_noise_smooth", SMOOTH}, {"input.pitch_values", 4}};
    static const struct {
        const char *key;
        float value;
    } parts[] = {{"f0_min", 50.0f}, {"f0_max", 1100.0f}, {"pitch_reference_hz", 200.0f}, {"harmonic_limit", 0.47f},
                 {"phase_noise_start", 500.0f}, {"phase_noise_full", 2000.0f}};
    static const char *const words[][2] = {{"input.layout", "ja-l1-1"}, {"input.devoice", "devoice-v2"}};
    char key[NAME] = "chibi-tts.";
    uint32_t u;
    float f;
    cz_nn_value v;
    const uint8_t *s;
    size_t n;
    for (size_t i = 0; i < sizeof(whole) / sizeof(whole[0]); i++) {
        strcpy(key + 10, whole[i].key);
        if (!cz_nn_gguf_u32(g, key, &u) || u != whole[i].value)
            return false;
    }
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        strcpy(key + 10, parts[i].key);
        if (!cz_nn_gguf_f32(g, key, &f) || f != parts[i].value)
            return false;
    }
    for (size_t i = 0; i < 2; i++) {
        strcpy(key + 10, words[i][0]);
        if (!cz_nn_gguf_find(g, key, &v) || !cz_nn_value_string(&v, &s, &n) || n != strlen(words[i][1]) || memcmp(s, words[i][1], n))
            return false;
    }
    return true;
}

static bool voices_of(cz_tts *t, const cz_nn_gguf *g)
{
    cz_nn_value v, p;
    const uint8_t *s;
    size_t n;
    if (!cz_nn_gguf_find(g, "chibi-tts.voices", &v) || !cz_nn_gguf_find(g, "chibi-tts.phase_noise", &p) || p.type != 9 || p.elem != 6)
        return false;
    while (t->n_voices < MAX_VOICES && cz_nn_value_string(&v, &s, &n)) {
        int i = t->n_voices++;
        n = n < sizeof(t->name[0]) ? n : sizeof(t->name[0]) - 1;
        memcpy(t->name[i], s, n);
        if (p.n <= (uint64_t)i || (size_t)(p.end - p.p) < (size_t)(i + 1) * 4)
            return false;
        memcpy(&t->phase[i], p.p + i * 4, 4);
        if (!(t->phase[i] >= 0.0f && t->phase[i] <= 10.0f))
            return false;
    }
    return t->n_voices > 0;
}

cz_tts *cz_tts_open(const void *gguf, size_t size)
{
    cz_nn_gguf g;
    cz_tts *t = calloc(1, sizeof(*t));
    int count = 0;
    if (!t || !cz_nn_gguf_open(&g, gguf, size)) {
        free(t);
        return NULL;
    }
    loader l = {.g = &g, .t = t};
    l.ok = settings(&g) && symbols_of(t, &g, &count) && voices_of(t, &g);
    if (l.ok) {
        table(&l, &t->tokens, "tokens", count);
        table(&l, &t->pitches, "stress", 4);
        table(&l, &t->voices, "voices", t->n_voices);
        table(&l, &t->frame_voices, "frame_voices", t->n_voices);
        stack_of(&l, t->layers, &t->norms[0], "encoder", ENCODER);
        stack_of(&l, t->layers + ENCODER, &t->norms[1], "prosody_stack", MELODY);
        stack_of(&l, t->layers + ENCODER + MELODY, &t->norms[2], "acoustic_stack", TIMBRE);
        linear(&l, &t->conv1, "duration.conv1", 3 * D, P);
        linear(&l, &t->conv2, "duration.conv2", 3 * P, P);
        norm_of(&l, &t->norm1, "duration.norm1", P);
        norm_of(&l, &t->norm2, "duration.norm2", P);
        linear(&l, &t->last, "duration.out", P, 2);
        linear(&l, &t->place, "frame_position", 3, D);
        linear(&l, &t->prosody, "prosody_head", D, 3);
        linear(&l, &t->told, "prosody_projection", 3, D);
        linear(&l, &t->pulse, "vocoder.harmonic", D, PULSE_OUT);
        linear(&l, &t->noise, "vocoder.noise", D, NOISE_OUT);
        l.ok = l.ok && fft_init(&t->fft512, &t->pool, 512) && fft_init(&t->fft256, &t->pool, 256);
    }
    cz_nn_gguf_close(&g);
    if (!l.ok || t->pool.failed) {
        cz_tts_close(t);
        return NULL;
    }
    return t;
}

void cz_tts_close(cz_tts *t)
{
    if (t)
        cz_nn_pool_free(&t->pool);
    free(t);
}

size_t cz_tts_bytes(const cz_tts *t) { return t->pool.bytes + sizeof(*t); }
int cz_tts_voices(const cz_tts *t) { return t->n_voices; }
const char *cz_tts_voice(const cz_tts *t, int i) { return i >= 0 && i < t->n_voices ? t->name[i] : NULL; }

/* ================================================================ vowels that are whispered */

typedef struct {
    int first, vowel; /* symbols: the first and the last consonant are first and vowel - 1, unless first == vowel */
    int after;        /* the symbol that splits this mora from the next, or -1 */
} mora;

/* Rule devoice-v2: i and u after a voiceless consonant lose their voice before another one, unless the pitch falls
 * there or the mora before was whispered; before a fricative rather the second of two; at an end only that of "su". */
static void whisper(const cz_tts *t, uint8_t *sym, const uint8_t *pitch, int n, mora *m)
{
    const uint8_t *kind = t->kind;
    int count = 0, first = -1;
    for (int i = 0; i < n; i++) {
        int k = kind[sym[i]];
        if (k & SPLIT) {
            if (count && (m[count - 1].after < 0 || sym[m[count - 1].after] == CZ_YOMI_SP))
                m[count - 1].after = i;
        } else if (k & ENDS_MORA) {
            m[count++] = (mora){first < 0 ? i : first, i, -1};
            first = -1;
        } else if ((k & PHONE) && first < 0) {
            first = i;
        }
    }
#define CAN_BE(j) ((sym[m[j].vowel] == CZ_YOMI_I || sym[m[j].vowel] == CZ_YOMI_U) && m[j].first < m[j].vowel && (kind[sym[last_of(j)]] & VOICELESS))
#define last_of(j) (m[j].vowel - 1)
#define ENDS(j)    ((j) + 1 == count || (m[j].after >= 0 && (kind[sym[m[j].after]] & FINAL)))
#define MAY(j)                                                                                                             \
    (ENDS(j) ? sym[m[j].vowel] == CZ_YOMI_U && !strcmp(cz_yomi_symbol_name(sym[last_of(j)]), "s")                          \
             : pitch[m[j].vowel] != 3 && m[(j) + 1].first < m[(j) + 1].vowel && sym[m[(j) + 1].vowel] != CZ_YOMI_CL &&     \
                   (kind[sym[m[(j) + 1].first]] & VOICELESS))
    int done = -2; /* the last mora that was whispered */
    for (int j = 0; j < count; j++) {
        if (!CAN_BE(j) || done == j - 1 || !MAY(j))
            continue;
        if (!ENDS(j) && (kind[sym[m[j + 1].first]] & FRICATIVE) && CAN_BE(j + 1) && MAY(j + 1))
            j++;
        done = j;
        m[j].after = -3; /* marked: the rule looks at the symbols as they were */
    }
#undef CAN_BE
#undef last_of
#undef ENDS
#undef MAY
    for (int j = 0; j < count; j++)
        if (m[j].after == -3)
            sym[m[j].vowel] = (uint8_t)(sym[m[j].vowel] + 5); /* a -> A */
}

/* ================================================================ layers */

typedef struct {
    float *t, *o, *h; /* CHUNK vectors of D, D, FF */
    void *lin, *att;
} scratch;

typedef struct {
    const cz_tts *model;
    const layer *l;
    const norm *last;
    float *x, *q, *y;   /* the vectors, their queries, and their second norm: y has REACH zero vectors on both sides */
    float *turn;        /* [n][2 * HD]: cosines and signed sines of the positions */
    cz_nn_keys keys;
    int n, chunk;
    bool fine;
    scratch core[CZ_NN_CORES];
    /* what the ends of the stacks read and write */
    float *out;         /* [n][4]: duration or melody */
    const float *hidden, *voice, *place;
    const uint16_t *owner;
    float *pulse, *noise;
} pass;

static int chunk_of(int n, int cores)
{
    int c = (n + 2 * cores - 1) / (2 * cores);
    c = (c + 3) & ~3;
    return c < 4 ? 4 : c > CHUNK ? CHUNK : c;
}

/* Everything a stack of layers over n vectors needs, from the arena (which may only measure). */
static void pass_init(pass *p, cz_nn_arena *a, int n, int cores)
{
    p->n = n;
    p->chunk = chunk_of(n, cores);
    p->x = cz_nn_alloc(a, (size_t)n * D * 4);
    p->q = cz_nn_alloc(a, (size_t)(n + 2) * D * 4); /* (two more for the duration predictor) */
    p->y = cz_nn_alloc(a, (size_t)(n + 2 * REACH) * D * 4);
    p->turn = cz_nn_alloc(a, (size_t)n * 2 * HD * 4);
    p->out = cz_nn_alloc(a, (size_t)n * 4 * 4);
    void *k = cz_nn_alloc(a, cz_nn_keys_size(n, HEADS, HD));
    for (int i = 0; i < cores; i++) {
        scratch *s = &p->core[i];
        s->t = cz_nn_alloc(a, CHUNK * D * 4);
        s->o = cz_nn_alloc(a, CHUNK * D * 4);
        s->h = cz_nn_alloc(a, CHUNK * FF * 4);
        s->lin = cz_nn_alloc(a, cz_nn_linear_scratch(FF, CHUNK));
        s->att = cz_nn_alloc(a, cz_nn_attend_scratch(n, HEADS, HD));
    }
    if (a->failed || !a->base)
        return;
    cz_nn_keys_init(&p->keys, k, n, HEADS, HD);
    memset(p->y, 0, REACH * D * 4);
    memset(p->y + (size_t)(n + REACH) * D, 0, REACH * D * 4);
    /* position t turns pair i by t * 10000^(-i / 24): counted in quarter turns, of which whole fours do not matter */
    double step[HD / 2];
    step[0] = 0.63661977236758134308;
    for (int i = 1; i < HD / 2; i++)
        step[i] = step[i - 1] * 0.68129206905796125; /* 10000^(-1 / 24) */
    for (int t = 0; t < n; t++) {
        float r[HD / 2], *to = p->turn + (size_t)t * 2 * HD;
        for (int i = 0; i < HD / 2; i++) {
            double at = (double)t * step[i];
            r[i] = (float)((at - (double)((int)(at / 4.0) * 4)) * 1.57079632679489661923);
        }
        for (int i = 0; i < HD / 2; i += 4) {
            v4 s, c;
            sincos4(load(r + i), &s, &c);
            store(to + 2 * i, __builtin_shufflevector(c, c, 0, 0, 1, 1));
            store(to + 2 * i + 4, __builtin_shufflevector(c, c, 2, 2, 3, 3));
            store(to + HD + 2 * i, __builtin_shufflevector(-s, s, 0, 4, 1, 5));
            store(to + HD + 2 * i + 4, __builtin_shufflevector(-s, s, 2, 6, 3, 7));
        }
    }
}

/* the pairs of a query or key turned by its position */
static void turn(float *x, const float *by)
{
    for (int h = 0; h < HEADS; h++, x += HD)
        for (int i = 0; i < HD; i += 4) {
            v4 a = load(x + i);
            store(x + i, fma4(a, load(by + i), __builtin_shufflevector(a, a, 1, 0, 3, 2) * load(by + HD + i)));
        }
}

#define ITEM                                  \
    pass *p = arg;                            \
    scratch *s = &p->core[core];              \
    int v0 = i * p->chunk, n = p->n - v0 < p->chunk ? p->n - v0 : p->chunk;
#define AT(what, width) ((what) + (size_t)v0 * (width))

/* (1) the queries, keys and values of a chunk */
static void item_qkv(void *arg, int i, int core)
{
    ITEM
    for (int v = 0; v < n; v++)
        cz_nn_norm(p->l->n1.gain, p->l->n1.bias, AT(p->x, D) + v * D, s->t + v * D, D);
    cz_nn_seg seg[3] = {{0, D, AT(p->q, D), D}, {D, 2 * D, AT(p->keys.k, D), D}, {2 * D, 3 * D, AT(p->keys.v, D), D}};
    cz_nn_linear_apply(&p->l->qkv, seg, 3, s->t, D, n, s->lin, p->fine);
    for (int v = 0; v < n; v++) {
        turn(AT(p->q, D) + v * D, AT(p->turn, 2 * HD) + v * 2 * HD);
        turn(AT(p->keys.k, D) + v * D, AT(p->turn, 2 * HD) + v * 2 * HD);
    }
}

/* (2) attention */
static void item_attend(void *arg, int i, int core)
{
    ITEM
    float *x = AT(p->x, D);
    cz_nn_seg seg = {0, D, s->t, D};
    cz_nn_attend(&p->keys, AT(p->q, D), D, n, s->o, D, s->att);
    cz_nn_linear_apply(&p->l->proj, &seg, 1, s->o, D, n, s->lin, p->fine);
    cz_nn_add(x, s->t, n * D);
    for (int v = 0; v < n; v++)
        cz_nn_norm(p->l->n2.gain, p->l->n2.bias, x + v * D, AT(p->y, D) + (v + REACH) * D, D);
}

/* (3) convolution and feed-forward */
static void item_forward(void *arg, int i, int core)
{
    ITEM
    const layer *l = p->l;
    for (int v = 0; v < n; v++) {
        const float *y = AT(p->y, D) + v * D;
        for (int c = 0; c < D; c += 8) {
            v4 a = load(l->conv_bias + c), b = load(l->conv_bias + c + 4);
            for (int k = 0; k < TAPS; k++) {
                a = fma4(load(y + k * D + c), load(l->conv + k * D + c), a);
                b = fma4(load(y + k * D + c + 4), load(l->conv + k * D + c + 4), b);
            }
            store(s->t + v * D + c, a);
            store(s->t + v * D + c + 4, b);
        }
    }
    cz_nn_seg up = {0, FF, s->h, FF}, down = {0, D, s->t, D};
    cz_nn_linear_apply(&l->up, &up, 1, s->t, D, n, s->lin, p->fine);
    gelu(s->h, n * FF);
    cz_nn_linear_apply(&l->down, &down, 1, s->h, FF, n, s->lin, p->fine);
    cz_nn_add(AT(p->x, D), s->t, n * D);
}

static bool layers(const cz_nn_env *env, pass *p, const layer *l, int count)
{
    int items = (p->n + p->chunk - 1) / p->chunk;
    for (; count--; l++) {
        p->l = l;
        if (!cz_nn_run(env, items, item_qkv, p))
            return false;
        cz_nn_keys_pack(&p->keys);
        if (!cz_nn_run(env, items, item_attend, p) || !cz_nn_run(env, items, item_forward, p))
            return false;
    }
    return true;
}

/* The duration predictor.  Its two convolutions over 3 symbols are linear layers on three vectors that lie side by side,
 * first in p->y, then in p->q (a zero vector before the first and after the last). */
static void item_conv1(void *arg, int i, int core)
{
    ITEM
    float *to = AT(p->q, P) + P;
    cz_nn_seg seg = {0, P, to, P};
    cz_nn_linear_apply(&p->model->conv1, &seg, 1, AT(p->y, D) + (REACH - 1) * D, D, n, s->lin, p->fine);
    gelu(to, n * P);
    for (int v = 0; v < n; v++)
        cz_nn_norm(p->model->norm1.gain, p->model->norm1.bias, to + v * P, to + v * P, P);
}

static void item_conv2(void *arg, int i, int core)
{
    ITEM
    cz_nn_seg seg = {0, P, s->t, P}, out = {0, 2, AT(p->out, 4), 4};
    cz_nn_linear_apply(&p->model->conv2, &seg, 1, AT(p->q, P), P, n, s->lin, p->fine);
    gelu(s->t, n * P);
    for (int v = 0; v < n; v++)
        cz_nn_norm(p->model->norm2.gain, p->model->norm2.bias, s->t + v * P, s->t + v * P, P);
    cz_nn_linear_apply(&p->model->last, &out, 1, s->t, P, n, s->lin, p->fine);
}

/* the last norm of a stack, in place */
static void norms(pass *p, int v0, int n)
{
    for (int v = 0; v < n; v++)
        cz_nn_norm(p->last->gain, p->last->bias, AT(p->x, D) + v * D, AT(p->x, D) + v * D, D);
}

/* a frame's vector: its symbol's, the voice's, and where in the symbol it lies */
static void item_frames(void *arg, int i, int core)
{
    ITEM
    cz_nn_seg seg = {0, D, AT(p->x, D), D};
    cz_nn_linear_apply(&p->model->place, &seg, 1, AT(p->place, 4), 4, n, s->lin, p->fine);
    for (int v = 0; v < n; v++) {
        cz_nn_add(AT(p->x, D) + v * D, p->hidden + (size_t)p->owner[v0 + v] * D, D);
        cz_nn_add(AT(p->x, D) + v * D, p->voice, D);
    }
}

/* the melody, which the next layers are told in words of their own */
static void item_melody(void *arg, int i, int core)
{
    ITEM
    float told[CHUNK * 4] = {0};
    norms(p, v0, n);
    cz_nn_seg seg = {0, 3, AT(p->out, 4), 4}, back = {0, D, s->t, D};
    cz_nn_linear_apply(&p->model->prosody, &seg, 1, AT(p->x, D), D, n, s->lin, p->fine);
    for (int v = 0; v < n; v++) {
        float *o = AT(p->out, 4) + v * 4;
        o[3] = o[1] > 0.0f || p->place[(size_t)(v0 + v) * 4 + 3] != 0.0f; /* voiced; vowels always are */
        told[v * 4] = clamp(o[0], -2.0f, 1.8f);
        told[v * 4 + 1] = o[3];
        told[v * 4 + 2] = clamp(o[2], -4.5f, 3.0f);
    }
    cz_nn_linear_apply(&p->model->told, &back, 1, told, 4, n, s->lin, p->fine);
    cz_nn_add(AT(p->x, D), s->t, n * D);
}

/* the filters */
static void item_filters(void *arg, int i, int core)
{
    ITEM
    norms(p, v0, n);
    cz_nn_seg a = {0, PULSE_OUT, AT(p->pulse, PULSE_OUT), PULSE_OUT}, b = {0, NOISE_OUT, AT(p->noise, NOISE_OUT), NOISE_OUT};
    cz_nn_linear_apply(&p->model->pulse, &a, 1, AT(p->x, D), D, n, s->lin, p->fine);
    cz_nn_linear_apply(&p->model->noise, &b, 1, AT(p->x, D), D, n, s->lin, p->fine);
}

/* ================================================================ a sentence */

struct cz_tts_speech {
    const cz_tts *t;
    int symbols, frames, voice;
    int lead, trail; /* frames of <bos> and <eos> */
    uint32_t seed, check, us[4];
    float *lf0;      /* [frames + 1] */
    float *start;    /* [frames]: the phase of the pulses at the start of a frame, 0 .. 1 */
    float *pulse;    /* [frames][PULSE_OUT] */
    float *noise;    /* [frames][NOISE_OUT] */
    uint16_t *lasts; /* [symbols] */
};

static uint32_t sum_of(uint32_t h, const float *x, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint32_t u;
        memcpy(&u, x + i, 4);
        h = (h ^ u) * 16777619u;
    }
    return h;
}

static uint32_t since(const cz_nn_env *env, uint64_t *t)
{
    uint64_t now = env->now_us ? env->now_us() : 0, was = *t;
    *t = now;
    return (uint32_t)(now - was);
}

/* cycles a sample of a frame's pulses: the frequency moves evenly in its logarithm */
static void frequencies(float from, float to, float f[HOP])
{
    v4 step = all((to - from) * (1.0f / HOP)), j = {0, 1, 2, 3};
    for (int i = 0; i < HOP; i += 4, j += all(4.0f))
        store(f + i, exp4(fma4(j, step, all(from))));
}

static int cores_of(const cz_nn_env *env)
{
    return env->parallel && env->cores > 1 ? env->cores > CZ_NN_CORES ? CZ_NN_CORES : env->cores : 1;
}

static size_t up64(size_t n) { return (n + 63) & ~(size_t)63; }

/* memory for the frames' results, in one block with the speech */
static cz_tts_speech *speech_of(int symbols, int frames)
{
    size_t head = up64(sizeof(cz_tts_speech)), f = up64((size_t)(frames + 1) * 4), a = up64((size_t)frames * PULSE_OUT * 4),
           b = up64((size_t)frames * NOISE_OUT * 4);
    uint8_t *m = calloc(1, head + 2 * f + a + b + (size_t)symbols * 2);
    if (!m)
        return NULL;
    cz_tts_speech *s = (cz_tts_speech *)m;
    s->symbols = symbols;
    s->frames = frames;
    s->lf0 = (float *)(m + head);
    s->start = (float *)(m + head + f);
    s->pulse = (float *)(m + head + 2 * f);
    s->noise = (float *)(m + head + 2 * f + a);
    s->lasts = (uint16_t *)(m + head + 2 * f + a + b);
    return s;
}

/* the frames' vectors -> s; hidden: the symbols' */
static int frames_of(const cz_tts *t, const cz_tts_job *job, const uint8_t *sym, const float *hidden, cz_tts_speech *s, uint64_t *clock)
{
    const cz_nn_env *env = &job->env;
    int cores = cores_of(env), r = CZ_TTS_ECANCELED;
    float voice[D];
    pass p = {.model = t, .fine = job->fine, .hidden = hidden, .voice = voice, .pulse = s->pulse, .noise = s->noise};
    cz_nn_arena a;
    void *mem = NULL;
    float *place = NULL;
    uint16_t *owner = NULL;
    for (int round = 0; round < 2; round++) { /* measure, then hand out */
        if (round && !(mem = malloc(a.peak + 64)))
            return CZ_TTS_ENOMEM;
        cz_nn_arena_init(&a, mem, round ? a.peak + 64 : 0);
        place = cz_nn_alloc(&a, (size_t)s->frames * 4 * 4);
        owner = cz_nn_alloc(&a, (size_t)s->frames * 2);
        pass_init(&p, &a, s->frames, cores);
    }
    if (a.failed) {
        free(mem);
        return CZ_TTS_ENOMEM;
    }
    cz_nn_row(&t->frame_voices, (uint32_t)s->voice, voice);
    for (int i = 0, f = 0; i < s->symbols; i++) {
        float n = (float)s->lasts[i], length = s->lasts[i] ? log1(1.0f + n) * 0.25f : 0.0f;
        for (int k = 0; k < s->lasts[i]; k++, f++) {
            float at = ((float)k + 0.5f) / n;
            owner[f] = (uint16_t)i;
            place[f * 4] = at, place[f * 4 + 1] = 1.0f - at, place[f * 4 + 2] = length;
            place[f * 4 + 3] = t->kind[sym[i]] & VOWEL ? 1.0f : 0.0f; /* not for the network: item_melody */
        }
    }
    p.place = place;
    p.owner = owner;
    int items = (p.n + p.chunk - 1) / p.chunk;
    p.last = &t->norms[1];
    if (!cz_nn_run(env, items, item_frames, &p) || !layers(env, &p, t->layers + ENCODER, MELODY) || !cz_nn_run(env, items, item_melody, &p))
        goto out;
    double phase = 0.0;
    for (int f = 0; f <= s->frames; f++)
        s->lf0[f] = clamp(p.out[(f < s->frames ? f : s->frames - 1) * 4] + LOG_REF + job->pitch, LOG_MIN, LOG_MAX);
    for (int f = 0; f < s->frames; f++) {
        float hz[HOP];
        double sum = 0.0;
        s->start[f] = (float)phase;
        frequencies(s->lf0[f], s->lf0[f + 1], hz);
        for (int i = 0; i < HOP; i++)
            sum += (double)hz[i];
        phase += sum * (1.0 / CZ_TTS_RATE);
        phase -= (double)(int)phase;
    }
    s->us[1] = since(env, clock);
    p.last = &t->norms[2];
    if (!layers(env, &p, t->layers + ENCODER + MELODY, TIMBRE) || !cz_nn_run(env, items, item_filters, &p))
        goto out;
    s->us[2] = since(env, clock);
    s->check = sum_of(sum_of(sum_of(s->check, s->lf0, (size_t)s->frames), s->pulse, (size_t)s->frames * PULSE_OUT), s->noise,
                      (size_t)s->frames * NOISE_OUT);
    r = 0;
out:
    free(mem);
    return r;
}

int cz_tts_begin(const cz_tts *t, const cz_tts_job *job, const uint8_t *symbols, const uint8_t *pitch, int n, cz_tts_speech **out)
{
    const cz_nn_env *env = &job->env;
    int cores = cores_of(env), r = CZ_TTS_ECANCELED, frames = 0;
    float speed = job->speed == 0.0f ? 1.0f : job->speed;
    *out = NULL;
    if (n < 3 || job->voice < 0 || job->voice >= t->n_voices || !(speed >= 0.25f && speed <= 4.0f) || !(job->pitch > -5.0f && job->pitch < 5.0f))
        return CZ_TTS_EINVAL;
    if (n > CZ_TTS_MAX_TOKENS)
        return CZ_TTS_E2BIG;
    for (int i = 0; i < n; i++)
        if (symbols[i] >= CZ_YOMI_SYMBOLS || pitch[i] > 3)
            return CZ_TTS_EINVAL;
    if (symbols[0] != CZ_YOMI_BOS || symbols[n - 1] != CZ_YOMI_EOS)
        return CZ_TTS_EINVAL;
    uint64_t t0 = env->now_us ? env->now_us() : 0, clock = t0;
    pass p = {.model = t, .fine = job->fine, .last = &t->norms[0]};
    cz_nn_arena a;
    void *mem = NULL;
    uint8_t *sym = NULL;
    uint16_t *lasts = NULL;
    mora *m = NULL;
    for (int round = 0; round < 2; round++) {
        if (round && !(mem = malloc(a.peak + 64)))
            return CZ_TTS_ENOMEM;
        cz_nn_arena_init(&a, mem, round ? a.peak + 64 : 0);
        sym = cz_nn_alloc(&a, (size_t)n);
        lasts = cz_nn_alloc(&a, (size_t)n * 2);
        m = cz_nn_alloc(&a, (size_t)n * sizeof(*m));
        pass_init(&p, &a, n, cores);
    }
    cz_tts_speech *s = NULL;
    if (a.failed) {
        r = CZ_TTS_ENOMEM;
        goto out;
    }
    memcpy(sym, symbols, (size_t)n);
    whisper(t, sym, pitch, n, m);
    for (int i = 0; i < n; i++) {
        float *x = p.x + i * D, *y = p.core[0].t;
        cz_nn_row(&t->tokens, t->id[sym[i]], x);
        cz_nn_row(&t->pitches, pitch[i], y);
        cz_nn_add(x, y, D);
        cz_nn_row(&t->voices, (uint32_t)job->voice, y);
        cz_nn_add(x, y, D);
    }
    if (!layers(env, &p, t->layers, ENCODER))
        goto out;
    norms(&p, 0, n);
    int items = (n + p.chunk - 1) / p.chunk;
    memcpy(p.y + REACH * D, p.x, (size_t)n * D * 4);
    memset(p.q, 0, P * 4);
    memset(p.q + (size_t)(n + 1) * P, 0, P * 4);
    if (!cz_nn_run(env, items, item_conv1, &p) || !cz_nn_run(env, items, item_conv2, &p))
        goto out;
    for (int i = 0; i < n; i++) {
        float lasting = exp1(clamp(p.out[i * 4], 0.0f, 5.99396143f)) - 1.0f; /* ln 401 */
        int k = (int)(lasting / speed + 0.5f);
        lasts[i] = (uint16_t)((t->kind[sym[i]] & (PHONE | EDGE)) || p.out[i * 4 + 1] > 0.0f ? k < 1 ? 1 : k : 0);
        frames += lasts[i];
    }
    if (frames > CZ_TTS_MAX_FRAMES) {
        r = CZ_TTS_E2BIG;
        goto out;
    }
    if (!(s = speech_of(n, frames))) {
        r = CZ_TTS_ENOMEM;
        goto out;
    }
    s->t = t;
    s->voice = job->voice;
    s->seed = job->seed;
    s->lead = lasts[0];
    s->trail = lasts[n - 1];
    memcpy(s->lasts, lasts, (size_t)n * 2);
    s->check = sum_of(2166136261u, p.x, (size_t)n * D);
    s->us[0] = since(env, &clock);
    r = frames_of(t, job, sym, p.x, s, &clock);
    s->us[3] = since(env, &t0);
out:
    free(mem);
    if (r)
        free(s);
    else
        *out = s;
    return r;
}

void cz_tts_end(cz_tts_speech *s) { free(s); }
int cz_tts_samples(const cz_tts_speech *s) { return s->frames * HOP; }
int cz_tts_blocks(const cz_tts_speech *s) { return (s->frames + BLOCK_FRAMES - 1) / BLOCK_FRAMES; }

void cz_tts_describe(const cz_tts_speech *s, cz_tts_info *info)
{
    *info = (cz_tts_info){.symbols = s->symbols, .frames = s->frames, .check = s->check, .lasts = s->lasts, .lf0 = s->lf0};
    memcpy(info->us, s->us, sizeof(info->us));
}

/* ================================================================ the sound */

/* Values at .. at + n - 1 (both even) of normally distributed noise that any part of can be made alone. */
static void gaussian(uint32_t seed, uint32_t at, int n, float *to)
{
    u4 k = {at + 1, at + 3, at + 5, at + 7};
    u4 base = (u4){seed, seed, seed, seed} + 0x9E3779B9u;
    for (int i = 0; i < n; i += 8, k += 8) {
        v4 u[2];
        for (int j = 0; j < 2; j++) {
            u4 s = base + 0x6D2B79F5u * (k + (uint32_t)j), z = (s ^ (s >> 15)) * (s | 1);
            z ^= z + (z ^ (z >> 7)) * (z | 61);
            u[j] = __builtin_convertvector((i4)((z ^ (z >> 14)) >> 8), v4) * all(1.0f / 16777216.0f);
        }
        v4 r = root(all(-2.0f) * log4(all(1.0f) - u[0])), sin, cos;
        sincos4(all(6.28318531f) * u[1], &sin, &cos);
        v4 a = r * cos, b = r * sin, lo = __builtin_shufflevector(a, b, 0, 4, 1, 5), hi = __builtin_shufflevector(a, b, 2, 6, 3, 7);
        float last[8];
        float *out = i + 8 <= n ? to + i : last;
        store(out, lo);
        store(out + 4, hi);
        if (out == last)
            memcpy(to + i, last, (size_t)(n - i) * 4);
    }
}

/* Pulses of a frame, each with all its harmonics below 0.47 of the sample rate, the highest one faded. */
static void pulses(const cz_tts_speech *s, int f, float *to)
{
    float hz[HOP], cycle[HOP];
    double sum = 0.0;
    frequencies(s->lf0[f], s->lf0[f + 1], hz);
    for (int i = 0; i < HOP; i++) {
        sum += (double)hz[i];
        cycle[i] = (float)(sum * (1.0 / CZ_TTS_RATE));
    }
    for (int i = 0; i < HOP; i += 4) {
        v4 c = load(cycle + i) + all(s->start[f]);
        v4 angle = all(6.28318531f) * (c - down(c));
        v4 count = most(all(0.47f * CZ_TTS_RATE) / load(hz + i), all(1.0f)), whole = down(count);
        v4 below, top, unused, faded;
        sincos4(all(0.5f) * angle, &below, &unused);
        sincos4((whole + all(0.5f)) * angle, &top, &unused);
        sincos4((whole + all(1.0f)) * angle, &unused, &faded);
        below += below;
        i4 tiny = absolute(below) < all(1e-6f);
        v4 core = pick(tiny, whole, top / pick(tiny, all(1.0f), below) - all(0.5f));
        store(to + i, fma4(count - whole, faded, core) * root(all(2.0f) / count));
    }
}

typedef struct {
    float source[(BLOCK_FRAMES + 4) * HOP];
    float sum[CZ_TTS_BLOCK + 3 * MAX_FFT];
    float white[(BLOCK_FRAMES * 2 + 4 + 2 * SMOOTH) * BINS + 8];
    float phase[2][BINS + 3];
    float out[CZ_TTS_BLOCK];
    float re[MAX_FFT], im[MAX_FFT], cr[MAX_FFT], ci[MAX_FFT], spare[2][MAX_FFT];
} voice_scratch;

typedef struct {
    const cz_tts_speech *s;
    int at;
    int16_t *pcm;
    voice_scratch *core;
} render;

/* The transforms of two real signals from that of both as one complex: bins k .. k + 3 of the first (a) and the second (b) */
INLINE void apart(const float *re, const float *im, int n, int k, v4 a[2], v4 b[2])
{
    v4 r = load(re + k), i = load(im + k), mr = backwards(load(re + n - k - 3)), mi = backwards(load(im + n - k - 3)), h = all(0.5f);
    a[0] = (r + mr) * h, a[1] = (i - mi) * h;
    b[0] = (i + mi) * h, b[1] = (mr - r) * h;
}

/* re, im: two windowed pieces of the source; cr, ci: their cepstra.  -> re, im: the pieces through the filters e^FFT(cepstrum)
 * (im with the wrong sign).  phase: added to the filters' */
static void filter(const fft *f, voice_scratch *w, bool phase)
{
    int n = f->n, half = n / 2;
    float *re = w->re, *im = w->im;
    fft_run(f, re, im, w->spare[0], w->spare[1]);
    fft_run(f, w->cr, w->ci, w->spare[0], w->spare[1]);
    /* bin 0 has no imaginary part, nor has the last one, half */
    float zero[2] = {re[0] * exp1(clamp(w->cr[0], -14.0f, 6.0f)), im[0] * exp1(clamp(w->ci[0], -14.0f, 6.0f))};
    for (int k = 1; k < half; k += 4) {
        v4 x[2][2], c[2][2], o[2][2];
        apart(re, im, n, k, x[0], x[1]);
        apart(w->cr, w->ci, n, k, c[0], c[1]);
        for (int j = 0; j < 2; j++) {
            v4 gain = exp4(most(least(c[j][0], all(6.0f)), all(-14.0f))), sin, cos;
            sincos4(phase ? c[j][1] + load(w->phase[j] + k) : c[j][1], &sin, &cos);
            sin *= gain, cos *= gain;
            o[j][0] = fma4(-x[j][1], sin, x[j][0] * cos);
            o[j][1] = fma4(x[j][1], cos, x[j][0] * sin);
            if (k + 4 > half)
                o[j][1] = (v4)((i4)o[j][1] & (i4){-1, -1, -1, 0});
        }
        store(re + k, o[0][0] - o[1][1]);
        store(im + k, -o[0][1] - o[1][0]);
        store(re + n - k - 3, backwards(o[0][0] + o[1][1]));
        store(im + n - k - 3, backwards(o[0][1] - o[1][0]));
    }
    re[0] = zero[0];
    im[0] = -zero[1];
    fft_run(f, re, im, w->spare[0], w->spare[1]);
}

/* w->source[0] is the sample first * hop - n / 2 of the source.  Adds the windows first .. last (centred on sample
 * number * hop) to w->sum, whose first value is that same sample. */
static void windows(const cz_tts_speech *s, const fft *f, int hop, int first, int last, voice_scratch *w, bool pulse, float depth)
{
    int n = f->n, per = HOP / hop, end = per * s->frames - 1;
    memset(w->sum, 0, sizeof(w->sum));
    for (int at = first; at <= last; at += 2) {
        const float *a = w->source + (at - first) * hop, *b = a + hop;
        memset(w->cr, 0, (size_t)n * 4);
        memset(w->ci, 0, (size_t)n * 4);
        for (int i = 0; i < n; i += 4) {
            v4 by = load(f->window + i);
            store(w->re + i, load(a + i) * by);
            store(w->im + i, at < last ? load(b + i) * by : all(0.0f));
        }
        for (int j = 0; j < 2; j++) {
            if (at + j > last) { /* an odd number of windows: the last one has no partner */
                memset(w->phase[j], 0, sizeof(w->phase[j]));
                break;
            }
            float *c = j ? w->ci : w->cr;
            int sub = at + j < 0 ? 0 : at + j < end ? at + j : end, here = sub / per;
            if (pulse) {
                int next = (sub + 1) / per < s->frames ? (sub + 1) / per : s->frames - 1;
                const float *x = s->pulse + (size_t)here * PULSE_OUT, *y = s->pulse + (size_t)next * PULSE_OUT;
                for (int i = 0; i < CAUSAL; i++)
                    c[i] = (x[i] + y[i]) * (i ? 2.0f / (float)(4 + i) : 1.0f);
                for (int i = 0; i < ANTI; i++)
                    c[n - 1 - i] = (x[CAUSAL + i] + y[CAUSAL + i]) * (2.0f / (float)(5 + i));
                c[0] += x[CAUSAL + ANTI + sub % per];
                if (depth > 0.0f) { /* noise smoothed over 5 windows, from nothing at 500 Hz to all of it at 2000 */
                    static const float hann[2 * SMOOTH + 1] = {0.116985964f, 0.379851039f, 0.590652462f, 0.590652462f, 0.379851039f};
                    const float *white = w->white + (first * BINS & 1) + (at + j - first) * BINS;
                    v4 bin = {0, 1, 2, 3};
                    for (int k = 0; k < BINS; k += 4, bin += all(4.0f)) {
                        v4 sum = all(0.0f), ramp = least(most((bin * all(46.875f) - all(500.0f)) * all(1.0f / 1500.0f), all(0.0f)), all(1.0f));
                        for (int i = 0; i <= 2 * SMOOTH; i++)
                            sum = fma4(load(white + i * BINS + k), all(hann[i]), sum);
                        store(w->phase[j] + k, sum * ramp * all(depth));
                    }
                }
            } else {
                const float *x = s->noise + (size_t)here * NOISE_OUT;
                for (int i = 0; i < NOISE; i++)
                    c[i] = x[i] * (i ? 4.0f / (float)(4 + i) : 2.0f);
                c[0] += x[NOISE + sub % per];
            }
        }
        filter(f, w, pulse && depth > 0.0f);
        float *to = w->sum + (at - first) * hop;
        for (int i = 0; i < n; i += 4)
            store(to + i, fma4(load(w->re + i), load(f->share + i), load(to + i)));
        if (at < last)
            for (int i = 0; i < n; i += 4)
                store(to + hop + i, fma4(-load(w->im + i), load(f->share + i), load(to + hop + i)));
    }
}

static float rise(float x) { return x <= 0.0f ? 0.0f : x >= 1.0f ? 1.0f : 0.5f - 0.5f * cos1(3.14159265f * x); }

static void item_block(void *arg, int i, int core)
{
    render *r = arg;
    const cz_tts_speech *s = r->s;
    voice_scratch *w = &r->core[core];
    int f0 = (r->at + i) * BLOCK_FRAMES, frames = s->frames - f0 < BLOCK_FRAMES ? s->frames - f0 : BLOCK_FRAMES;
    int s0 = f0 * HOP, n = frames * HOP, total = s->frames * HOP;
    float *out = w->out;
    /* Pulses: windows of 512 every 128 samples.  The first that reaches into the block is centred 128 before it: its
     * samples start 384 before the block, in the middle of frame f0 - 2. */
    float *src = w->source;
    int first = s0 / 128 - 1, last = (s0 + n) / 128 + 1;
    float part[HOP];
    memset(src, 0, sizeof(w->source));
    for (int f = f0 - 2; f < f0 + frames + 2; f++) {
        if (f < 0 || f >= s->frames)
            continue;
        pulses(s, f, part);
        int to = (f - (f0 - 2)) * HOP - 128;
        if (to < 0)
            memcpy(src, part + 128, 128 * 4);
        else
            memcpy(src + to, part, HOP * 4);
    }
    float depth = s->t->phase[s->voice];
    if (depth > 0.0f) {
        /* the row of window `first`, of 257 values; the window before a sentence's first has none */
        uint32_t row = (uint32_t)(first < 0 ? 0 : first) * BINS;
        int skip = first < 0 ? BINS : 0, count = (last - first + 1 + 2 * SMOOTH) * BINS - skip;
        memset(w->white, 0, (BINS + 1) * 4);
        gaussian(s->seed + 104729u, row & ~1u, (count + (int)(row & 1) + 1) & ~1, w->white + skip + (first < 0 ? 1 : 0));
    }
    windows(s, &s->t->fft512, 128, first, last, w, true, depth);
    memcpy(out, w->sum + 384, (size_t)n * 4);
    /* Noise: windows of 256 every 64 samples, from 192 before the block. */
    int from = s0 - 192, to = s0 + n + 192;
    memset(src, 0, sizeof(w->source));
    if (from < 0)
        gaussian(s->seed, 0, (to < total ? to : total), src - from);
    else
        gaussian(s->seed, (uint32_t)from, (to < total ? to : total) - from, src);
    windows(s, &s->t->fft256, 64, s0 / 64 - 1, (s0 + n) / 64 + 1, w, false, 0.0f);
    /* together, silent at both ends */
    float a = (float)(s->lead * HOP) * 0.25f, b = (float)(s->trail * HOP) * 0.25f;
    int16_t *pcm = r->pcm + (size_t)i * CZ_TTS_BLOCK;
    for (int k = 0; k < n; k++) {
        float at = (float)(s0 + k), v = out[k] + w->sum[192 + k];
        if (at < 2.0f * a)
            v *= rise((at - a) / a);
        if ((float)total - at < 2.0f * b)
            v *= rise(((float)total - at - b) / b);
        pcm[k] = (int16_t)clamp(v * (LEVEL * 32767.0f), -32767.0f, 32767.0f);
    }
}

int cz_tts_render(const cz_tts_speech *s, const cz_nn_env *env, int at, int n, int16_t *pcm)
{
    int blocks = cz_tts_blocks(s);
    if (at < 0 || n < 0 || at > blocks)
        return CZ_TTS_EINVAL;
    n = n < blocks - at ? n : blocks - at;
    if (!n)
        return 0;
    int cores = cores_of(env);
    void *mem = malloc((size_t)cores * sizeof(voice_scratch) + 64);
    if (!mem)
        return CZ_TTS_ENOMEM;
    render r = {s, at, pcm, (voice_scratch *)(((uintptr_t)mem + 63) & ~(uintptr_t)63)};
    bool ok = cz_nn_run(env, n, item_block, &r);
    free(mem);
    int end = (at + n) * CZ_TTS_BLOCK, total = cz_tts_samples(s);
    return ok ? (end < total ? end : total) - at * CZ_TTS_BLOCK : CZ_TTS_ECANCELED;
}
