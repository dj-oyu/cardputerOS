/* Apple Lossless (ALAC) frame decoder, written from the description of the
 * format; no code of Apple's or FFmpeg's decoder.
 *
 * A packet is a list of elements (3-bit tag, as in AAC): SCE / LFE carry one
 * channel, CPE two, DSE and FIL are skipped, END closes the packet.  An audio
 * element holds either plain samples ("escape") or, per channel, an adaptive
 * FIR predictor (order 0..30, 16-bit coefficients that follow the sign of the
 * error) and its residual in an adaptive Golomb code with a run mode for
 * zeros.  Stereo pairs may be stored as a weighted difference, and the low
 * bytes of 24 and 32 bit samples may be stored beside the prediction. */
#include <string.h>
#include <stdlib.h>
#include "alac_priv.h"

enum { ID_SCE = 0, ID_CPE = 1, ID_CCE = 2, ID_LFE = 3, ID_DSE = 4, ID_PCE = 5, ID_FIL = 6, ID_END = 7 };

struct czc_alac {
    czc_alac_cfg_t cfg;
    int  och;
    i32 *ch[2];                 /* the element's channels */
    i32 *res;                   /* residual */
    i32 *mix;                   /* > 2 channels: L/R sums (Q8 weights) */
};

/* ---- bit reader ------------------------------------------------------------------ */
/* Reads beyond the end give the padding bytes; the callers check `over`. */
typedef struct {
    const u8 *p;
    u32 pos, end;               /* bits */
} br_t;

static inline bool over(const br_t *b) { return b->pos > b->end; }

/* the next 32 bits, left aligned */
static inline u32 peek32(const br_t *b)
{
    const u8 *p = b->p + (CZ_MIN(b->pos, b->end) >> 3);
    u64 v = ((u64)czc_be32(p) << 8) | p[4];
    return (u32)(v >> (8 - (b->pos & 7)));
}

static inline u32 bits(br_t *b, int n)                /* 0..32 */
{
    if (n == 0)
        return 0;
    u32 v = peek32(b) >> (32 - n);
    b->pos += (u32)n;
    return v;
}

static inline i32 sext(i32 v, int n) { return (i32)((u32)v << (32 - n)) >> (32 - n); }

/* ---- residual: adaptive Golomb code ------------------------------------------------ */
#define PREFIX_MAX 9            /* this many ones: a plain value follows */

/* A value with the divisor 2^k - 1; an escaped one has esc bits. */
static inline u32 golomb(br_t *b, int k, u32 m, int esc)
{
    u32 w = peek32(b);
    int q = w == 0xFFFFFFFFu ? 32 : __builtin_clz(~w);
    if (q >= PREFIX_MAX) {
        b->pos += PREFIX_MAX;
        return bits(b, esc);
    }
    b->pos += (u32)q + 1;
    u32 v = (u32)q * m;
    if (k > 1) {
        u32 r = peek32(b) >> (32 - k);
        if (r >= 2) {           /* 0 and 1 take one bit less and mean remainder 0 */
            v += r - 1;
            b->pos += (u32)k;
        } else {
            b->pos += (u32)k - 1;
        }
    }
    return v;
}

static int residual(br_t *b, i32 *out, int n, u32 mb, u32 pb, u32 kb, int width)
{
    int run = 0;                /* 1 after a run of zeros: the next value is not zero */
    const u32 kmask = (1u << kb) - 1;
    for (int i = 0; i < n;) {
        int k = 31 - __builtin_clz((mb >> 9) + 3);
        if (k > (int)kb)
            k = (int)kb;
        u32 v = golomb(b, k, (1u << k) - 1, width);
        if (over(b))
            return -CZ_EIO;
        u32 s = v + (u32)run;
        out[i++] = (i32)((s + 1) >> 1) * (s & 1 ? -1 : 1);
        mb = pb * s + mb - ((pb * mb) >> 9);
        if (v > 0xFFFF)
            mb = 0xFFFF;
        run = 0;
        if (mb < 128 && i < n) {
            k = (mb ? __builtin_clz(mb) : 32) - 24 + (int)((mb + 16) >> 6);
            u32 zeros = golomb(b, k, ((1u << k) - 1) & kmask, 16);
            if (zeros > (u32)(n - i) || over(b))
                return -CZ_EIO;
            memset(out + i, 0, zeros * sizeof(*out));
            i += (int)zeros;
            run = zeros < 0xFFFF;
            mb = 0;
        }
        if ((i & 1023) == 0)
            czc_maybe_yield();
    }
    return 0;
}

