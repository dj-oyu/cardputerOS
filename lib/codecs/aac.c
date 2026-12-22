/* AAC-LC decoder (ISO/IEC 14496-3 subpart 4, the GA "low complexity" profile).
 *
 * Written for CardputerOS from the standard: raw_data_block() with SCE, CPE,
 * LFE, DSE, PCE, FIL and END elements; section data, scalefactors, pulse data,
 * TNS, the eleven spectrum codebooks with escapes, perceptual noise
 * substitution, M/S and intensity stereo; the filterbank is an IMDCT of 2048 /
 * 256 points (a DCT-IV through an N/8-point complex FFT) with sine and KBD
 * windows and the four window sequences.
 *
 * Not decoded: coupling channel elements (CCE: a block with one is muted),
 * the Main / SSR / LTP object types, 960-sample frames, and SBR / PS: HE-AAC
 * plays its AAC-LC core (half the sample rate, no high band).
 *
 * Output is 16-bit mono or stereo.  More channels are mixed down: the first
 * channel pair is the front, a single channel (centre) and the other pairs
 * (surround) go to both sides at -3 dB, the LFE is dropped, and the mix is
 * scaled so it cannot clip more than the front alone would.
 *
 * The tables come from tools/aac_tables.py (lib/codecs/aac_tables.c). */
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "aac_priv.h"

#define MAX_SLOTS    8                  /* channels kept (an 8-channel stream: 7.1) */
#define MAX_SFB      51
#define ZERO_HCB     0
#define ESC_HCB      11
#define NOISE_HCB    13
#define INTENSITY2   14
#define INTENSITY    15
#define ONLY_LONG    0
#define LONG_START   1
#define EIGHT_SHORT  2
#define LONG_STOP    3
#define POW43_MAX    8207               /* 8191 + the largest pulse amplitude (15) + 1 */

enum { EL_SCE, EL_CPE, EL_CCE, EL_LFE, EL_DSE, EL_PCE, EL_FIL, EL_END };

static const int rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050,
                               16000, 12000, 11025, 8000, 7350 };
static const u8 tns_max_bands_long[13] = { 31, 31, 34, 40, 42, 51, 46, 46, 42, 42, 42, 39, 39 };
static const u8 tns_max_bands_short[13] = { 9, 9, 10, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14 };

/* Table 4.95: dimension, unsigned, largest absolute value */
static const struct { u8 dim, uns, lav; } cbinfo[12] = {
    { 0, 0, 0 }, { 4, 0, 1 }, { 4, 0, 1 }, { 4, 1, 2 }, { 4, 1, 2 }, { 2, 0, 4 }, { 2, 0, 4 },
    { 2, 1, 7 }, { 2, 1, 7 }, { 2, 1, 12 }, { 2, 1, 12 }, { 2, 1, 16 },
};

/* ---- shared tables, built once --------------------------------------------- */
typedef struct { float re, im; } cpx_t;

static struct {
    bool ready;
    float pow43[POW43_MAX];
    float pow2sf[256];                  /* 2^((sf - 100) / 4) */
    float sine_long[1024], sine_short[128], kbd_long[1024], kbd_short[128];
    cpx_t tw512[256], tw64[32];         /* FFT twiddles e^(-2 pi i k / n) */
    cpx_t pre_long[512], pre_short[64]; /* DCT-IV twiddles e^(-i pi (k + 1/8) / M) */
} T;

static double bessel_i0(double x)
{
    double sum = 1, term = 1, q = x * x / 4;
    for (int k = 1; k < 60; k++) {
        term *= q / ((double)k * k);
        sum += term;
        if (term < sum * 1e-17)
            break;
    }
    return sum;
}

/* rising half (n samples) of a KBD window of length 2n (14496-3 4.6.11.3.2) */
static void kbd(float *w, int n, double alpha)
{
    double acc[1024], sum = 0;
    for (int p = 0; p <= n; p++) {
        double r = (p - n / 2) / (n / 2.0);
        double v = bessel_i0(M_PI * alpha * sqrt(1.0 - r * r > 0 ? 1.0 - r * r : 0));
        sum += v;
        if (p < n)
            acc[p] = sum;
    }
    for (int p = 0; p < n; p++)
        w[p] = (float)sqrt(acc[p] / sum);
}

