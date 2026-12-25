/* AAC-LC encoder (ISO/IEC 14496-3 subpart 4), written for CardputerOS from the
 * standard, for music at 160..320 kbit/s over Bluetooth.
 *
 * One frame: MDCT (sine windows, short blocks around attacks, decided one
 * frame ahead), a masking threshold per scalefactor band (energy, tonality,
 * spreading), L/R or M/S per band, scalefactors that put the quantization
 * noise at the threshold, then all of them moved together until the frame fits.
 * Codebooks: the cheapest sectioning (Viterbi).  Not used: TNS, intensity
 * stereo, noise substitution, pulses, a bit reservoir (every frame stands
 * alone: a lost packet costs one frame).
 *
 * The Huffman codes are the decoder's tables (aac_tables.c) read backwards. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <cz/aac_enc.h>
#include "aac_priv.h"

#define N       CZ_AAC_ENC_FRAME
#define MAXB    (8 * 15)                /* groups * bands; long: at most 51 */
#define MAXQ    8191
#define T_MIN   (-14)                   /* scalefactor steps better than the threshold asks for */
#define T_MAX   120
#define INF     (1 << 28)
#define ROUND   0.4054f
enum { LONG, START, SHORT, STOP };

typedef struct { u32 code; u8 len; } hc_t;
static struct {
    bool ready;
    hc_t sf[121], cb[12][289];
} H;

static const struct { u8 dim, uns, lav; } book[12] = {
    { 0, 0, 0 }, { 4, 0, 1 }, { 4, 0, 1 }, { 4, 1, 2 }, { 4, 1, 2 }, { 2, 0, 4 }, { 2, 0, 4 },
    { 2, 1, 7 }, { 2, 1, 7 }, { 2, 1, 12 }, { 2, 1, 12 }, { 2, 1, 16 },
};

typedef struct {
    float c[N], x34[N];                 /* coefficients, by group and band; |c|^(3/4) */
    float en[MAXB], thr[MAXB], root[MAXB];      /* energy, allowed noise, sum of sqrt|c| */
    float top[MAXB];                    /* largest x34 */
    int   base[MAXB];                   /* scalefactor with the noise at thr; -1: nothing to code */
    int   sf[MAXB], q[N];
    u8    cb[MAXB];
} chan_t;

struct cz_aac_enc {
    int   sfi, ch, max_bytes, cutoff;   /* cutoff: MDCT lines (long) */
    float x[2][3 * N];                  /* the past, this and the next frame */
    float hp[2];                        /* attack detector: last sample */
    float past[2];                      /* and smoothed energy */
    u8    attack[2];                    /* bit k: segment k of (this, next) frame has one */
    bool  was_short, last_start;
    /* one frame */
    int   seq, groups, nsfb, bands;     /* bands = groups * nsfb */
    u8    glen[8];
    u16   off[MAXB + 1];
    u8    ms[MAXB];
    chan_t c[2];
    float spec[2][N], w[2 * N], u[N], z[N];
    int   last_t;
};

/* ---- tables ---- */
static void invert(const u32 *t, u32 base, int nb, u32 prefix, int plen, hc_t *out)
{
    for (u32 i = 0; i < 1u << nb; i++) {
        u32 e = t[base + i];
        if (e & 0x80000000u) {
            invert(t, e & 0xFFFF, (int)(e >> 16 & 0x7F), prefix << nb | i, plen + nb, out);
        } else {
            int l = (int)(e >> 16 & 0xFF);
            out[e & 0xFFFF] = (hc_t){ prefix << l | i >> (nb - l), (u8)(plen + l) };
        }
    }
}

static void tables(void)
{
    if (H.ready)
        return;
    invert(czc_aac_hcb_sf, 0, 8, 0, 0, H.sf);
    for (int b = 1; b < 12; b++)
        invert(czc_aac_hcb[b], 0, 8, 0, 0, H.cb[b]);
    H.ready = true;
}

/* ---- bit writer ---- */
typedef struct { u8 *p; int pos; } bw_t;

static void put(bw_t *b, u32 v, int n)
{
    while (n > 0) {
        int room = 8 - (b->pos & 7), k = n < room ? n : room;
        if (room == 8)
            b->p[b->pos >> 3] = 0;
        b->p[b->pos >> 3] |= (u8)((v >> (n - k) & ((1u << k) - 1)) << (room - k));
        b->pos += k;
        n -= k;
    }
}