/* ---- prediction ----------------------------------------------------------------------- */
/* Running sum (mode 15's first pass, and order 31). */
static void undelta(const i32 *in, i32 *out, int n, int width)
{
    i32 prev = 0;
    for (int i = 0; i < n; i++)
        out[i] = prev = sext((i32)((u32)prev + (u32)in[i]), width);
}

static void unpredict(const i32 *in, i32 *out, int n, i16 *coef, int order, int width, int shift)
{
    if (order == 0) {
        memmove(out, in, (size_t)n * sizeof(*out));
        return;
    }
    undelta(in, out, order == 31 ? n : CZ_MIN(n, order + 1), width);
    if (order == 31)
        return;
    const u32 half = shift ? 1u << (shift - 1) : 0;
    for (int i = order + 1; i < n; i++) {
        const i32 *h = out + i - order;               /* the last `order` samples, oldest first */
        const i32 base = h[-1];
        i16 *c = coef;                                /* c[0] belongs to the oldest */
        u32 sum = half;
        for (int j = 0; j < order; j++)
            sum += (u32)(i32)c[j] * ((u32)h[j] - (u32)base);
        i32 e = in[i];
        out[i] = sext((i32)((u32)e + (u32)base + (u32)((i32)sum >> shift)), width);
        if (!e)
            continue;
        /* move each coefficient one step against the error, oldest sample first,
         * until the steps account for it */
        const int dir = e > 0 ? 1 : -1;
        i32 left = e;
        for (int j = 0; j < order; j++) {
            i32 d = (i32)((u32)base - (u32)h[j]);
            int s = d > 0 ? dir : d < 0 ? -dir : 0;
            c[j] = (i16)(c[j] - s);
            left = (i32)((u32)left - (u32)(j + 1) * (u32)((i32)((u32)s * (u32)d) >> shift));
            if (dir > 0 ? left <= 0 : left >= 0)
                break;
        }
    }
}

/* ---- elements -------------------------------------------------------------------------- */
/* One SCE / LFE / CPE: samples into a->ch[], *count frames.  *count is -1 for
 * the first element of a packet, then every element must have the same length. */