static void tables_init(void)
{
    if (T.ready)
        return;
    for (int i = 0; i < POW43_MAX; i++)
        T.pow43[i] = (float)pow((double)i, 4.0 / 3.0);
    for (int i = 0; i < 256; i++)
        T.pow2sf[i] = (float)pow(2.0, (i - 100) / 4.0);
    for (int i = 0; i < 1024; i++)
        T.sine_long[i] = (float)sin(M_PI / 2048 * (i + 0.5));
    for (int i = 0; i < 128; i++)
        T.sine_short[i] = (float)sin(M_PI / 256 * (i + 0.5));
    kbd(T.kbd_long, 1024, 4);
    kbd(T.kbd_short, 128, 6);
    for (int k = 0; k < 256; k++)
        T.tw512[k] = (cpx_t){ (float)cos(2 * M_PI * k / 512), (float)-sin(2 * M_PI * k / 512) };
    for (int k = 0; k < 32; k++)
        T.tw64[k] = (cpx_t){ (float)cos(2 * M_PI * k / 64), (float)-sin(2 * M_PI * k / 64) };
    for (int k = 0; k < 512; k++)
        T.pre_long[k] = (cpx_t){ (float)cos(M_PI * (k + 0.125) / 1024), (float)-sin(M_PI * (k + 0.125) / 1024) };
    for (int k = 0; k < 64; k++)
        T.pre_short[k] = (cpx_t){ (float)cos(M_PI * (k + 0.125) / 128), (float)-sin(M_PI * (k + 0.125) / 128) };
    T.ready = true;
}

/* ---- filterbank --------------------------------------------------------------- */
/* in-place forward complex FFT of n points (radix 2), tw = e^(-2 pi i k / n), k < n/2 */
static void fft(cpx_t *z, int n, const cpx_t *tw)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j |= bit;
        if (i < j) {
            cpx_t t = z[i];
            z[i] = z[j];
            z[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1, step = n / len;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; k++) {
                cpx_t w = tw[k * step], b = z[i + k + half];
                float re = b.re * w.re - b.im * w.im, im = b.re * w.im + b.im * w.re;
                z[i + k + half].re = z[i + k].re - re;
                z[i + k + half].im = z[i + k].im - im;
                z[i + k].re += re;
                z[i + k].im += im;
            }
        }
    }
}

/* y[0..2M) = (2/N) sum_k X[k] cos(2 pi / N (n + n0)(k + 1/2)), N = 2M, n0 = M/2 + 1/2
 * (the IMDCT of 14496-3 4.6.11.3.1), through the DCT-IV u of X:
 *   u[2j] = Re c[j], u[M-1-2j] = -Im c[j],
 *   c[j]  = e^(-i pi (j+1/8)/M) FFT_{M/2}( (X[2p] + i X[M-1-2p]) e^(-i pi (p+1/8)/M) )[j]
 * and y[n] = u[n + M/2] (n < M/2), -u[3M/2 - 1 - n] (n < 3M/2), -u[n - 3M/2]. */
static void dct4(const float *X, float *u, int M, float scale, cpx_t *z)
{
    int L = M / 2;
    const cpx_t *pre = M == 1024 ? T.pre_long : T.pre_short;
    const cpx_t *tw = M == 1024 ? T.tw512 : T.tw64;
    for (int p = 0; p < L; p++) {
        float a = X[2 * p], b = X[M - 1 - 2 * p];
        z[p].re = a * pre[p].re - b * pre[p].im;
        z[p].im = a * pre[p].im + b * pre[p].re;
    }
    fft(z, L, tw);
    for (int j = 0; j < L; j++) {
        float re = z[j].re * pre[j].re - z[j].im * pre[j].im;
        float im = z[j].re * pre[j].im + z[j].im * pre[j].re;
        u[2 * j] = re * scale;
        u[M - 1 - 2 * j] = -im * scale;
    }
}

void czc_aac_dct4_init(void) { tables_init(); }
const float *czc_aac_sine(int M) { return M == 1024 ? T.sine_long : T.sine_short; }
void czc_aac_dct4(const float *X, float *u, int M, float scale, float *tmp) { dct4(X, u, M, scale, (cpx_t *)tmp); }

static void imdct(const float *X, float *y, int M, cpx_t *z, float *u)
{
    dct4(X, u, M, 2.0f / (2 * M), z);
    int h = M / 2;
    for (int n = 0; n < h; n++)
        y[n] = u[n + h];
    for (int n = h; n < 3 * h; n++)
        y[n] = -u[3 * h - 1 - n];
    for (int n = 3 * h; n < 2 * M; n++)
        y[n] = -u[n - 3 * h];
}

/* ---- bit reader ------------------------------------------------------------------ */
typedef struct {
    const u8 *p;
    int len;            /* bytes */
    int pos;            /* bits */
} bits_t;