/* ---- transform ---- */
/* X[k] = 2 sum_n w[n] cos(2 pi / 2M (n + n0)(k + 1/2)); w: 2M windowed samples */
static void mdct(cz_aac_enc_t *e, const float *w, float *X, int M)
{
    int h = M / 2;
    for (int m = 0; m < h; m++) {
        e->u[m] = -w[3 * h - 1 - m] - w[3 * h + m];
        e->u[h + m] = w[m] - w[2 * h - 1 - m];
    }
    czc_aac_dct4(e->u, X, M, 2.0f, e->z);
}

static void transform(cz_aac_enc_t *e, int ch)
{
    const float *x = e->x[ch], *l = czc_aac_sine(1024), *s = czc_aac_sine(128);
    float *w = e->w;
    if (e->seq == SHORT) {
        for (int k = 0; k < 8; k++) {
            const float *p = x + 448 + 128 * k;
            for (int n = 0; n < 128; n++) {
                w[n] = p[n] * s[n];
                w[128 + n] = p[128 + n] * s[127 - n];
            }
            mdct(e, w, e->spec[ch] + 128 * k, 128);
        }
        return;
    }
    for (int n = 0; n < N; n++) {
        w[n] = e->seq != STOP ? x[n] * l[n] : n < 448 ? 0 : n < 576 ? x[n] * s[n - 448] : x[n];
        int r = N - 1 - n;
        w[N + n] = e->seq != START ? x[N + n] * l[r] : n < 448 ? x[N + n] : n < 576 ? x[N + n] * s[575 - n] : 0;
    }
    mdct(e, w, e->spec[ch], N);
}

/* Which of the 8 segments of the newest frame start much louder (above the bass)? */
static u8 find_attacks(cz_aac_enc_t *e)
{
    u8 r = 0;
    for (int c = 0; c < e->ch; c++) {
        const float *x = e->x[c] + 2 * N;
        for (int s = 0; s < 8; s++) {
            float en = 0;
            for (int i = 0; i < 128; i++) {
                float v = *x - e->hp[c];
                e->hp[c] = *x++;
                en += v * v;
            }
            if (en > 10 * e->past[c] && en > 128 * 400.0f)
                r |= (u8)(1 << s);
            e->past[c] = 0.7f * e->past[c] + 0.3f * en;
        }
    }
    return r;
}

/* ---- psychoacoustics ---- */
static float bark(float hz) { return 13 * atanf(0.00076f * hz) + 3.5f * atanf(hz / 7500 * (hz / 7500)); }

/* allowed noise for one group of bands from en[] and root[] */
static void thresholds(const cz_aac_enc_t *e, chan_t *c, int g)
{
    const u16 *swb = e->seq == SHORT ? czc_aac_swb_short[e->sfi] : czc_aac_swb_long[e->sfi];
    float hz = (float)czc_aac_rate(e->sfi) / (e->seq == SHORT ? 256.0f : 2048.0f), z[51];
    float *en = c->en + g * e->nsfb, *thr = c->thr + g * e->nsfb, *root = c->root + g * e->nsfb;
    for (int i = 0; i < e->nsfb; i++) {
        float n = (float)((swb[i + 1] - swb[i]) * e->glen[g]), mean = root[i] / n;
        /* 1 for a flat spectrum, 0.45 for noise, near 0 for a single line */
        float flat = en[i] > 0 ? mean * mean * mean * mean / (en[i] / n) : 1;
        float tonal = 1 - CZ_MIN(flat / 0.45f, 1.0f);
        z[i] = bark((float)(swb[i] + swb[i + 1]) / 2 * hz);
        /* Bass: a few lines, so a few bits, and noise there is heard easily.  Short blocks do
         * not even see its tones: the noise spreads over several critical bands. */
        float bass = CZ_CLAMP((13 - z[i]) / 8, 0.0f, 1.0f), smr = 17 + 11 * tonal + 10 * bass;
        if (e->seq == SHORT)
            smr = CZ_MAX(smr, 17 + 25 * bass);
        /* bands narrower than a critical band share what it hides */
        float share = bark((float)swb[i + 1] * hz) - bark((float)swb[i] * hz);
        thr[i] = en[i] * powf(10, -smr / 10) * CZ_MIN(share, 1.0f);
    }
    for (int i = 1; i < e->nsfb; i++)
        thr[i] = CZ_MAX(thr[i], thr[i - 1] * powf(10, -1.0f * (z[i] - z[i - 1])));
    for (int i = e->nsfb - 2; i >= 0; i--)
        thr[i] = CZ_MAX(thr[i], thr[i + 1] * powf(10, -3.0f * (z[i + 1] - z[i])));
    /* the threshold in quiet: about the noise of 16-bit samples, more in the treble */
    for (int i = 0; i < e->nsfb; i++) {
        float khz = (float)swb[i] * hz / 1000, line = e->seq == SHORT ? 42.0f : 340.0f;
        line *= powf(10, 0.25f * CZ_CLAMP(khz - 8, 0.0f, 10.0f));
        thr[i] = CZ_MAX(thr[i], line * (float)((swb[i + 1] - swb[i]) * e->glen[g]));
    }
}

