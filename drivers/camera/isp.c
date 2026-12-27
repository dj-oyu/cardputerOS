/* Software ISP for RAW8 Bayer frames.  See isp.h.  Portable: no hardware
 * access, no kernel calls (tests/host/camera builds it on the host). */
#include "isp.h"
#include <math.h>
#include <string.h>

/* ---- tables ---------------------------------------------------------------- */
static u8 gamma_lut[256];
static bool gamma_ready;

static void gamma_init(void)
{
    if (gamma_ready)
        return;
    /* sRGB transfer curve: linear toe, then 1/2.4 power */
    for (int i = 0; i < 256; i++) {
        float l = (float)i / 255.0f, v;
        if (l <= 0.0031308f)
            v = 12.92f * l;
        else
            v = 1.055f * powf(l, 1.0f / 2.4f) - 0.055f;
        int o = (int)(v * 255.0f + 0.5f);
        gamma_lut[i] = (u8)(o < 0 ? 0 : o > 255 ? 255 : o);
    }
    gamma_ready = true;
}

/* Linear value (black level removed, rescaled to 0..255) of a raw average. */
static inline u32 linearize(u32 v, u32 black, u32 scale)   /* scale x256 */
{
    if (v <= black)
        return 0;
    u32 l = ((v - black) * scale) >> 8;
    return l > 255 ? 255 : l;
}

typedef isp_luts_t luts_t;

static void make_luts(luts_t *t, const isp_params_t *p)
{
    gamma_init();
    u32 black = p->black;
    u32 scale = black < 255 ? (255u * 256u) / (255u - black) : 256u;
    for (u32 v = 0; v < 256; v++) {
        u32 l = linearize(v, black, scale);
        u32 r = (l * p->r_gain) >> 8, b = (l * p->b_gain) >> 8;
        t->lin[v] = (u8)l;
        t->g[v] = gamma_lut[l];
        t->r[v] = gamma_lut[r > 255 ? 255 : r];
        t->b[v] = gamma_lut[b > 255 ? 255 : b];
    }
}

/* position of the red sample inside a 2x2 quad */
static void red_pos(int bayer, u32 *rx, u32 *ry)
{
    switch (bayer) {
    case ISP_GRBG: *rx = 1; *ry = 0; break;
    case ISP_GBRG: *rx = 0; *ry = 1; break;
    case ISP_BGGR: *rx = 1; *ry = 1; break;
    default:       *rx = 0; *ry = 0; break;
    }
}

int isp_factor(u32 w, u32 h, u32 ow, u32 oh)
{
    if (!w || !h || (w & 1) || (h & 1))
        return -1;
    if (ow == w && oh == h)
        return 0;
    for (u32 k = 1; k <= 4; k *= 2)
        if (ow * 2 * k == w && oh * 2 * k == h)
            return (int)k;
    return -1;
}

static inline void put_px(void *out, u32 ostride, int fmt, u32 x, u32 y, u8 r, u8 g, u8 b, isp_stats_t *st)
{
    u32 luma = (77u * r + 150u * g + 29u * b) >> 8;
    if (st)
        st->out_luma_sum += luma;
    if (fmt == ISP_GRAY8) {
        ((u8 *)out)[y * ostride + x] = (u8)luma;
    } else {
        u16 c = (u16)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        ((u16 *)((u8 *)out + y * ostride))[x] = c;
    }
}

static inline void account(isp_stats_t *st, const luts_t *t, const isp_params_t *p, u32 r, u32 g, u32 b)
{
    if (!st)
        return;
    u32 lr = t->lin[r], lg = t->lin[g], lb = t->lin[b];
    st->sum_luma += lg;
    st->n_all++;
    if (r >= 250 || g >= 250 || b >= 250) {
        st->saturated++;
        return;
    }
    st->sum_r += lr;
    st->sum_g += lg;
    st->sum_b += lb;
    st->n++;
    /* near neutral after white balance: red and blue within 20 % of green
     * (a beige wall is not: it would pull the balance towards blue) */
    if (lg >= 12) {
        u32 wr = (lr * p->r_gain) >> 8, wb = (lb * p->b_gain) >> 8;
        u32 lo = lg * 80 / 100, hi = lg * 120 / 100;
        if (wr >= lo && wr <= hi && wb >= lo && wb <= hi) {
            st->sum_nr += lr;
            st->sum_ng += lg;
            st->sum_nb += lb;
            st->n_neutral++;
        }
    }
}