static inline u32 show(const bits_t *b, int n)          /* n <= 25 */
{
    int byte = b->pos >> 3;
    u32 v;
    if (byte + 4 <= b->len) {
        v = czc_be32(b->p + byte);
    } else {
        v = 0;
        for (int i = 0; i < 4; i++)
            v = (v << 8) | (byte + i < b->len && byte + i >= 0 ? b->p[byte + i] : 0);
    }
    return n ? (v << (b->pos & 7)) >> (32 - n) : 0;
}

static inline u32 gb(bits_t *b, int n)
{
    u32 v = show(b, n);
    b->pos += n;
    return v;
}

static inline bool overrun(const bits_t *b) { return b->pos > b->len * 8; }

static inline int huff(bits_t *b, const u32 *t)
{
    int nb = 8;
    u32 e = t[show(b, 8)];
    while (e & 0x80000000u) {
        b->pos += nb;
        nb = (int)((e >> 16) & 0x7F);
        e = t[(e & 0xFFFF) + show(b, nb)];
    }
    b->pos += (int)((e >> 16) & 0xFF);
    return (int)(e & 0xFFFF);
}

/* ---- syntax ---------------------------------------------------------------------- */
typedef struct {
    u8  n_filt;
    u8  length[4], order[4], dir[4];
    float coef[4][20];
} tns_win_t;

typedef struct {
    /* ics_info */
    int seq, shape, max_sfb, num_windows, num_groups;
    u8  group_len[8];
    int num_swb;
    const u16 *swb;
    /* per group and band */
    u8  cb[8][MAX_SFB];
    int sf[8][MAX_SFB];             /* scalefactor, noise energy or intensity position */
    /* tools */
    bool pulse;
    int  pulse_n, pulse_start, pulse_off[4], pulse_amp[4];
    bool tns;
    tns_win_t tw[8];
} ics_t;

typedef struct {
    float overlap[1024];
    u8    prev_shape;
} slot_t;

struct czc_aac {
    czc_aac_cfg_t cfg;
    int   out_ch;
    u32   rnd;
    slot_t slot[MAX_SLOTS];
    ics_t ics[2];
    int   q[1024];                  /* quantized values of one channel */
    float spec[2][1024];
    float win[2048];                /* windowed IMDCT output */
    float y[2048], u[1024];
    cpx_t z[512];
    float mix[2][1024];
    u8    ms[8][MAX_SFB];           /* ms_used of the current pair */
};

int czc_aac_rate(int sf_index)
{
    return sf_index >= 0 && sf_index < 13 ? rates[sf_index] : 0;
}

static int rate_index(int rate)
{
    int best = 0;
    for (int i = 1; i < 13; i++)
        if (abs(rates[i] - rate) < abs(rates[best] - rate))
            best = i;
    return best;
}

/* program_config_element(): the number of channels; b is after the element id */
static int parse_pce(bits_t *b, int *sf_index)
{
    gb(b, 4);                                  /* element_instance_tag */
    gb(b, 2);                                  /* object_type */
    int sfi = (int)gb(b, 4);
    if (sf_index)
        *sf_index = sfi;
    int nfront = (int)gb(b, 4), nside = (int)gb(b, 4), nback = (int)gb(b, 4);
    int nlfe = (int)gb(b, 2), nassoc = (int)gb(b, 3), ncc = (int)gb(b, 4);
    if (gb(b, 1))
        gb(b, 4);                              /* mono mixdown */
    if (gb(b, 1))
        gb(b, 4);                              /* stereo mixdown */
    if (gb(b, 1))
        gb(b, 3);                              /* matrix mixdown */
    int ch = 0;
    for (int i = 0; i < nfront + nside + nback; i++)
        ch += gb(b, 1) ? 2 : 1, gb(b, 4);
    ch += nlfe;
    b->pos += 4 * nlfe + 4 * nassoc + 5 * ncc;
    b->pos = (b->pos + 7) & ~7;                /* byte_alignment, relative to the block start */
    int comment = (int)gb(b, 8);
    b->pos += 8 * comment;
    return ch;
}