static void band_stats(const cz_aac_enc_t *e, chan_t *c, int b)
{
    float en = 0, root = 0, top = 0;
    for (int k = e->off[b]; k < e->off[b + 1]; k++) {
        float a = fabsf(c->c[k]), r = sqrtf(a);
        en += a * a;
        root += r;
        c->x34[k] = r * sqrtf(r);
        top = CZ_MAX(top, c->x34[k]);
    }
    c->en[b] = en;
    c->root[b] = root;
    c->top[b] = top;
}

static float cost(float en, float thr, int n) { return en > thr ? (float)n * log2f(en / thr) : 0; }

/* spectra -> coefficients by group and band, thresholds, M/S, base scalefactors */
static void analyse(cz_aac_enc_t *e)
{
    bool sh = e->seq == SHORT;
    const u16 *swb = sh ? czc_aac_swb_short[e->sfi] : czc_aac_swb_long[e->sfi];
    int nswb = sh ? czc_aac_num_swb_short[e->sfi] : czc_aac_num_swb_long[e->sfi], cut = sh ? e->cutoff / 8 : e->cutoff;
    for (e->nsfb = 0; e->nsfb < nswb && swb[e->nsfb] < cut; e->nsfb++)
        ;
    e->groups = 1;
    e->glen[0] = 1;
    if (sh) {                                       /* similar neighbours share scalefactors */
        float mean = 0;
        for (int w = 0; w < 8; w++) {
            float en = 1;
            for (int c = 0; c < e->ch; c++)
                for (int k = 4; k < cut; k++)
                    en += e->spec[c][w * 128 + k] * e->spec[c][w * 128 + k];
            if (w && en < 2.5f * mean && mean < 2.5f * en) {
                int l = e->glen[e->groups - 1]++;
                mean = (mean * (float)l + en) / (float)(l + 1);
            } else {
                if (w)
                    e->glen[e->groups++] = 1;
                mean = en;
            }
        }
    }
    e->bands = e->groups * e->nsfb;
    int b = 0, o = 0;
    for (int g = 0, w0 = 0; g < e->groups; w0 += e->glen[g++])
        for (int i = 0; i < e->nsfb; i++) {
            e->off[b++] = (u16)o;
            for (int w = w0; w < w0 + e->glen[g]; w++)
                for (int k = swb[i]; k < swb[i + 1]; k++, o++)
                    for (int c = 0; c < e->ch; c++)
                        e->c[c].c[o] = e->spec[c][w * 128 + k];
        }
    e->off[b] = (u16)o;
    for (int c = 0; c < e->ch; c++) {
        for (b = 0; b < e->bands; b++)
            band_stats(e, &e->c[c], b);
        for (int g = 0; g < e->groups; g++)
            thresholds(e, &e->c[c], g);
    }
    memset(e->ms, 0, sizeof(e->ms));
    if (e->ch == 2) {
        chan_t *l = &e->c[0], *r = &e->c[1];
        for (b = 0; b < e->bands; b++) {
            int n = e->off[b + 1] - e->off[b];
            float em = 0, es = 0;
            for (int k = e->off[b]; k < e->off[b + 1]; k++) {
                float m = (l->c[k] + r->c[k]) / 2, s = (l->c[k] - r->c[k]) / 2;
                em += m * m;
                es += s * s;
            }
            /* noise of M and of S lands in both ears */
            float t = CZ_MIN(l->thr[b], r->thr[b]) / 2;
            if (cost(em, t, n) + cost(es, t, n) >= cost(l->en[b], l->thr[b], n) + cost(r->en[b], r->thr[b], n))
                continue;
            for (int k = e->off[b]; k < e->off[b + 1]; k++) {
                float m = (l->c[k] + r->c[k]) / 2, s = (l->c[k] - r->c[k]) / 2;
                l->c[k] = m;
                r->c[k] = s;
            }
            e->ms[b] = 1;
            band_stats(e, l, b);
            band_stats(e, r, b);
            l->thr[b] = r->thr[b] = t;
        }
    }
    /* noise = 4/27 g^1.5 sum(sqrt|c|) with g = 2^((sf - 100) / 4) */
    for (int c = 0; c < e->ch; c++)
        for (b = 0; b < e->bands; b++) {
            chan_t *p = &e->c[c];
            p->base[b] = p->en[b] <= p->thr[b] / 2 || p->root[b] <= 0 ? -1
                       : CZ_CLAMP((int)floorf(100 + 8.0f / 3 * log2f(6.75f * p->thr[b] / p->root[b])), 0, 255);
        }
}