/* ---- box mode: average k x k quads ---------------------------------------- */
static void convert_box(const u8 *raw, u32 stride, int bayer, u32 k, void *out, u32 ow, u32 oh,
                        u32 ostride, int fmt, const isp_params_t *p, const luts_t *t, isp_stats_t *st,
                        u32 y0, u32 y1)
{
    u32 rx, ry;
    red_pos(bayer, &rx, &ry);
    u32 bx = 1 - rx, by = 1 - ry;
    u32 shift_rb = k == 1 ? 0 : k == 2 ? 2 : 4;      /* log2(k * k) */
    for (u32 oy = y0; oy < y1; oy++) {
        u32 dy = p->vflip ? oh - 1 - oy : oy;
        const u8 *row = raw + (size_t)oy * 2 * k * stride;
        for (u32 ox = 0; ox < ow; ox++) {
            u32 dx = p->hflip ? ow - 1 - ox : ox;
            const u8 *q = row + ox * 2 * k;
            u32 sr = 0, sg = 0, sb = 0;
            for (u32 j = 0; j < k; j++) {
                const u8 *l = q + (size_t)j * 2 * stride;
                for (u32 i = 0; i < k; i++) {
                    const u8 *c = l + i * 2;
                    sr += c[ry * stride + rx];
                    sb += c[by * stride + bx];
                    sg += c[ry * stride + bx] + c[by * stride + rx];
                }
            }
            u32 r = sr >> shift_rb, b = sb >> shift_rb, g = sg >> (shift_rb + 1);
            account(st, t, p, r, g, b);
            put_px(out, ostride, fmt, dx, dy, t->r[r], t->g[g], t->b[b], st);
        }
    }
}

/* ---- bilinear mode: full resolution ----------------------------------------- */
static inline u32 refl(i32 v, u32 n)
{
    if (v < 0)
        return (u32)(-v);
    if ((u32)v >= n)
        return 2 * (n - 1) - (u32)v;
    return (u32)v;
}

static void convert_bilinear(const u8 *raw, u32 w, u32 h, u32 stride, int bayer, void *out, u32 ostride,
                             int fmt, const isp_params_t *p, const luts_t *t, isp_stats_t *st, u32 y0, u32 y1)
{
    u32 rx, ry;
    red_pos(bayer, &rx, &ry);
#define P(xx, yy) raw[(size_t)refl((yy), h) * stride + refl((xx), w)]
    for (u32 y = y0; y < y1; y++) {
        u32 dy = p->vflip ? h - 1 - y : y;
        bool rrow = (y & 1) == ry;
        for (u32 x = 0; x < w; x++) {
            u32 dx = p->hflip ? w - 1 - x : x;
            i32 X = (i32)x, Y = (i32)y;
            u32 c = P(X, Y), r, g, b;
            u32 cross = (P(X - 1, Y) + P(X + 1, Y) + P(X, Y - 1) + P(X, Y + 1) + 2) >> 2;
            u32 diag = (P(X - 1, Y - 1) + P(X + 1, Y - 1) + P(X - 1, Y + 1) + P(X + 1, Y + 1) + 2) >> 2;
            u32 horiz = (P(X - 1, Y) + P(X + 1, Y) + 1) >> 1;
            u32 vert = (P(X, Y - 1) + P(X, Y + 1) + 1) >> 1;
            bool rcol = (x & 1) == rx;
            if (rrow && rcol) {             /* red */
                r = c; g = cross; b = diag;
            } else if (!rrow && !rcol) {    /* blue */
                b = c; g = cross; r = diag;
            } else if (rrow) {              /* green on a red row */
                g = c; r = horiz; b = vert;
            } else {                        /* green on a blue row */
                g = c; b = horiz; r = vert;
            }
            account(st, t, p, r, g, b);
            put_px(out, ostride, fmt, dx, dy, t->r[r], t->g[g], t->b[b], st);
        }
    }
#undef P
}

int isp_begin(isp_job_t *j, const u8 *raw, u32 w, u32 h, u32 stride, int bayer,
              void *out, u32 ow, u32 oh, u32 ostride, int fmt, const isp_params_t *p)
{
    int k = isp_factor(w, h, ow, oh);
    if (k < 0 || !raw || !out || !p || stride < w || (fmt != ISP_RGB565 && fmt != ISP_GRAY8) ||
        ostride < ow * (fmt == ISP_RGB565 ? 2u : 1u))
        return -CZ_EINVAL;
    j->raw = raw; j->w = w; j->h = h; j->stride = stride; j->bayer = bayer;
    j->out = out; j->ow = ow; j->oh = oh; j->ostride = ostride; j->fmt = fmt;
    j->k = k;
    j->p = *p;
    make_luts(&j->luts, p);
    return 0;
}

void isp_rows(const isp_job_t *j, u32 y0, u32 y1, isp_stats_t *st)
{
    if (st)
        memset(st, 0, sizeof(*st));
    if (y1 > j->oh)
        y1 = j->oh;
    if (j->k == 0)
        convert_bilinear(j->raw, j->w, j->h, j->stride, j->bayer, j->out, j->ostride, j->fmt, &j->p, &j->luts, st,
                         y0, y1);
    else
        convert_box(j->raw, j->stride, j->bayer, (u32)j->k, j->out, j->ow, j->oh, j->ostride, j->fmt, &j->p,
                    &j->luts, st, y0, y1);
}