int czc_aac_parse_asc(const u8 *p, int len, czc_aac_cfg_t *cfg)
{
    bits_t b = { p, len, 0 };
    memset(cfg, 0, sizeof(*cfg));
    int aot = (int)gb(&b, 5);
    if (aot == 31)
        aot = 32 + (int)gb(&b, 6);
    int sfi = (int)gb(&b, 4);
    int rate = sfi == 15 ? (int)gb(&b, 24) : czc_aac_rate(sfi);
    if (sfi == 15)
        sfi = rate_index(rate);
    int chcfg = (int)gb(&b, 4);
    if (aot == 5 || aot == 29) {               /* HE-AAC (v2): the LC core follows */
        cfg->sbr = true;
        int esfi = (int)gb(&b, 4);
        if (esfi == 15)
            gb(&b, 24);
        aot = (int)gb(&b, 5);
        if (aot == 31)
            aot = 32 + (int)gb(&b, 6);
    }
    if (aot != 2 || overrun(&b) || sfi > 12 || rate <= 0)
        return aot != 2 ? -CZ_ENOSYS : -CZ_EINVAL;
    /* GASpecificConfig */
    if (gb(&b, 1))
        return -CZ_ENOSYS;                     /* 960-sample frames */
    if (gb(&b, 1))
        gb(&b, 14);                            /* dependsOnCoreCoder: coreCoderDelay */
    gb(&b, 1);                                 /* extensionFlag (0 for LC) */
    cfg->aot = aot;
    cfg->sf_index = sfi;
    cfg->rate = rate;
    cfg->channel_config = chcfg;
    if (chcfg == 0) {
        cfg->channels = parse_pce(&b, NULL);
    } else {
        static const u8 chans[16] = { 0, 1, 2, 3, 4, 5, 6, 8, 0, 0, 0, 7, 8, 0, 8, 0 };
        cfg->channels = chans[chcfg];
    }
    if (overrun(&b) || cfg->channels <= 0)
        return -CZ_EINVAL;
    return 0;
}

static int ics_info(bits_t *b, czc_aac_t *a, ics_t *s)
{
    int sfi = a->cfg.sf_index;
    gb(b, 1);                                  /* ics_reserved_bit */
    s->seq = (int)gb(b, 2);
    s->shape = (int)gb(b, 1);
    if (s->seq == EIGHT_SHORT) {
        s->max_sfb = (int)gb(b, 4);
        int grouping = (int)gb(b, 7);
        s->num_windows = 8;
        s->num_groups = 1;
        s->group_len[0] = 1;
        for (int i = 0; i < 7; i++) {
            if (grouping & (0x40 >> i)) {
                s->group_len[s->num_groups - 1]++;
            } else {
                s->group_len[s->num_groups++] = 1;
            }
        }
        s->num_swb = czc_aac_num_swb_short[sfi];
        s->swb = czc_aac_swb_short[sfi];
    } else {
        s->max_sfb = (int)gb(b, 6);
        if (gb(b, 1))
            return -CZ_ENOSYS;                 /* predictor_data_present: AAC Main / LTP */
        s->num_windows = 1;
        s->num_groups = 1;
        s->group_len[0] = 1;
        s->num_swb = czc_aac_num_swb_long[sfi];
        s->swb = czc_aac_swb_long[sfi];
    }
    return s->max_sfb > s->num_swb ? -CZ_EINVAL : 0;
}

static int section_data(bits_t *b, ics_t *s)
{
    int bits = s->seq == EIGHT_SHORT ? 3 : 5, esc = (1 << bits) - 1;
    for (int g = 0; g < s->num_groups; g++) {
        int k = 0;
        while (k < s->max_sfb) {
            int cb = (int)gb(b, 4), len = 0, inc;
            if (cb == 12)
                return -CZ_EINVAL;             /* reserved */
            do {
                inc = (int)gb(b, bits);
                len += inc;
            } while (inc == esc && !overrun(b));
            if (k + len > s->max_sfb || overrun(b))
                return -CZ_EINVAL;
            for (int i = 0; i < len; i++)
                s->cb[g][k + i] = (u8)cb;
            k += len;
        }
        for (; k < MAX_SFB; k++)
            s->cb[g][k] = ZERO_HCB;
    }
    return 0;
}

static int scale_factors(bits_t *b, ics_t *s, int global_gain)
{
    int sf = global_gain, is_pos = 0, noise = global_gain - 90;
    bool noise_first = true;
    for (int g = 0; g < s->num_groups; g++) {
        for (int i = 0; i < s->max_sfb; i++) {
            int cb = s->cb[g][i];
            if (cb == ZERO_HCB) {
                s->sf[g][i] = 0;
            } else if (cb == INTENSITY || cb == INTENSITY2) {
                is_pos += huff(b, czc_aac_hcb_sf) - 60;
                s->sf[g][i] = is_pos;
            } else if (cb == NOISE_HCB) {
                if (noise_first) {
                    noise_first = false;
                    noise += (int)gb(b, 9) - 256;
                } else {
                    noise += huff(b, czc_aac_hcb_sf) - 60;
                }
                s->sf[g][i] = noise;
            } else {
                sf += huff(b, czc_aac_hcb_sf) - 60;
                if (sf < 0 || sf > 255)
                    return -CZ_EINVAL;
                s->sf[g][i] = sf;
            }
        }
    }
    return overrun(b) ? -CZ_EINVAL : 0;
}