/* ---- quantization and bit counting ---- */
static inline int esc_bits(int a) { return a < 16 ? 0 : 2 * (31 - __builtin_clz((u32)a)) - 3; }

static inline int symbol(int cb, const int *q)
{
    if (book[cb].dim == 4) {
        if (book[cb].uns)
            return 27 * abs(q[0]) + 9 * abs(q[1]) + 3 * abs(q[2]) + abs(q[3]);
        return 27 * q[0] + 9 * q[1] + 3 * q[2] + q[3] + 40;
    }
    int lav = book[cb].lav;
    if (book[cb].uns) {
        int a = abs(q[0]), b = abs(q[1]);
        return (lav + 1) * CZ_MIN(a, lav) + CZ_MIN(b, lav);
    }
    return 9 * q[0] + q[1] + 40;
}

/* bits of one band in every codebook that can hold it */
static void band_bits(const int *q, int n, int max, int bits[12])
{
    int signs = 0, esc = 0;
    for (int k = 0; k < n; k++) {
        signs += q[k] != 0;
        esc += esc_bits(abs(q[k]));
    }
    bits[0] = max ? INF : 0;
    for (int cb = 1; cb < 12; cb++) {
        if (cb < 11 && max > book[cb].lav) {
            bits[cb] = INF;
            continue;
        }
        int b = (book[cb].uns ? signs : 0) + (cb == 11 ? esc : 0);
        for (int k = 0; k < n; k += book[cb].dim)
            b += H.cb[cb][symbol(cb, q + k)].len;
        bits[cb] = b;
    }
}

/* Quantize a channel t steps coarser than its thresholds ask for; the bits of its sections,
 * scalefactors and coefficients. */
static int quantize(const cz_aac_enc_t *e, chan_t *c, int t)
{
    int bits[MAXB][12], top = -1;
    for (int b = 0; b < e->bands; b++) {
        c->sf[b] = -1;
        if (c->base[b] < 0)
            continue;
        int s = CZ_CLAMP(c->base[b] + t, 0, 255);
        /* the largest value has to fit the escape code */
        while (c->top[b] * exp2f(-0.1875f * (float)(s - 100)) >= MAXQ && s < 255)
            s++;
        c->sf[b] = s;
        top = CZ_MAX(top, s);
    }
    for (int b = 0; b < e->bands; b++) {
        int lo = e->off[b], n = e->off[b + 1] - lo, max = 0;
        if (c->sf[b] >= 0) {
            c->sf[b] = CZ_MAX(c->sf[b], top - 60);  /* the largest step between two of them */
            float ig = exp2f(-0.1875f * (float)(c->sf[b] - 100));
            for (int k = lo; k < lo + n; k++) {
                int v = (int)(c->x34[k] * ig + ROUND);
                max = CZ_MAX(max, v);
                c->q[k] = c->c[k] < 0 ? -v : v;
            }
        }
        if (!max) {
            memset(c->q + lo, 0, (size_t)n * sizeof(int));
            c->sf[b] = -1;
        }
        band_bits(c->q + lo, n, max, bits[b]);
    }
    /* sections: the cheapest way through the codebooks */
    int lb = e->seq == SHORT ? 3 : 5, total = 0;
    u8 from[51][12];
    for (int g = 0; g < e->groups; g++) {
        int best[12], first = g * e->nsfb, m = 0;
        for (int i = 0; i < e->nsfb; i++) {
            int prev = i ? best[m] : 0, pm = m;
            for (int cb = 0; cb < 12; cb++) {
                int stay = i ? best[cb] : INF, sw = prev + 4 + lb;
                from[i][cb] = (u8)(stay <= sw ? cb : pm);
                int zero = cb && c->sf[first + i] < 0;      /* codes a repeated scalefactor */
                best[cb] = CZ_MIN(CZ_MIN(stay, sw) + bits[first + i][cb] + zero, INF);
            }
            m = 0;
            for (int cb = 1; cb < 12; cb++)
                if (best[cb] < best[m])
                    m = cb;
        }
        for (int i = e->nsfb - 1; i >= 0; i--) {
            c->cb[first + i] = (u8)m;
            total += bits[first + i][m];
            m = from[i][m];
        }
        for (int i = 0; i < e->nsfb;) {
            int l = i;
            while (l < e->nsfb && c->cb[first + l] == c->cb[first + i])
                l++;
            total += 4 + lb * ((l - i) / ((1 << lb) - 1) + 1);
            i = l;
        }
    }
    int last = -1;
    for (int b = 0; b < e->bands; b++) {
        if (!c->cb[b])
            continue;
        if (c->sf[b] < 0)
            c->sf[b] = last;                        /* -1: before the first, set below */
        if (last >= 0)
            total += H.sf[c->sf[b] - last + 60].len;
        else if (c->sf[b] >= 0)
            total += H.sf[60].len;
        last = c->sf[b];
    }
    /* zero bands in front of the first scalefactor take its value (one bit each) */
    int next = 100;
    for (int b = e->bands - 1; b >= 0; b--)
        if (c->cb[b] && c->sf[b] >= 0)
            next = c->sf[b];
        else if (c->cb[b]) {
            c->sf[b] = next;
            total += H.sf[60].len;
        }
    return total;
}