static int audio_element(czc_alac_t *a, br_t *b, int nch, int *count)
{
    const czc_alac_cfg_t *cf = &a->cfg;
    bits(b, 4 + 12);                                  /* instance tag, unused */
    bool partial = bits(b, 1);
    int low = (int)bits(b, 2) * 8;                    /* low bits stored apart */
    bool escape = bits(b, 1);
    u32 n = partial ? bits(b, 32) : cf->frame_len;
    if (over(b) || n == 0 || n > cf->frame_len || (*count >= 0 && n != (u32)*count))
        return -CZ_EIO;
    *count = (int)n;
    int mix_shift = 0, mix_weight = 0;
    br_t lows = *b;
    if (escape) {
        low = 0;
        if ((u64)n * (u32)nch * (u32)cf->bits > b->end - CZ_MIN(b->pos, b->end))
            return -CZ_EIO;
        for (u32 i = 0; i < n; i++)
            for (int c = 0; c < nch; c++)
                a->ch[c][i] = sext((i32)bits(b, cf->bits), cf->bits);
    } else {
        int width = cf->bits - low + (nch == 2);
        if (width < 1 || width > 32)
            return -CZ_EIO;
        mix_shift = (int)bits(b, 8);
        mix_weight = (i8)bits(b, 8);
        if (mix_shift > 31)
            return -CZ_EIO;
        struct { int mode, shift, order; u32 pbf; i16 coef[32]; } pr[2];
        for (int c = 0; c < nch; c++) {
            pr[c].mode = (int)bits(b, 4);
            pr[c].shift = (int)bits(b, 4);
            pr[c].pbf = bits(b, 3);
            pr[c].order = (int)bits(b, 5);
            for (int j = pr[c].order - 1; j >= 0; j--)        /* stored newest sample first */
                pr[c].coef[j] = (i16)bits(b, 16);
        }
        if (low) {
            lows = *b;
            u64 skip = (u64)n * (u32)nch * (u32)low;
            if (skip > b->end - CZ_MIN(b->pos, b->end))
                return -CZ_EIO;
            b->pos += (u32)skip;
        }
        if (over(b))
            return -CZ_EIO;
        for (int c = 0; c < nch; c++) {
            int r = residual(b, a->res, (int)n, cf->mb, cf->pb * pr[c].pbf / 4, cf->kb, width);
            if (r < 0)
                return r;
            if (pr[c].mode)
                undelta(a->res, a->res, (int)n, width);
            unpredict(a->res, a->ch[c], (int)n, pr[c].coef, pr[c].order, width, pr[c].shift);
            czc_maybe_yield();
        }
    }
    if (over(b))
        return -CZ_EIO;
    if (nch == 2 && mix_weight) {
        i32 *u = a->ch[0], *v = a->ch[1];
        for (u32 i = 0; i < n; i++) {
            i32 l = (i32)((u32)u[i] + (u32)v[i] - (u32)((i32)((u32)mix_weight * (u32)v[i]) >> mix_shift));
            v[i] = (i32)((u32)l - (u32)v[i]);
            u[i] = l;
        }
    }
    if (low)
        for (u32 i = 0; i < n; i++)
            for (int c = 0; c < nch; c++)
                a->ch[c][i] = (i32)((u32)a->ch[c][i] << low | bits(&lows, low));
    return 0;
}

/* Weights of the channels in L and R, in stream order (Q8: 256 = 1, 181 =
 * -3 dB; no LFE), and their sum for the normalisation. */
static const struct { u8 l[8], r[8]; } down[9] = {     /* 255 stands for 256 */
    [3] = { { 181, 255, 0 }, { 181, 0, 255 } },                                /* C L R */
    [4] = { { 181, 255, 0, 128 }, { 181, 0, 255, 128 } },                      /* C L R Cs */
    [5] = { { 181, 255, 0, 181, 0 }, { 181, 0, 255, 0, 181 } },                /* C L R Ls Rs */
    [6] = { { 181, 255, 0, 181, 0, 0 }, { 181, 0, 255, 0, 181, 0 } },          /* + LFE */
    [7] = { { 181, 255, 0, 181, 0, 128, 0 }, { 181, 0, 255, 0, 181, 128, 0 } },            /* C L R Ls Rs Cs LFE */
    [8] = { { 181, 181, 0, 255, 0, 181, 0, 0 }, { 181, 0, 181, 0, 255, 0, 181, 0 } },      /* C Lc Rc L R Ls Rs LFE */
};

static inline int weight(u8 w) { return w == 255 ? 256 : w; }