static int tns_data(bits_t *b, ics_t *s)
{
    bool lng = s->seq != EIGHT_SHORT;
    int max_order = lng ? 12 : 7;
    for (int w = 0; w < s->num_windows; w++) {
        tns_win_t *t = &s->tw[w];
        t->n_filt = (u8)gb(b, lng ? 2 : 1);
        if (!t->n_filt)
            continue;
        int res = (int)gb(b, 1) + 3;           /* coef_res: 3 or 4 bits */
        for (int f = 0; f < t->n_filt; f++) {
            t->length[f] = (u8)gb(b, lng ? 6 : 4);
            int order = (int)gb(b, lng ? 5 : 3);
            if (order > max_order)
                return -CZ_EINVAL;
            t->order[f] = (u8)order;
            if (!order)
                continue;
            t->dir[f] = (u8)gb(b, 1);
            int bits = res - (int)gb(b, 1);    /* coef_compress */
            float iq = (float)(((1 << (res - 1)) - 0.5) / (M_PI / 2));
            float iqm = (float)(((1 << (res - 1)) + 0.5) / (M_PI / 2));
            for (int i = 0; i < order; i++) {
                int c = (int)gb(b, bits);
                if (c & (1 << (bits - 1)))
                    c -= 1 << bits;            /* sign extension */
                t->coef[f][i] = sinf((float)c / (c >= 0 ? iq : iqm));
            }
        }
    }
    return 0;
}

/* spectral_data() into a->q (window w at w * 128) */
static int spectral_data(bits_t *b, czc_aac_t *a, ics_t *s)
{
    int *q = a->q;
    memset(q, 0, sizeof(a->q));
    int win = 0;
    for (int g = 0; g < s->num_groups; g++) {
        for (int i = 0; i < s->max_sfb; i++) {
            int cb = s->cb[g][i];
            if (cb == ZERO_HCB || cb >= NOISE_HCB)
                continue;
            const u32 *t = czc_aac_hcb[cb];
            int dim = cbinfo[cb].dim, uns = cbinfo[cb].uns, lav = cbinfo[cb].lav;
            int mod = uns ? lav + 1 : 2 * lav + 1, off = uns ? 0 : lav;
            for (int w = win; w < win + s->group_len[g]; w++) {
                int *o = q + w * 128;
                for (int k = s->swb[i]; k < s->swb[i + 1]; k += dim) {
                    int idx = huff(b, t), v[4];
                    if (dim == 4) {
                        v[0] = idx / (mod * mod * mod) - off;
                        v[1] = (idx / (mod * mod)) % mod - off;
                        v[2] = (idx / mod) % mod - off;
                        v[3] = idx % mod - off;
                    } else {
                        v[0] = idx / mod - off;
                        v[1] = idx % mod - off;
                    }
                    if (uns)
                        for (int j = 0; j < dim; j++)
                            if (v[j] && gb(b, 1))
                                v[j] = -v[j];
                    if (cb == ESC_HCB) {
                        for (int j = 0; j < 2; j++) {
                            if (v[j] != 16 && v[j] != -16)
                                continue;
                            int n = 0;
                            while (gb(b, 1)) {
                                if (++n > 8)
                                    return -CZ_EINVAL;
                            }
                            int e = (1 << (n + 4)) + (int)gb(b, n + 4);
                            v[j] = v[j] < 0 ? -e : e;
                        }
                    }
                    for (int j = 0; j < dim; j++)
                        o[k + j] = v[j];
                }
                if (overrun(b))
                    return -CZ_EINVAL;
            }
        }
        win += s->group_len[g];
    }
    return 0;
}