static int quantize_all(cz_aac_enc_t *e, int t)
{
    /* the rest of the frame: element header, ics_info, M/S flags, per channel gain and three flags, end */
    int bits = 3 + 4 + 3 + (e->seq == SHORT ? 15 : 11) + (e->ch == 2 ? 3 + e->bands : 0) + e->ch * 11;
    for (int c = 0; c < e->ch; c++)
        bits += quantize(e, &e->c[c], t);
    return bits;
}

/* ---- bitstream ---- */
static void put_ics_info(bw_t *b, const cz_aac_enc_t *e)
{
    put(b, 0, 1);
    put(b, (u32)e->seq, 2);
    put(b, 0, 1);                                   /* sine windows */
    if (e->seq == SHORT) {
        put(b, (u32)e->nsfb, 4);
        for (int g = 0; g < e->groups; g++)
            for (int w = g ? 0 : 1; w < e->glen[g]; w++)
                put(b, w > 0, 1);
    } else {
        put(b, (u32)e->nsfb, 6);
        put(b, 0, 1);
    }
}

static void put_channel(bw_t *b, const cz_aac_enc_t *e, const chan_t *c)
{
    int gain = 100, last = -1, lb = e->seq == SHORT ? 3 : 5, esc = (1 << lb) - 1;
    for (int i = e->bands - 1; i >= 0; i--)
        if (c->cb[i])
            gain = c->sf[i];
    put(b, (u32)gain, 8);
    if (e->ch == 1)
        put_ics_info(b, e);
    for (int g = 0; g < e->groups; g++) {
        const u8 *cb = c->cb + g * e->nsfb;
        for (int i = 0, l; i < e->nsfb; i = l) {
            for (l = i; l < e->nsfb && cb[l] == cb[i]; l++)
                ;
            put(b, cb[i], 4);
            int n = l - i;
            for (; n >= esc; n -= esc)
                put(b, (u32)esc, lb);
            put(b, (u32)n, lb);
        }
    }
    last = gain;
    for (int i = 0; i < e->bands; i++)
        if (c->cb[i]) {
            const hc_t *h = &H.sf[c->sf[i] - last + 60];
            put(b, h->code, h->len);
            last = c->sf[i];
        }
    put(b, 0, 3);                                   /* pulses, TNS, gain control: none */
    for (int i = 0; i < e->bands; i++) {
        int cb = c->cb[i], dim = book[cb].dim;
        if (!cb)
            continue;
        for (int k = e->off[i]; k < e->off[i + 1]; k += dim) {
            const int *q = c->q + k;
            const hc_t *h = &H.cb[cb][symbol(cb, q)];
            put(b, h->code, h->len);
            for (int j = 0; book[cb].uns && j < dim; j++)
                if (q[j])
                    put(b, q[j] < 0, 1);
            for (int j = 0; cb == 11 && j < 2; j++) {
                int a = abs(q[j]);
                if (a < 16)
                    continue;
                int n = 27 - __builtin_clz((u32)a);
                put(b, (1u << (n + 1)) - 2, n + 1);
                put(b, (u32)a & ((1u << (n + 4)) - 1), n + 4);
            }
        }
    }
}