void isp_stats_add(isp_stats_t *a, const isp_stats_t *b)
{
    a->sum_r += b->sum_r;
    a->sum_g += b->sum_g;
    a->sum_b += b->sum_b;
    a->n += b->n;
    a->sum_nr += b->sum_nr;
    a->sum_ng += b->sum_ng;
    a->sum_nb += b->sum_nb;
    a->n_neutral += b->n_neutral;
    a->sum_luma += b->sum_luma;
    a->n_all += b->n_all;
    a->saturated += b->saturated;
    a->out_luma_sum += b->out_luma_sum;
}

int isp_convert(const u8 *raw, u32 w, u32 h, u32 stride, int bayer,
                void *out, u32 ow, u32 oh, u32 ostride, int fmt,
                const isp_params_t *p, isp_stats_t *st)
{
    isp_job_t j;
    int r = isp_begin(&j, raw, w, h, stride, bayer, out, ow, oh, ostride, fmt, p);
    if (r == 0)
        isp_rows(&j, 0, oh, st);
    return r;
}

u8 isp_mean_luma(const isp_stats_t *st)
{
    return st && st->n_all ? (u8)(st->out_luma_sum / st->n_all) : 0;
}

/* ---- auto exposure ------------------------------------------------------------ */
bool isp_ae_update(isp_ae_t *ae, const isp_stats_t *st)
{
    if (!st || !st->n_all)
        return false;
    float mean = (float)st->sum_luma / (float)st->n_all;
    if (mean < 0.5f)
        mean = 0.5f;
    float ratio = (float)ae->target / mean;
    /* more than 3 % clipped: always come down a little */
    if ((u64)st->saturated * 100 > (u64)st->n_all * 3 && ratio > 0.85f)
        ratio = 0.85f;
    if (ratio > 0.93f && ratio < 1.07f)
        return false;
    ratio = 1.0f + (ratio - 1.0f) * 0.6f;    /* damping against oscillation */
    if (ratio < 0.3f)
        ratio = 0.3f;
    if (ratio > 3.0f)
        ratio = 3.0f;
    float total = (float)ae->exposure_us * (float)ae->gain_x256 / 256.0f * ratio;
    float e = total, gmax = (float)(ae->gain_max_x256 ? ae->gain_max_x256 : 256);
    if (e > (float)ae->exp_max_us)
        e = (float)ae->exp_max_us;
    if (e < (float)ae->exp_min_us)
        e = (float)ae->exp_min_us;
    float g = total / e * 256.0f;
    if (g < 256.0f)
        g = 256.0f;
    if (g > gmax)
        g = gmax;
    u32 ne = (u32)(e + 0.5f), ng = (u32)(g + 0.5f);
    bool changed = ne != ae->exposure_us || ng != ae->gain_x256;
    ae->exposure_us = ne;
    ae->gain_x256 = ng;
    return changed;
}

/* ---- auto white balance ------------------------------------------------------ */
bool isp_awb_update(isp_params_t *p, const isp_stats_t *st)
{
    if (!st || !st->n_all)
        return false;
    u64 r, g, b;
    float rate;
    if (st->n_neutral * 100u >= st->n_all && st->n_neutral >= 16) {
        r = st->sum_nr; g = st->sum_ng; b = st->sum_nb;
        rate = 0.3f;
    } else if (st->n >= 64) {
        r = st->sum_r; g = st->sum_g; b = st->sum_b;     /* nothing grey in view */
        rate = 0.05f;
    } else {
        return false;                                     /* too dark / too clipped */
    }
    if (r < 16 || b < 16 || g < 16)
        return false;
    float tr = 256.0f * (float)g / (float)r;
    float tb = 256.0f * (float)g / (float)b;
    tr = tr < 128.0f ? 128.0f : tr > 1024.0f ? 1024.0f : tr;
    tb = tb < 128.0f ? 128.0f : tb > 1024.0f ? 1024.0f : tb;
    float nr = (float)p->r_gain + (tr - (float)p->r_gain) * rate;
    float nb = (float)p->b_gain + (tb - (float)p->b_gain) * rate;
    u16 ir = (u16)(nr + 0.5f), ib = (u16)(nb + 0.5f);
    bool changed = ir != p->r_gain || ib != p->b_gain;
    p->r_gain = ir;
    p->b_gain = ib;
    return changed;
}

/* ---- mosaic (tests) ------------------------------------------------------------ */
void isp_mosaic(const u8 *rgb, u32 w, u32 h, int bayer, u8 *dst)
{
    u32 rx, ry;
    red_pos(bayer, &rx, &ry);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) {
            const u8 *px = rgb + ((size_t)y * w + x) * 3;
            bool rr = (y & 1) == ry, rc = (x & 1) == rx;
            dst[(size_t)y * w + x] = rr && rc ? px[0] : (!rr && !rc) ? px[2] : px[1];
        }
}