/* individual_channel_stream(): decode into spec (dequantized, noise filled) */
static int ics(bits_t *b, czc_aac_t *a, ics_t *s, bool common, float *spec)
{
    int global_gain = (int)gb(b, 8);
    int r;
    if (!common && (r = ics_info(b, a, s)) < 0)
        return r;
    if ((r = section_data(b, s)) < 0 || (r = scale_factors(b, s, global_gain)) < 0)
        return r;
    s->pulse = gb(b, 1);
    if (s->pulse) {
        if (s->seq == EIGHT_SHORT)
            return -CZ_EINVAL;
        s->pulse_n = (int)gb(b, 2) + 1;
        s->pulse_start = (int)gb(b, 6);
        for (int i = 0; i < s->pulse_n; i++) {
            s->pulse_off[i] = (int)gb(b, 5);
            s->pulse_amp[i] = (int)gb(b, 4);
        }
    }
    s->tns = gb(b, 1);
    if (s->tns && (r = tns_data(b, s)) < 0)
        return r;
    if (gb(b, 1))
        return -CZ_ENOSYS;                     /* gain_control_data: AAC SSR */
    if ((r = spectral_data(b, a, s)) < 0)
        return r;
    int *q = a->q;
    if (s->pulse) {
        if (s->pulse_start >= s->num_swb)
            return -CZ_EINVAL;
        int k = s->swb[s->pulse_start];
        for (int i = 0; i < s->pulse_n; i++) {
            k += s->pulse_off[i];
            if (k >= 1024)
                return -CZ_EINVAL;
            q[k] += q[k] > 0 ? s->pulse_amp[i] : -s->pulse_amp[i];
        }
    }
    /* dequantization and noise substitution */
    memset(spec, 0, 1024 * sizeof(float));
    int win = 0;
    for (int g = 0; g < s->num_groups; g++) {
        for (int w = win; w < win + s->group_len[g]; w++) {
            const int *qw = q + w * 128;
            float *o = spec + w * 128;
            for (int i = 0; i < s->max_sfb; i++) {
                int cb = s->cb[g][i], lo = s->swb[i], hi = s->swb[i + 1];
                if (cb == NOISE_HCB) {
                    float e = 0;
                    for (int k = lo; k < hi; k++) {
                        a->rnd = a->rnd * 1664525u + 1013904223u;
                        o[k] = (float)(i32)a->rnd;
                        e += o[k] * o[k];
                    }
                    float sc = exp2f(0.25f * (float)s->sf[g][i]) / sqrtf(e > 0 ? e : 1);
                    for (int k = lo; k < hi; k++)
                        o[k] *= sc;
                } else if (cb != ZERO_HCB && cb < NOISE_HCB) {
                    float gain = T.pow2sf[s->sf[g][i]];
                    for (int k = lo; k < hi; k++) {
                        int v = qw[k], m = v < 0 ? -v : v;
                        if (m >= POW43_MAX)
                            return -CZ_EINVAL;
                        o[k] = v < 0 ? -T.pow43[m] * gain : T.pow43[m] * gain;
                    }
                }
            }
        }
        win += s->group_len[g];
    }
    return 0;
}

static void apply_tns(czc_aac_t *a, const ics_t *s, float *spec)
{
    if (!s->tns)
        return;
    bool lng = s->seq != EIGHT_SHORT;
    int mb = (lng ? tns_max_bands_long : tns_max_bands_short)[a->cfg.sf_index];
    int lim = s->max_sfb < mb ? s->max_sfb : mb;
    for (int w = 0; w < s->num_windows; w++) {
        const tns_win_t *t = &s->tw[w];
        float *x = spec + w * 128;
        int bottom = s->num_swb;
        for (int f = 0; f < t->n_filt; f++) {
            int top = bottom;
            bottom = top - t->length[f] > 0 ? top - t->length[f] : 0;
            int order = t->order[f];
            if (!order)
                continue;
            /* reflection coefficients to the LPC a[1..order] */
            float lpc[21] = { 1 }, tmp[21];
            for (int m = 1; m <= order; m++) {
                for (int i = 1; i < m; i++)
                    tmp[i] = lpc[i] + t->coef[f][m - 1] * lpc[m - i];
                for (int i = 1; i < m; i++)
                    lpc[i] = tmp[i];
                lpc[m] = t->coef[f][m - 1];
            }
            int start = s->swb[bottom < lim ? bottom : lim], end = s->swb[top < lim ? top : lim];
            int size = end - start, inc = 1;
            if (size <= 0)
                continue;
            if (t->dir[f]) {
                inc = -1;
                start = end - 1;
            }
            for (int m = 0, pos = start; m < size; m++, pos += inc) {
                float y = x[pos];
                for (int i = 1; i <= order && i <= m; i++)
                    y -= lpc[i] * x[pos - i * inc];
                x[pos] = y;
            }
        }
    }
}

static void ms_stereo(const ics_t *s, int mask_present, u8 ms[8][MAX_SFB], const ics_t *r,
                      float *l, float *rr)
{
    int win = 0;
    for (int g = 0; g < s->num_groups; g++) {
        for (int i = 0; i < s->max_sfb; i++) {
            if (!(mask_present == 2 || ms[g][i]) || s->cb[g][i] >= NOISE_HCB || r->cb[g][i] >= NOISE_HCB)
                continue;
            for (int w = win; w < win + s->group_len[g]; w++)
                for (int k = s->swb[i] + w * 128; k < s->swb[i + 1] + w * 128; k++) {
                    float m = l[k], d = rr[k];
                    l[k] = m + d;
                    rr[k] = m - d;
                }
        }
        win += s->group_len[g];
    }
}