int czc_alac_decode(czc_alac_t *a, const u8 *data, int len, i16 *out)
{
    const int chans = a->cfg.channels, sh = a->cfg.bits - 16;
    br_t b = { data, 0, (u32)len * 8 };
    int n = -1, done = 0;
    if (a->mix)
        memset(a->mix, 0, sizeof(i32) * 2 * a->cfg.frame_len);
    while (done < chans) {
        int id = (int)bits(&b, 3);
        if (over(&b))
            return -CZ_EIO;
        if (id == ID_SCE || id == ID_LFE || id == ID_CPE) {
            int nch = id == ID_CPE ? 2 : 1;
            if (done + nch > chans)
                return -CZ_EIO;
            int r = audio_element(a, &b, nch, &n);
            if (r < 0)
                return r;
            for (int c = 0; c < nch; c++, done++) {
                const i32 *s = a->ch[c];
                if (!a->mix) {
                    for (int i = 0; i < n; i++)
                        out[i * chans + done] = (i16)(s[i] >> sh);
                    continue;
                }
                int wl = weight(down[chans].l[done]), wr = weight(down[chans].r[done]);
                for (int i = 0; i < n; i++) {
                    i32 v = (i16)(s[i] >> sh);
                    a->mix[2 * i] += v * wl;
                    a->mix[2 * i + 1] += v * wr;
                }
            }
        } else if (id == ID_DSE) {
            bits(&b, 4);
            bool align = bits(&b, 1);
            u32 cnt = bits(&b, 8);
            if (cnt == 255)
                cnt += bits(&b, 8);
            if (align)
                b.pos = (b.pos + 7) & ~7u;
            b.pos += cnt * 8;
        } else if (id == ID_FIL) {
            u32 cnt = bits(&b, 4);
            if (cnt == 15)
                cnt += bits(&b, 8) - 1;
            b.pos += cnt * 8;
        } else {                                      /* END too early, CCE, PCE */
            return -CZ_EIO;
        }
    }
    if (a->mix) {
        int norm = 0;
        for (int c = 0; c < chans; c++)
            norm += weight(down[chans].l[c]);
        for (int i = 0; i < 2 * n; i++)
            out[i] = (i16)((a->mix[i] + (a->mix[i] >= 0 ? norm / 2 : -norm / 2)) / norm);
    }
    return n;
}

/* ---- configuration ------------------------------------------------------------------------ */
int czc_alac_parse_cookie(const u8 *p, int len, czc_alac_cfg_t *cfg)
{
    /* QuickTime: [12, 'frma', 'alac'] then [36, 'alac', version] around it */
    if (len >= 12 && !memcmp(p + 4, "frma", 4)) {
        p += 12;
        len -= 12;
    }
    if (len >= 12 && !memcmp(p + 4, "alac", 4)) {
        p += 12;
        len -= 12;
    }
    if (len < 24)
        return -CZ_EINVAL;
    memset(cfg, 0, sizeof(*cfg));
    cfg->frame_len = czc_be32(p);
    cfg->bits = p[5];
    cfg->pb = p[6];
    cfg->mb = p[7];
    cfg->kb = p[8];
    cfg->channels = p[9];
    cfg->rate = czc_be32(p + 20);
    if (p[4] != 0)                                    /* the version a decoder must know */
        return -CZ_ENOSYS;
    if (!cfg->frame_len || cfg->frame_len > CZC_ALAC_MAX_FRAME || cfg->channels < 1 || cfg->channels > 8 ||
        (cfg->bits != 16 && cfg->bits != 20 && cfg->bits != 24 && cfg->bits != 32) || cfg->kb < 1 || cfg->kb > 24 ||
        !cfg->rate || cfg->rate > 384000)
        return -CZ_EINVAL;
    return 0;
}

u32 czc_alac_max_packet(const czc_alac_cfg_t *cfg)
{
    /* no encoder writes more than the plain samples; some room for headers,
     * and for one that does not check */
    return cfg->frame_len * (u32)cfg->channels * ((u32)cfg->bits + 7) / 8 * 5 / 4 + 1024;
}

czc_alac_t *czc_alac_new(const czc_alac_cfg_t *cfg)
{
    czc_alac_t *a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;
    a->cfg = *cfg;
    a->och = cfg->channels == 1 ? 1 : 2;
    size_t n = cfg->frame_len;
    i32 *m = malloc(sizeof(i32) * n * (cfg->channels > 2 ? 5 : 3));
    if (!m) {
        free(a);
        return NULL;
    }
    a->ch[0] = m;
    a->ch[1] = m + n;
    a->res = m + 2 * n;
    a->mix = cfg->channels > 2 ? m + 3 * n : NULL;
    return a;
}

int czc_alac_out_channels(const czc_alac_t *a) { return a->och; }

void czc_alac_free(czc_alac_t *a)
{
    if (!a)
        return;
    free(a->ch[0]);
    free(a);
}