int cz_aac_enc_frame(cz_aac_enc_t *e, const i16 *pcm, u8 *out, size_t cap)
{
    if (cap < (size_t)e->max_bytes)
        return -CZ_EINVAL;
    for (int c = 0; c < e->ch; c++) {
        memmove(e->x[c], e->x[c] + N, 2 * N * sizeof(float));
        for (int i = 0; i < N; i++)
            e->x[c][2 * N + i] = pcm[i * e->ch + c];
    }
    /* Short windows cover the samples 448..1600 of a frame's 2048: an attack in the
     * second half of the frame before, or in the first half of this one. */
    u8 before = e->attack[0], cur = e->attack[1], next = find_attacks(e);
    bool now = (before & 0xF8) || (cur & 0x0F), then = (cur & 0xF8) || (next & 0x0F);
    e->attack[0] = cur;
    e->attack[1] = next;
    e->seq = now || (e->was_short && then) ? SHORT : then ? START : e->was_short ? STOP : LONG;
    /* a long frame cannot follow without its START */
    if (e->seq == SHORT && !e->was_short && !e->last_start)
        e->seq = then ? START : LONG;
    e->was_short = e->seq == SHORT;
    e->last_start = e->seq == START;
    for (int c = 0; c < e->ch; c++)
        transform(e, c);
    analyse(e);
    /* the finest quantization that fits: the last frame's is a good guess */
    int limit = e->max_bytes * 8, lo = T_MIN, hi = T_MAX, t = CZ_MAX(e->last_t, T_MIN), used = -1, step = 1;
    while (lo < hi) {
        used = t;
        if (quantize_all(e, t) <= limit) {
            hi = t;
            t = CZ_MAX(lo, t - step);
        } else {
            lo = t + 1;
            t = CZ_MIN(hi, t + step);
        }
        step *= 2;
        if (step > 8 || t >= hi || t < lo)
            t = lo + (hi - lo) / 2;
    }
    if (used != hi)
        quantize_all(e, hi);
    e->last_t = hi;

    bw_t b = { out, 0 };
    if (e->ch == 1) {
        put(&b, 0, 3 + 4);                          /* single_channel_element, tag 0 */
        put_channel(&b, e, &e->c[0]);
    } else {
        put(&b, 1, 3);                              /* channel_pair_element */
        put(&b, 0, 4);
        put(&b, 1, 1);                              /* common_window */
        put_ics_info(&b, e);
        int n = 0;
        for (int i = 0; i < e->bands; i++)
            n += e->ms[i];
        put(&b, !n ? 0 : n == e->bands ? 2 : 1, 2);
        for (int i = 0; n && n < e->bands && i < e->bands; i++)
            put(&b, e->ms[i], 1);
        put_channel(&b, e, &e->c[0]);
        put_channel(&b, e, &e->c[1]);
    }
    put(&b, 7, 3);                                  /* end */
    return (b.pos + 7) / 8;
}

void cz_aac_enc_reset(cz_aac_enc_t *e)
{
    memset(e->x, 0, sizeof(e->x));
    memset(e->hp, 0, sizeof(e->hp));
    memset(e->past, 0, sizeof(e->past));
    memset(e->attack, 0, sizeof(e->attack));
    e->was_short = e->last_start = false;
    e->last_t = 0;
}

cz_aac_enc_t *cz_aac_enc_new(u32 rate, int channels, int max_bytes)
{
    int sfi = rate == 48000 ? 3 : rate == 44100 ? 4 : rate == 32000 ? 5 : -1;
    if (sfi < 0 || channels < 1 || channels > 2 || max_bytes < 64 || max_bytes > 768 * channels)
        return NULL;
    cz_aac_enc_t *e = calloc(1, sizeof(*e));
    if (!e)
        return NULL;
    tables();
    czc_aac_dct4_init();
    e->sfi = sfi;
    e->ch = channels;
    e->max_bytes = max_bytes;
    u32 kbps = (u32)max_bytes * 8 * rate / 1024 / 1000 / (u32)channels;     /* per channel */
    u32 hz = kbps >= 90 ? 20000 : kbps >= 70 ? 17500 : kbps >= 50 ? 15500 : 12000;
    e->cutoff = (int)CZ_MIN(hz * 2048 / rate, 1024u);
    return e;
}

void cz_aac_enc_free(cz_aac_enc_t *e) { free(e); }