static void intensity(const ics_t *r, int mask_present, u8 ms[8][MAX_SFB], const float *l, float *rr)
{
    int win = 0;
    for (int g = 0; g < r->num_groups; g++) {
        for (int i = 0; i < r->max_sfb; i++) {
            int cb = r->cb[g][i];
            if (cb != INTENSITY && cb != INTENSITY2)
                continue;
            float c = cb == INTENSITY ? 1.0f : -1.0f;
            if (mask_present == 2 || (mask_present == 1 && ms[g][i]))
                c = -c;                        /* ms_used is all ones for mask 2 */
            float sc = c * exp2f(-0.25f * (float)r->sf[g][i]);
            for (int w = win; w < win + r->group_len[g]; w++)
                for (int k = r->swb[i] + w * 128; k < r->swb[i + 1] + w * 128; k++)
                    rr[k] = l[k] * sc;
        }
        win += r->group_len[g];
    }
}

/* IMDCT, windowing and overlap-add of one channel: 1024 samples into out */
static void filterbank(czc_aac_t *a, const ics_t *s, const float *spec, slot_t *sl, float *out)
{
    const float *lp = sl->prev_shape ? T.kbd_long : T.sine_long;
    const float *sp = sl->prev_shape ? T.kbd_short : T.sine_short;
    const float *lc = s->shape ? T.kbd_long : T.sine_long;
    const float *sc = s->shape ? T.kbd_short : T.sine_short;
    float *w = a->win, *y = a->y;
    if (s->seq == EIGHT_SHORT) {
        memset(w, 0, sizeof(a->win));
        for (int k = 0; k < 8; k++) {
            imdct(spec + k * 128, y, 128, a->z, a->u);
            const float *rise = k == 0 ? sp : sc;
            float *o = w + 448 + 128 * k;
            for (int n = 0; n < 128; n++) {
                o[n] += y[n] * rise[n];
                o[128 + n] += y[128 + n] * sc[127 - n];
            }
        }
    } else {
        imdct(spec, y, 1024, a->z, a->u);
        if (s->seq == LONG_STOP) {
            for (int n = 0; n < 448; n++)
                w[n] = 0;
            for (int n = 0; n < 128; n++)
                w[448 + n] = y[448 + n] * sp[n];
            for (int n = 576; n < 1024; n++)
                w[n] = y[n];
        } else {
            for (int n = 0; n < 1024; n++)
                w[n] = y[n] * lp[n];
        }
        if (s->seq == LONG_START) {
            for (int n = 1024; n < 1472; n++)
                w[n] = y[n];
            for (int n = 0; n < 128; n++)
                w[1472 + n] = y[1472 + n] * sc[127 - n];
            for (int n = 1600; n < 2048; n++)
                w[n] = 0;
        } else {
            for (int n = 0; n < 1024; n++)
                w[1024 + n] = y[1024 + n] * lc[1023 - n];
        }
    }
    for (int n = 0; n < 1024; n++) {
        out[n] = sl->overlap[n] + w[n];
        sl->overlap[n] = w[1024 + n];
    }
    sl->prev_shape = (u8)s->shape;
}

/* ---- public ----------------------------------------------------------------------- */
czc_aac_t *czc_aac_new(const czc_aac_cfg_t *cfg)
{
    tables_init();
    czc_aac_t *a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;
    a->cfg = *cfg;
    a->out_ch = cfg->channels == 1 ? 1 : 2;
    a->rnd = 0x1234567u;
    return a;
}

int czc_aac_out_channels(const czc_aac_t *a) { return a->out_ch; }

void czc_aac_reset(czc_aac_t *a)
{
    a->rnd = 0x1234567u;                       /* noise (PNS) repeats after a seek */
    for (int i = 0; i < MAX_SLOTS; i++) {
        memset(a->slot[i].overlap, 0, sizeof(a->slot[i].overlap));
        a->slot[i].prev_shape = 0;
    }
}

void czc_aac_free(czc_aac_t *a) { free(a); }

/* add channel buffer c with weight wl / wr to the mix */
static void mix_in(czc_aac_t *a, const float *c, float wl, float wr, float *sum)
{
    for (int n = 0; n < 1024; n++) {
        a->mix[0][n] += c[n] * wl;
        a->mix[1][n] += c[n] * wr;
    }
    sum[0] += wl;
    sum[1] += wr;
}

static int decode_block(czc_aac_t *a, bits_t *b)
{
    int slot = 0, npairs = 0;
    float sum[2] = { 0, 0 };
    memset(a->mix, 0, sizeof(a->mix));
    for (;;) {
        int id = (int)gb(b, 3);
        if (overrun(b))
            return -CZ_EINVAL;
        if (id == EL_END)
            break;
        switch (id) {
        case EL_SCE:
        case EL_LFE: {
            gb(b, 4);
            ics_t *s = &a->ics[0];
            int r = ics(b, a, s, false, a->spec[0]);
            if (r < 0)
                return r;
            apply_tns(a, s, a->spec[0]);
            if (slot >= MAX_SLOTS)
                return -CZ_EINVAL;
            float out[1024];
            filterbank(a, s, a->spec[0], &a->slot[slot++], out);
            if (id == EL_LFE)
                break;                         /* not mixed in */
            if (a->out_ch == 1)
                mix_in(a, out, 1, 0, sum);
            else if (a->cfg.channels == 1 || (a->cfg.channels == 2 && !npairs))
                mix_in(a, out, 1, 1, sum);     /* mono stream, or dual mono */
            else
                mix_in(a, out, 0.7071f, 0.7071f, sum);
            break;
        }
        case EL_CPE: {
            gb(b, 4);
            ics_t *l = &a->ics[0], *r = &a->ics[1];
            bool common = gb(b, 1);
            int mask = 0;
            u8 (*ms)[MAX_SFB] = a->ms;
            if (common) {
                int e = ics_info(b, a, l);
                if (e < 0)
                    return e;
                *r = *l;
                mask = (int)gb(b, 2);
                if (mask == 3)
                    return -CZ_EINVAL;
                if (mask == 1) {
                    for (int g = 0; g < l->num_groups; g++)
                        for (int i = 0; i < l->max_sfb; i++)
                            ms[g][i] = (u8)gb(b, 1);
                }
            }
            int e = ics(b, a, l, common, a->spec[0]);
            if (e < 0 || (e = ics(b, a, r, common, a->spec[1])) < 0)
                return e;
            if (common && mask)
                ms_stereo(l, mask, ms, r, a->spec[0], a->spec[1]);
            if (common)
                intensity(r, mask, ms, a->spec[0], a->spec[1]);
            apply_tns(a, l, a->spec[0]);
            apply_tns(a, r, a->spec[1]);
            if (slot + 2 > MAX_SLOTS)
                return -CZ_EINVAL;
            float lo[1024], ro[1024];
            filterbank(a, l, a->spec[0], &a->slot[slot++], lo);
            filterbank(a, r, a->spec[1], &a->slot[slot++], ro);
            if (a->out_ch == 1) {
                mix_in(a, lo, 0.5f, 0, sum);
                mix_in(a, ro, 0.5f, 0, sum);
            } else {
                float g = npairs ? 0.7071f : 1.0f;
                mix_in(a, lo, g, 0, sum);
                mix_in(a, ro, 0, g, sum);
            }
            npairs++;
            break;
        }
        case EL_CCE:
            return -CZ_ENOSYS;                 /* coupling: cannot be skipped unparsed */
        case EL_DSE: {
            gb(b, 4);
            bool align = gb(b, 1);
            int n = (int)gb(b, 8);
            if (n == 255)
                n += (int)gb(b, 8);
            if (align)
                b->pos = (b->pos + 7) & ~7;
            b->pos += 8 * n;
            break;
        }
        case EL_PCE:
            parse_pce(b, NULL);
            break;
        case EL_FIL: {
            int n = (int)gb(b, 4);
            if (n == 15)
                n += (int)gb(b, 8) - 1;
            b->pos += 8 * n;                   /* SBR, DRC, fill: skipped */
            break;
        }
        }
        if (overrun(b))
            return -CZ_EINVAL;
    }
    /* normalise a mix of more than the front pair (or one channel) */
    for (int c = 0; c < a->out_ch; c++) {
        if (sum[c] > 1.001f) {
            float g = 1.0f / sum[c];
            for (int n = 0; n < 1024; n++)
                a->mix[c][n] *= g;
        }
    }
    return slot ? 0 : -CZ_EINVAL;
}

int czc_aac_decode(czc_aac_t *a, const u8 *data, int len, i16 *out)
{
    bits_t b = { data, len, 0 };
    int r = decode_block(a, &b);
    int och = a->out_ch;
    if (r < 0) {
        czc_aac_reset(a);
        memset(out, 0, CZC_AAC_FRAME * (size_t)och * sizeof(i16));
        return -CZ_EIO;
    }
    for (int n = 0; n < CZC_AAC_FRAME; n++)
        for (int c = 0; c < och; c++) {
            float v = a->mix[c][n];
            if (!(v > -32768.0f))              /* also NaN from a damaged block */
                v = v != v ? 0.0f : -32768.0f;
            else if (v > 32767.0f)
                v = 32767.0f;
            out[n * och + c] = (i16)(i32)(v < 0 ? v - 0.5f : v + 0.5f);
        }
    return CZC_AAC_FRAME;
}
