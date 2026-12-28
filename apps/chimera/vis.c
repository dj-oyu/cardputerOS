/* CHIMERA for CardputerOS: the pictures (see vis.h). */
#include "vis.h"
#include "ch_phon.h"

#include <cz/kernel.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    float x, y;
} pt;

const char *const vis_names[VIS_COUNT] = {"Vocal folds", "Spectrum", "Spectrogram", "Tube", "Vowel map"};

/* ================================================================ a canvas with soft lines */

typedef struct {
    u16 *px;
    int w, h;
} canvas;
static canvas g_c;

static inline void dab(int x, int y, cz_color_t c, float a)
{
    if ((unsigned)x >= (unsigned)g_c.w || (unsigned)y >= (unsigned)g_c.h || a <= 0.02f)
        return;
    u16 *p = &g_c.px[y * g_c.w + x];
    *p = a >= 0.98f ? c : cz_color_blend(c, *p, (u8)(a * 255.0f));
}

/* a line w pixels wide with soft edges */
static void seg(pt a, pt b, cz_color_t c, float w, float alpha)
{
    float dx = b.x - a.x, dy = b.y - a.y;
    bool steep = fabsf(dy) > fabsf(dx);
    if (steep) {
        float t = a.x;
        a.x = a.y;
        a.y = t;
        t = b.x;
        b.x = b.y;
        b.y = t;
        t = dx;
        dx = dy;
        dy = t;
    }
    if (dx < 0) {
        pt t = a;
        a = b;
        b = t;
        dx = -dx;
        dy = -dy;
    }
    const float far = steep ? (float)g_c.h : (float)g_c.w;
    if (b.x < -1.0f || a.x > far + 1.0f)
        return;
    float slope = dx > 1e-6f ? dy / dx : 0.0f, half = 0.5f * w * sqrtf(1.0f + slope * slope);
    int x0 = (int)floorf(ch_max(a.x, -1.0f)), x1 = (int)floorf(ch_min(b.x, far));
    for (int x = x0; x <= x1; x++) {
        /* the share of this column that the line covers, and its middle there */
        float l = fmaxf((float)x, a.x), r = fminf((float)x + 1.0f, b.x), part = r - l;
        if (part <= 0.0f)
            continue;
        float y = a.y + ((l + r) * 0.5f - a.x) * slope;
        for (int k = (int)floorf(y - half); k <= (int)floorf(y + half); k++) {
            float cov = (fminf((float)k + 1.0f, y + half) - fmaxf((float)k, y - half)) * part * alpha;
            if (steep)
                dab(k, x, c, cov);
            else
                dab(x, k, c, cov);
        }
    }
}

static void path(const pt *p, int n, cz_color_t c, float w, float alpha, bool close)
{
    for (int i = 0; i + 1 < n; i++)
        seg(p[i], p[i + 1], c, w, alpha);
    if (close && n > 2)
        seg(p[n - 1], p[0], c, w, alpha);
}

static void disc(float x, float y, float r, cz_color_t c, float alpha)
{
    for (int j = (int)floorf(y - r - 1); j <= (int)ceilf(y + r + 1); j++)
        for (int i = (int)floorf(x - r - 1); i <= (int)ceilf(x + r + 1); i++) {
            float d = hypotf((float)i + 0.5f - x, (float)j + 0.5f - y);
            dab(i, j, c, alpha * fminf(1.0f, fmaxf(0.0f, r + 0.5f - d)));
        }
}

static void ring(float cx, float cy, float rx, float ry, cz_color_t c, float w, float alpha)
{
    pt a = {cx + rx, cy};
    int n = rx + ry > 24.0f ? 28 : 14;
    for (int i = 1; i <= n; i++) {
        float t = (float)CH_TAU * (float)i / (float)n;
        pt b = {cx + rx * cosf(t), cy + ry * sinf(t)};
        seg(a, b, c, w, alpha);
        a = b;
    }
}

static void quad(pt a, pt m, pt b, cz_color_t c, float w, float alpha)
{
    pt p = a;
    for (int i = 1; i <= 10; i++) {
        float t = (float)i / 10.0f, u = 1.0f - t;
        pt q = {u * u * a.x + 2 * u * t * m.x + t * t * b.x, u * u * a.y + 2 * u * t * m.y + t * t * b.y};
        seg(p, q, c, w, alpha);
        p = q;
    }
}

/* text goes through the system's fonts */
static void text(int x, int y, const char *s, cz_color_t c, int align)
{
    cz_gfx_t surface;
    cz_gfx_surface_init(&surface, g_c.px, g_c.w, g_c.h);
    cz_gfx_t *old = cz_gfx_set_target(&surface);
    int w = cz_gfx_text_width(s, &cz_font_5x7);
    x -= align == CZ_ALIGN_RIGHT ? w : align == CZ_ALIGN_CENTER ? w / 2 : 0;
    cz_gfx_text((int)ch_clamp(x, 0, ch_max(0, g_c.w - w)), y, s, &cz_font_5x7, c, c);
    cz_gfx_set_target(old);
}

static float lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

/* a level 0..1 as dim amber, amber, pale yellow, white */
static cz_color_t heat(float v)
{
    static const struct {
        float at;
        u8 r, g, b;
    } H[] = {{0, 0x3a, 0x24, 0x08}, {0.35f, 0xc9, 0x82, 0x2a}, {0.6f, 0xff, 0xb3, 0x40}, {0.82f, 0xff, 0xe3, 0x9a},
             {1, 0xff, 0xf8, 0xec}};
    v = (float)ch_clamp(v, 0, 1);
    int i = 1;
    while (i < 4 && v > H[i].at)
        i++;
    float u = (v - H[i - 1].at) / (H[i].at - H[i - 1].at);
    int r = (int)lerp(H[i - 1].r, H[i].r, u), g = (int)lerp(H[i - 1].g, H[i].g, u), b = (int)lerp(H[i - 1].b, H[i].b, u);
    return CZ_RGB(r, g, b);
}

/* acoustic pressure (dyn/cm2, rms) as 0..1 */
static float pressure_level(float rms)
{
    return rms > 0.0f ? (float)ch_clamp((log10f(rms) - 1.602f) / 2.0f, 0, 1) : 0.0f;
}

/* ================================================================ state */

#define PARTICLES 90
#define ECHOES 4
#define ECHO_POINTS 40

typedef struct {
    float s, u, life;
    pt at;
    bool seen;
} particle;

static struct {
    ch_airway *airway;
    int body;
    double f0; /* its usual pitch */
    ch_telemetry t;
    double posture[CH_N_ARTIC];
    bool posed;
    float s[2 * CH_MAX_TUBE]; /* each section's distance from the folds (cm) */
    float dt;
    double clock;
    u16 *left, *right, *back, *gram;
    int back_view, back_body;
    int gram_at;
    particle p[PARTICLES];
    struct {
        pt tongue[ECHO_POINTS], lips[2][24];
        int n, n_lip[2];
        float age;
    } echo[ECHOES];
    int echo_at;
    float re[VIS_FFT], im[VIS_FFT], db[VIS_FFT / 2], window[VIS_FFT], cosine[VIS_FFT / 2], sine[VIS_FFT / 2];
    double rate;
    float tf[160], hz[4];
    int n_hz;
    double tf_posture[CH_N_ARTIC];
    bool tf_done;
    float phase; /* of the slow replay of the folds */
    pt trail[40];
    int trail_n;
    u32 seed;
    float brow, lid, next_blink;
} g;

#define TF_N 160
#define TF_F0 50.0f
#define TF_DF 50.0f

static float rnd(void)
{
    g.seed = g.seed * 1664525u + 1013904223u;
    return (float)(g.seed >> 8) / 16777216.0f;
}

void vis_body(int body, const ch_body *b)
{
    g.body = body;
    g.f0 = b->f0;
    g.back_view = -1;
    ch_airway_init(g.airway, 62000.0, b);
    g.posed = g.tf_done = false;
    g.trail_n = 0;
    for (int i = 0; i < ECHOES; i++)
        g.echo[i].n = 0;
}

bool vis_init(int body, const ch_body *b)
{
    g.airway = calloc(1, sizeof(*g.airway));
    g.left = calloc(VIS_LEFT_W * VIS_LEFT_H, 2);
    g.back = calloc(VIS_LEFT_W * VIS_LEFT_H, 2);
    g.right = calloc(VIS_RIGHT_W * (VIS_RIGHT_H + 40), 2);
    g.gram = calloc(VIS_RIGHT_W * VIS_RIGHT_H, 2);
    if (!g.airway || !g.left || !g.back || !g.right || !g.gram)
        return false;
    g.back_view = -1;
    g.seed = 12345;
    g.next_blink = 2.0f;
    for (int i = 0; i < PARTICLES; i++)
        g.p[i] = (particle){.s = rnd() * 17.0f, .u = rnd() * 2.0f - 1.0f, .life = rnd()};
    for (int i = 0; i < VIS_FFT; i++)
        g.window[i] = 0.5f - 0.5f * cosf((float)CH_TAU * (float)i / VIS_FFT);
    for (int i = 0; i < VIS_FFT / 2; i++) {
        g.cosine[i] = cosf((float)CH_TAU * (float)i / VIS_FFT);
        g.sine[i] = -sinf((float)CH_TAU * (float)i / VIS_FFT);
        g.db[i] = -120.0f;
    }
    vis_body(body, b);
    return true;
}

static void spectrum(const float *x)
{
    for (int i = 0, r = 0; i < VIS_FFT; i++) {
        g.re[r] = x[i] * g.window[i];
        g.im[r] = 0.0f;
        int bit = VIS_FFT >> 1;
        for (; r & bit; bit >>= 1)
            r ^= bit;
        r |= bit;
    }
    for (int len = 2, step = VIS_FFT / 2; len <= VIS_FFT; len <<= 1, step >>= 1)
        for (int i = 0; i < VIS_FFT; i += len)
            for (int k = 0; k < len / 2; k++) {
                float c = g.cosine[k * step], s = g.sine[k * step];
                float *ar = &g.re[i + k], *ai = &g.im[i + k], *br = ar + len / 2, *bi = ai + len / 2;
                float tr = *br * c - *bi * s, ti = *br * s + *bi * c;
                *br = *ar - tr;
                *bi = *ai - ti;
                *ar += tr;
                *ai += ti;
            }
    for (int i = 0; i < VIS_FFT / 2; i++)
        g.db[i] = 10.0f * log10f((g.re[i] * g.re[i] + g.im[i] * g.im[i]) * (16.0f / VIS_FFT / VIS_FFT) + 1e-12f);
}

/* the strongest bin between two frequencies (dB) */
static float level_at(float lo, float hi)
{
    float k = VIS_FFT / (float)g.rate, m = -120.0f;
    int a = (int)(lo * k + 0.5f), b = (int)(hi * k + 0.5f);
    for (int i = a < 1 ? 1 : a; i <= b && i < VIS_FFT / 2; i++)
        m = fmaxf(m, g.db[i]);
    return m;
}

static float gram_f(float v) /* 0 bottom .. 1 top -> Hz, wide at the bottom */
{
    return 80.0f * powf(100.0f, v);
}

void vis_update(const ch_telemetry *t, const float *samples, double rate, double dt)
{
    g.t = *t;
    g.rate = rate;
    g.dt = (float)ch_clamp(dt, 0.0, 0.2);
    g.clock += g.dt;
    if (!g.posed || memcmp(g.posture, t->artic, sizeof(g.posture))) {
        memcpy(g.posture, t->artic, sizeof(g.posture));
        ch_airway_pose(g.airway, g.posture);
        g.posed = true;
    }
    for (int i = 0; i < t->n_ph; i++)
        g.s[i] = ((float)i + 0.5f) / (float)t->n_ph * (float)t->ph_len;
    for (int i = 0; i < t->n_or; i++)
        g.s[t->n_ph + i] = (float)t->ph_len + ((float)i + 0.5f) / (float)t->n_or * (float)t->or_len;
    spectrum(samples);

    for (int y = 0; y < VIS_RIGHT_H; y++) {
        float f = gram_f(1.0f - (float)y / VIS_RIGHT_H), f2 = gram_f(1.0f - ((float)y - 1.0f) / VIS_RIGHT_H);
        float v = (level_at(f, f2) + 75.0f) / 55.0f;
        g.gram[y * VIS_RIGHT_W + g.gram_at] = v <= 0.0f ? CZ_BLACK : heat(v);
    }
    g.gram_at = (g.gram_at + 1) % VIS_RIGHT_W;

    g.phase += g.dt / 1.8f;
    g.phase -= floorf(g.phase);
    float want = t->voicing > 0.3 ? (float)ch_clamp(log2(t->f0 / g.f0) * 0.9, -0.8, 1.2) : 0.0f;
    g.brow += (want - g.brow) * (1.0f - expf(-g.dt * 6.0f));
    g.next_blink -= g.dt;
    if (g.next_blink < -0.16f)
        g.next_blink = 1.5f + 4.0f * rnd();
    g.lid = g.next_blink < 0.0f ? 1.0f - fabsf(g.next_blink + 0.08f) / 0.08f : 0.0f;
}

static void transfer(void)
{
    if (g.tf_done) {
        bool same = true;
        for (int k = 0; k < CH_N_ARTIC; k++)
            same &= fabs(g.tf_posture[k] - g.posture[k]) < 0.01;
        if (same)
            return;
    }
    memcpy(g.tf_posture, g.posture, sizeof(g.tf_posture));
    ch_transfer(g.airway, TF_F0, TF_DF, TF_N, g.tf);
    g.n_hz = ch_peaks(g.tf, TF_F0, TF_DF, TF_N, g.hz, 4);
    g.tf_done = true;
}

void vis_formants(float *f1, float *f2)
{
    transfer();
    *f1 = g.n_hz > 0 ? g.hz[0] : 0.0f;
    *f2 = g.n_hz > 1 ? g.hz[1] : 0.0f;
}

/* ================================================================ the head */

static float g_sx, g_ox, g_oy;

static pt P(ch_v2 v)
{
    return (pt){g_ox + (float)v.x * g_sx, g_oy - (float)v.y * g_sx};
}

/* template points: B on the head, J on the jaw */
static pt B(float x, float y)
{
    double k = g.airway->tract.k, ph = g.airway->body.pharynx;
    return P((ch_v2){x * k, (y < 7.0f ? 7.0 - (7.0 - y) * ph : y) * k});
}
static ch_v2 jaw_point(double x, double y)
{
    const ch_tract *t = &g.airway->tract;
    ch_v2 c = t->condyle, a = ch_tract_p(t, -2.5, 10.5), b = ch_tract_p(t, 6.95, 7.75), p = ch_tract_p(t, x, y);
    double phi = -ch_clamp(g.posture[CH_JAW], -0.2, 3.0) * t->k / hypot(a.x - b.x, a.y - b.y);
    double s = sin(phi), co = cos(phi), dx = p.x - c.x, dy = p.y - c.y;
    return (ch_v2){c.x + dx * co - dy * s, c.y + dx * s + dy * co};
}
static pt J(float x, float y)
{
    return P(jaw_point(x, y));
}

/* a smooth curve through points */
static void curve(const pt *p, int n, int per, cz_color_t c, float w, float alpha, bool close)
{
    pt at = p[0];
    int last = close ? n : n - 1;
    for (int i = 0; i < last; i++) {
#define AT(k) p[close ? ((k) + n) % n : (k) < 0 ? 0 : (k) >= n ? n - 1 : (k)]
        pt p0 = AT(i - 1), p1 = AT(i), p2 = AT(i + 1), p3 = AT(i + 2);
#undef AT
        for (int k = 1; k <= per; k++) {
            float t = (float)k / (float)per, t2 = t * t, t3 = t2 * t;
#define CR(m)                                                                                                          \
    (0.5f * (2 * p1.m + (p2.m - p0.m) * t + (2 * p0.m - 5 * p1.m + 4 * p2.m - p3.m) * t2 +                             \
             (3 * p1.m - p0.m - 3 * p2.m + p3.m) * t3))
            pt q = {CR(x), CR(y)};
#undef CR
            seg(at, q, c, w, alpha);
            at = q;
        }
    }
}

static void outline(const ch_line *l, int from, int to, cz_color_t c, float w, float alpha)
{
    pt a = {0, 0};
    for (int i = from; i < to && i < l->n; i++) {
        pt b = P(l->p[i]);
        if (i > from)
            seg(a, b, c, w, alpha);
        a = b;
    }
}

static void fixed_points(const ch_v2 *p, int n, cz_color_t c, float w, float alpha, bool close)
{
    pt q[8];
    for (int i = 0; i < n; i++)
        q[i] = P(p[i]);
    path(q, n, c, w, alpha, close);
}

static void ellipse(pt c, float rx, float ry, cz_color_t col, float w, float alpha)
{
    ring(c.x, c.y, rx * g_sx, ry * g_sx, col, w, alpha);
}

/* what does not move: skull, brain, spine, nose, palate */
static void draw_still(void)
{
    const float k = (float)g.airway->tract.k;
    const pt skull[] = {B(7.0f, 16.2f), B(7.3f, 18.5f), B(6.0f, 20.7f), B(3.0f, 22.1f), B(-2.0f, 22.0f), B(-6.3f, 19.2f),
                        B(-7.9f, 15.3f), B(-7.4f, 12.6f), B(-4.6f, 12.2f), B(-2.2f, 13.3f), B(1.0f, 13.7f),
                        B(4.1f, 14.1f), B(6.2f, 14.9f)};
    const pt brain[] = {B(6.55f, 16.3f), B(6.75f, 18.4f), B(5.5f, 20.1f), B(2.8f, 21.4f), B(-1.9f, 21.3f),
                        B(-5.8f, 18.8f), B(-7.1f, 15.4f), B(-6.7f, 13.1f), B(-4.4f, 12.8f), B(-2.1f, 13.9f),
                        B(1.0f, 14.3f), B(4.0f, 14.7f), B(5.9f, 15.4f)};
    const pt sulcus[] = {B(5.4f, 19.4f), B(2.4f, 20.5f), B(-1.4f, 20.4f), B(-4.8f, 18.4f)};
    const pt nasal[] = {B(0.3f, 11.2f), B(1.1f, 10.25f), B(2.7f, 10.75f), B(4.6f, 10.85f), B(6.4f, 10.65f),
                        B(7.6f, 10.85f), B(8.45f, 11.3f), B(8.0f, 12.2f), B(6.7f, 13.4f), B(4.4f, 13.9f),
                        B(1.8f, 13.6f), B(0.2f, 12.6f)};
    curve(skull, CH_COUNT(skull), 4, V_BLUE_DIM, 1.0f, 0.9f, true);
    curve(brain, CH_COUNT(brain), 4, V_BLUE_MID, 1.0f, 0.9f, true);
    curve(sulcus, CH_COUNT(sulcus), 4, V_BLUE_DIM, 1.0f, 0.9f, false);
    curve(nasal, CH_COUNT(nasal), 4, V_BLUE_MID, 1.0f, 0.9f, true);
    ellipse(B(3.0f, 11.45f), 2.1f * k, 0.32f * k, V_BLUE_DIM, 0.8f, 0.9f);
    ellipse(B(3.5f, 12.45f), 1.9f * k, 0.3f * k, V_BLUE_DIM, 0.8f, 0.9f);
    ellipse(B(4.0f, 13.3f), 1.45f * k, 0.22f * k, V_BLUE_DIM, 0.8f, 0.9f);
    ellipse(B(6.5f, 15.4f), 1.1f * k, 0.95f * k, V_BLUE_MID, 1.0f, 1.0f);
    const ch_tract *t = &g.airway->tract;
    for (int i = 0; i < 9; i++) { /* vertebrae */
        double y = -4.4 + i * 1.75, x = -1.2 - 0.025 * y - 2.25;
        if (y > 10.5)
            break;
        pt a = P(ch_tract_p(t, x, y + 1.4)), b = P(ch_tract_p(t, x + 1.6, y));
        const pt box[] = {{a.x + 1, a.y}, {b.x - 1, a.y}, {b.x, a.y + 1}, {b.x, b.y - 1}, {b.x - 1, b.y}, {a.x + 1, b.y},
                          {a.x, b.y - 1}, {a.x, a.y + 1}};
        path(box, 8, V_BLUE_DIM, 1.0f, 1.0f, true);
    }
    static const float PAL[][2] = {{1.0f, 9.6f}, {1.8f, 9.92f}, {2.7f, 10.18f}, {3.6f, 10.3f}, {4.4f, 10.25f},
                                   {5.1f, 10.05f}, {5.7f, 9.72f}, {6.15f, 9.36f}, {6.55f, 9.15f}, {7.0f, 9.6f}};
    pt pal[CH_COUNT(PAL)];
    for (int i = 0; i < CH_COUNT(PAL); i++) {
        pal[i] = P(ch_tract_p(t, PAL[i][0], PAL[i][1]));
        pal[i].y -= 0.55f * k * g_sx;
    }
    path(pal, CH_COUNT(PAL), V_BLUE_DIM, 1.0f, 0.9f, false);
}

/* a point of the airway: s along it (cm), u across it, -1..1 */
static bool airway_point(float s, float u, pt *out)
{
    const ch_frame *f = &g.airway->frame;
    int lo = 0, hi = f->n_grid - 1;
    if (hi < 1 || s >= f->grid[hi].s)
        return false;
    if (s <= f->grid[0].s) {
        float t = fmaxf(0.0f, s / (float)ch_max(0.01, f->grid[0].s));
        *out = P((ch_v2){f->glottis.x + (f->grid[0].mid.x - f->glottis.x) * t + u * 0.17,
                         f->glottis.y + (f->grid[0].mid.y - f->glottis.y) * t});
        return true;
    }
    while (hi - lo > 1) {
        int m = (lo + hi) / 2;
        if (f->grid[m].s <= s)
            lo = m;
        else
            hi = m;
    }
    const ch_grid *a = &f->grid[lo], *b = &f->grid[hi];
    double t = (s - a->s) / ch_max(1e-6, b->s - a->s), w = 0.5 + 0.41 * u;
    double ix = ch_lerp(a->inner.x, b->inner.x, t), iy = ch_lerp(a->inner.y, b->inner.y, t);
    double ox = ch_lerp(a->outer.x, b->outer.x, t), oy = ch_lerp(a->outer.y, b->outer.y, t);
    *out = P((ch_v2){ix + (ox - ix) * w, iy + (oy - iy) * w});
    return true;
}

static int section_at(float s)
{
    int n = g.t.n_ph + g.t.n_or, k = 0;
    while (k + 1 < n && fabsf(g.s[k + 1] - s) < fabsf(g.s[k] - s))
        k++;
    return k;
}

/* streaks of air at the speed of the flow */
static void draw_air(void)
{
    float end = (float)g.airway->frame.lip_s;
    for (int i = 0; i < PARTICLES; i++) {
        particle *p = &g.p[i];
        int k = section_at(p->s);
        float v = g.t.flow[k] / fmaxf(0.05f, g.t.area[k]);
        float seen = copysignf(2.2f * log1pf(fabsf(v) / 30.0f), v);
        p->s += seen * g.dt;
        p->life -= g.dt * 0.25f;
        bool still = fabsf(v) < 3.0f;
        if (p->s > end || p->s < 0.0f || p->life <= 0.0f) {
            *p = (particle){.s = still ? rnd() * end : rnd() * 0.8f, .u = rnd() * 2.0f - 1.0f, .life = 0.6f + 0.8f * rnd()};
            continue;
        }
        pt q;
        if (!airway_point(p->s, p->u, &q))
            continue;
        if (p->seen && !still)
            seg(p->at, q, CZ_RGB(0xff, 0xe2, 0xa8), 1.0f, 0.25f + 0.55f * fminf(1.0f, fabsf(seen) / 6.0f) * fminf(1.0f, p->life));
        p->at = q;
        p->seen = true;
    }
}

static void draw_echoes(void)
{
    const ch_frame *f = &g.airway->frame;
    for (int i = 0; i < ECHOES; i++) {
        g.echo[i].age += g.dt;
        float a = 0.32f - g.echo[i].age * 1.6f;
        if (!g.echo[i].n || a <= 0.03f)
            continue;
        path(g.echo[i].tongue, g.echo[i].n, V_GREEN, 1.0f, a, false);
        for (int l = 0; l < 2; l++)
            path(g.echo[i].lips[l], g.echo[i].n_lip[l], V_PINK, 1.0f, a, false);
    }
    g.echo_at = (g.echo_at + 1) % ECHOES;
    int n = f->tongue.n < ECHO_POINTS ? f->tongue.n : ECHO_POINTS;
    g.echo[g.echo_at].n = n;
    g.echo[g.echo_at].age = 0.0f;
    for (int i = 0; i < n; i++)
        g.echo[g.echo_at].tongue[i] = P(f->tongue.p[i * (f->tongue.n - 1) / (n > 1 ? n - 1 : 1)]);
    for (int l = 0; l < 2; l++) {
        const ch_line *lip = l ? &f->lower_lip : &f->upper_lip;
        g.echo[g.echo_at].n_lip[l] = lip->n < 24 ? lip->n : 24;
        for (int i = 0; i < g.echo[g.echo_at].n_lip[l]; i++)
            g.echo[g.echo_at].lips[l][i] = P(lip->p[i]);
    }
}

static void draw_eye(void)
{
    const float k = (float)g.airway->tract.k * g_sx;
    pt c = B(6.5f, 15.4f), last[2] = {{0, 0}, {0, 0}};
    const float deg = (float)CH_PI / 180.0f, wide = fmaxf(0.0f, g.brow);
    float up = lerp((30.0f + 14.0f * wide) * deg, -32.0f * deg, g.lid);
    for (int i = 0; i <= 8; i++) {
        float t = (float)i / 8.0f, a = lerp(100.0f * deg, up, t), b = lerp(-78.0f * deg, -32.0f * deg, t);
        pt q[2] = {{c.x + 1.22f * k * cosf(a), c.y - 1.08f * k * sinf(a)},
                   {c.x + 1.22f * k * cosf(b), c.y - 1.08f * k * sinf(b)}};
        for (int l = 0; l < 2 && i; l++)
            seg(last[l], q[l], V_BLUE, 1.0f, 0.9f);
        last[0] = q[0];
        last[1] = q[1];
    }
    if (g.lid < 0.6f)
        ring(c.x + 0.85f * k, c.y, 0.2f * k, 0.42f * k, V_BLUE_MID, 1.0f, 1.0f);
    pt old = {0, 0};
    for (int i = 0; i <= 6; i++) {
        float u = -1.0f + (float)i / 3.0f;
        pt q = {c.x + (0.1f + 0.9f * u) * k,
                c.y - (1.4f + 0.2f * (1 - u * u) + 0.42f * g.brow - 0.3f * fmaxf(0, -g.brow) * (1 + u) / 2) * k};
        if (i)
            seg(old, q, V_BLUE, 1.3f, 0.9f);
        old = q;
    }
}

void vis_head(int x, int y, bool whole)
{
    const ch_airway *w = g.airway;
    const ch_frame *f = &w->frame;
    const float k = (float)w->tract.k;
    g_c = (canvas){g.left, VIS_LEFT_W, VIS_LEFT_H};
    if (whole) { /* the crown to the neck */
        g_sx = VIS_LEFT_H / (28.2f * k);
        g_ox = 9.9f * k * g_sx + 14.0f;
        g_oy = 23.5f * k * g_sx;
    } else { /* the folds to the nose */
        g_sx = VIS_LEFT_W / (13.6f * k);
        g_ox = 3.6f * k * g_sx;
        g_oy = 12.9f * k * g_sx;
    }
    int view = whole;
    if (g.back_view != view || g.back_body != g.body) {
        canvas c = g_c;
        g_c.px = g.back;
        memset(g.back, 0, VIS_LEFT_W * VIS_LEFT_H * 2);
        draw_still();
        g_c = c;
        g.back_view = view;
        g.back_body = g.body;
        for (int i = 0; i < ECHOES; i++)
            g.echo[i].n = 0;
        for (int i = 0; i < PARTICLES; i++)
            g.p[i].seen = false;
    }
    memcpy(g.left, g.back, VIS_LEFT_W * VIS_LEFT_H * 2);

    /* the sound pressure lights the cross-sections of the airway */
    for (int i = 0; i < f->n_grid; i++) {
        float lv = powf(pressure_level(g.t.pressure[section_at((float)f->grid[i].s)]), 0.85f);
        seg(P(f->grid[i].inner), P(f->grid[i].outer), lv > 0.02f ? heat(lv) : V_FRAME, whole ? 1.0f : 1.3f,
            0.4f + 0.6f * lv);
    }
    draw_air();
    draw_echoes();

    /* skin: neck and chin, then nose, brow and crown */
    const float strong = whole ? 1.3f : 1.6f;
    int ul = f->upper_lip.n, ll = f->lower_lip.n;
    const pt neck[] = {B(2.3f, -4.6f), B(2.38f, -1.5f), B(2.52f, 0.4f), B(3.0f, 1.7f), J(5.3f, 3.0f), J(7.25f, 3.35f),
                       J(7.95f, 4.6f), J(7.55f, 5.7f)};
    curve(neck, CH_COUNT(neck), 4, V_BLUE, strong, 1.0f, false);
    seg(neck[CH_COUNT(neck) - 1], P(f->lower_lip.p[ll - 1]), V_BLUE, strong, 1.0f);
    outline(&f->lower_lip, 7, ll, V_BLUE, strong, 1.0f);
    outline(&f->upper_lip, 7, ul, V_BLUE, strong, 1.0f);
    const pt face[] = {P(f->upper_lip.p[ul - 1]), B(7.05f, 10.6f), B(7.75f, 10.78f), B(8.75f, 11.05f), B(9.25f, 11.65f),
                       B(8.95f, 12.6f), B(8.35f, 13.9f), B(7.7f, 15.0f), B(7.95f, 16.1f), B(7.9f, 18.1f),
                       B(6.9f, 20.5f), B(3.0f, 22.9f), B(-2.2f, 22.7f), B(-6.9f, 19.6f), B(-8.7f, 15.4f),
                       B(-8.3f, 11.9f), B(-7.4f, 8.9f), B(-6.8f, 4.8f), B(-6.6f, 0.0f), B(-6.6f, -4.6f)};
    curve(face, CH_COUNT(face), 4, V_BLUE, strong, 1.0f, false);
    draw_eye();

    /* the airway's walls, the larynx, the teeth */
    pt a = {0, 0};
    bool on = false;
    for (int i = 0; i < f->outer.n; i++) {
        if (!(f->outer.p[i].y > f->glottis.y || f->outer.p[i].x > 0.0)) {
            on = false;
            continue;
        }
        pt b = P(f->outer.p[i]);
        if (on)
            seg(a, b, V_BLUE, 1.2f, 1.0f);
        a = b;
        on = true;
    }
    outline(&f->inner, 0, f->inner.n, V_BLUE, 1.0f, 0.9f);
    fixed_points(f->epiglottis, 3, V_BLUE, 2.0f, 0.85f, false);
    fixed_points(f->upper_teeth, 5, V_BLUE_MID, 1.0f, 1.0f, true);
    fixed_points(f->lower_teeth, 4, V_BLUE_MID, 1.0f, 1.0f, true);
    pt gl = P(f->glottis);
    float u = k * g_sx, open = 0.0f;
    for (int i = 0; i < CH_SCOPE_POINTS; i++)
        open = fmaxf(open, g.t.glottal_area[i]);
    open = g.t.voicing > 0.2 ? g.t.glottal_area[(int)(g.phase * CH_SCOPE_POINTS) % CH_SCOPE_POINTS] / fmaxf(0.05f, open)
                             : fminf(1.0f, open * 3.0f);
    float gap = (0.05f + 0.25f * open) * u;
    seg((pt){gl.x - 0.65f * u, gl.y}, (pt){gl.x - 0.75f * u, gl.y + 5.0f * u}, V_BLUE_MID, 1.0f, 1.0f);
    seg((pt){gl.x + 0.75f * u, gl.y}, (pt){gl.x + 0.95f * u, gl.y + 5.0f * u}, V_BLUE_MID, 1.0f, 1.0f);
    seg((pt){gl.x - 0.65f * u, gl.y}, (pt){gl.x - gap, gl.y - 0.12f * u}, V_WHITE, 1.4f, 1.0f);
    seg((pt){gl.x + 0.75f * u, gl.y}, (pt){gl.x + gap, gl.y - 0.12f * u}, V_WHITE, 1.4f, 1.0f);
    const pt thyroid[] = {{gl.x + 0.75f * u, gl.y + 1.6f * u}, {gl.x + 1.75f * u, gl.y + 0.6f * u},
                          {gl.x + 1.95f * u, gl.y - 1.2f * u}, {gl.x + 1.45f * u, gl.y - 1.9f * u},
                          {gl.x + 1.15f * u, gl.y - 1.1f * u}, {gl.x + 1.3f * u, gl.y + 0.4f * u}};
    path(thyroid, CH_COUNT(thyroid), V_BLUE_DIM, 1.0f, 1.0f, true);

    /* the articulators in their colours */
    outline(&f->tongue, 0, f->tongue.n, V_GREEN, strong, 1.0f);
    pt from = J(6.0f, 5.45f), tc = P(f->tongue_center);
    for (int i = 1; i < 8; i++) { /* muscle fibres fan out from the chin */
        float an = (float)CH_PI * (0.18f + 0.9f * (float)i / 8.0f), r = (float)f->tongue_radius * g_sx * 0.92f;
        quad(from, (pt){tc.x, (tc.y + from.y) / 2}, (pt){tc.x + cosf(an) * r, tc.y - sinf(an) * r}, V_GREEN, 0.8f, 0.28f);
    }
    for (int i = 0; i + 1 < 7; i++)
        if (f->jaw[i].x > 0.8 * k && f->jaw[i + 1].x > 0.8 * k)
            seg(P(f->jaw[i]), P(f->jaw[i + 1]), V_RED, 1.4f, 1.0f);
    outline(&f->upper_lip, 0, ul, V_PINK, strong, 1.0f);
    outline(&f->lower_lip, 0, ll, V_PINK, strong, 1.0f);
    outline(&f->velum, 0, f->velum.n, V_WHITE, 1.2f, 0.95f);

    /* turbulence: sparks where the air hisses */
    if (g.t.noise_level > 1.0 && g.t.noise_at >= 0) {
        float s = g.t.noise_at ? g.s[g.t.noise_at] : 0.2f;
        float lv = fminf(1.0f, log10f((float)g.t.noise_level) / 3.2f);
        for (int i = 0; i < 26 && lv > 0.05f; i++) {
            pt q;
            if (airway_point(s + 0.2f + rnd() * 1.2f, rnd() * 2.0f - 1.0f, &q))
                disc(q.x, q.y, 0.3f + 0.7f * rnd(), CZ_WHITE, 0.15f + 0.75f * lv * rnd());
        }
    }
    cz_gfx_blit(x, y, VIS_LEFT_W, VIS_LEFT_H, g.left);
}

/* ================================================================ instruments */

/* the folds from above, two cycles replayed slowly, with the area between them and the flow */
static void draw_scope(int w, int h)
{
    const float *area = g.t.glottal_area, *flow = g.t.glottal_flow;
    const int n = CH_SCOPE_POINTS;
    int at = (int)(g.phase * (float)n) % n, opened = 0;
    float hi = 0.02f, lo = INFINITY, fh = -INFINITY, fl = INFINITY;
    for (int i = 0; i < n; i++) {
        hi = fmaxf(hi, area[i]);
        lo = fminf(lo, area[i]);
        fh = fmaxf(fh, flow[i]);
        fl = fminf(fl, flow[i]);
    }
    float R = fminf((float)h * 0.44f, 36.0f), cx = R + 3, cy = (float)h / 2, len = R * 1.22f;
    float open = fminf(1.0f, area[at] / fmaxf(0.12f, hi)) * R * 0.42f, chink = fminf(R * 0.06f, lo * R * 1.6f);
    ring(cx, cy, R, R, V_BLUE_MID, 1.2f, 1.0f);
    for (int s = -1; s <= 1; s += 2) {
        float sg = (float)s;
        quad((pt){cx, cy - len / 2}, (pt){cx + sg * (open + chink), cy + len * 0.05f},
             (pt){cx + sg * chink * 0.8f, cy + len / 2}, V_WHITE, 1.6f, 1.0f);
        quad((pt){cx + sg * 3, cy - len / 2 - 2}, (pt){cx + sg * R * 0.62f, cy}, (pt){cx + sg * R * 0.22f, cy + len / 2 + 3},
             V_BLUE_MID, 1.0f, 1.0f);
        quad((pt){cx + sg * 8, cy - len / 2 - 5}, (pt){cx + sg * R * 0.92f, cy - 2},
             (pt){cx + sg * R * 0.42f, cy + len / 2 + 4}, V_BLUE_DIM, 1.0f, 1.0f);
        ring(cx + sg * R * 0.2f, cy + len / 2 + R * 0.14f, R * 0.13f, R * 0.09f, V_BLUE_MID, 1.0f, 1.0f);
    }
    float x0 = cx + R + 8, x1 = (float)w - 3, mid = (float)h / 2;
    const struct {
        const char *name;
        const float *v;
        float lo, hi, y0, y1;
        cz_color_t c;
    } band[] = {{"AREA", area, lo, hi, 9, mid - 3, V_WHITE}, {"FLOW", flow, fl, fh, mid + 9, (float)h - 4, V_AMBER}};
    for (int b = 0; b < 2; b++) {
        text((int)x1, (int)band[b].y0 - 8, band[b].name, V_LABEL, CZ_ALIGN_RIGHT);
        seg((pt){x0, band[b].y1 + 1}, (pt){x1, band[b].y1 + 1}, V_FRAME, 1.0f, 1.0f);
        pt last = {0, 0};
        for (int i = 0; i < n; i++) {
            float v = (band[b].v[i] - band[b].lo) / fmaxf(1e-9f, band[b].hi - band[b].lo);
            pt q = {lerp(x0, x1, (float)i / (float)(n - 1)), band[b].y1 - v * (band[b].y1 - band[b].y0)};
            if (i)
                seg(last, q, band[b].c, 1.3f, 1.0f);
            last = q;
        }
    }
    float px = lerp(x0, x1, (float)at / (float)(n - 1));
    seg((pt){px, 9}, (pt){px, (float)h - 3}, V_BLUE, 1.0f, 0.6f);
    for (int i = 0; i < n; i++)
        opened += area[i] > lo + 0.002f;
    char s[40];
    if (g.t.voicing > 0.2)
        snprintf(s, sizeof(s), "%d Hz  open %d%%", (int)(g.t.f0 + 0.5), opened * 100 / n);
    else
        snprintf(s, sizeof(s), "folds at rest");
    text((int)x0, 1, s, V_LABEL, CZ_ALIGN_LEFT);
}

static float spec_x(float f, float w)
{
    return 2.0f + logf(f / 80.0f) / logf(100.0f) * (w - 4.0f);
}

/* the output's harmonics under the tract's transfer function, with the formants */
static void draw_spectrum(int w, int h)
{
    transfer();
    float bot = (float)h - 10, top = 10, peak = -60.0f, high = -INFINITY;
    static const struct {
        int f;
        const char *s;
    } T[] = {{100, "100"}, {200, "200"}, {500, "500"}, {1000, "1k"}, {2000, "2k"}, {5000, "5k"}};
    for (int i = 0; i < CH_COUNT(T); i++) {
        float x = spec_x((float)T[i].f, (float)w);
        seg((pt){x, top}, (pt){x, bot}, V_FRAME, 1.0f, 1.0f);
        text((int)x, h - 8, T[i].s, V_LABEL, CZ_ALIGN_CENTER);
    }
    float ratio = powf(100.0f, 1.0f / ((float)w - 4.0f)), f = 80.0f;
    for (int i = 1; i < VIS_FFT / 2; i++)
        peak = fmaxf(peak, g.db[i]);
    for (int x = 2; x < w - 2; x++, f *= ratio) {
        float v = 1.0f - (peak - level_at(f, f * ratio)) / 62.0f;
        if (v > 0.0f)
            seg((pt){(float)x + 0.5f, bot - v * (bot - top)}, (pt){(float)x + 0.5f, bot}, V_AMBER, 1.0f, 0.55f);
    }
    for (int i = 0; i < TF_N; i++)
        high = fmaxf(high, g.tf[i]);
    pt last = {0, 0};
    for (int i = 1; i < TF_N; i++) {
        float v = 1.0f - (high - g.tf[i]) / 62.0f;
        pt q = {spec_x(TF_F0 + TF_DF * (float)i, (float)w), bot - fmaxf(0.0f, v) * (bot - top)};
        if (i > 1)
            seg(last, q, V_WHITE, 1.4f, 1.0f);
        last = q;
    }
    int right = -20;
    for (int i = 0; i < 3 && i < g.n_hz; i++) {
        char s[8];
        snprintf(s, sizeof(s), "F%d", i + 1);
        float x = spec_x(g.hz[i], (float)w);
        seg((pt){x, top}, (pt){x, top + 5}, V_GREEN, 1.5f, 1.0f);
        int lx = (int)ch_max(x, right + 14);
        text(lx, 1, s, V_GREEN, CZ_ALIGN_CENTER);
        right = lx;
    }
}

static void draw_spectrogram(int w, int h)
{
    for (int y = 0; y < h; y++) {
        const u16 *src = &g.gram[(y * VIS_RIGHT_H / h) * VIS_RIGHT_W];
        u16 *dst = &g_c.px[y * w];
        int tail = VIS_RIGHT_W - g.gram_at;
        memcpy(dst, src + g.gram_at, (size_t)tail * 2);
        memcpy(dst + tail, src, (size_t)g.gram_at * 2);
    }
    static const int T[] = {200, 1000, 4000};
    for (int i = 0; i < CH_COUNT(T); i++) {
        float y = (float)h * (1.0f - logf((float)T[i] / 80.0f) / logf(100.0f));
        char s[8];
        snprintf(s, sizeof(s), T[i] < 1000 ? "%d" : "%dk", T[i] < 1000 ? T[i] : T[i] / 1000);
        seg((pt){0, y}, (pt){4, y}, V_BLUE, 1.0f, 1.0f);
        text(6, (int)y - 3, s, V_LABEL, CZ_ALIGN_LEFT);
    }
}

/* the simulated tube: a ring per section, lit by the sound pressure, and the nose above it */
static void draw_tube(int w, int h)
{
    int n = g.t.n_ph + g.t.n_or;
    float total = (float)(g.t.ph_len + g.t.or_len), x0 = 6, x1 = (float)w - 6, sx = (x1 - x0) / fmaxf(1.0f, total);
    float axis = (float)h * 0.62f, dia = (float)h * 0.36f / 4.0f;
    float jx = x0 + (float)g.t.ph_len * sx, port = (float)g.airway->frame.velum_port;
    bool open = port > 0.02f;
    cz_color_t nose = open ? V_WHITE : V_BLUE_DIM;
    for (int s = -1; s <= 1; s += 2) {
        float o = (float)s * 4.0f;
        seg((pt){jx + o, axis - 18}, (pt){jx + o, 13 + o}, nose, 1.0f, 1.0f);
        seg((pt){jx + o, 13 + o}, (pt){x1 - 28, 13 + o}, nose, 1.0f, 1.0f);
    }
    text(w - 2, 10, "NOSE", V_LABEL, CZ_ALIGN_RIGHT);
    text((int)jx - 8, 10, open ? "velum open" : "velum shut", open ? V_WHITE : V_LABEL, CZ_ALIGN_RIGHT);
    pt up = {0, 0}, down = {0, 0};
    for (int i = 0; i < n; i++) {
        float r = 2.0f * sqrtf(fmaxf(0.0f, g.t.area[i]) / (float)CH_PI) * dia / 2.0f, x = x0 + g.s[i] * sx;
        float lv = powf(pressure_level(g.t.pressure[i]), 0.85f);
        ring(x, axis, fmaxf(1.2f, r * 0.28f), fmaxf(0.6f, r), lv > 0.02f ? heat(lv) : V_BLUE_DIM, 1.1f, 0.5f + 0.5f * lv);
        pt a = {x, axis - r}, b = {x, axis + r};
        if (i) {
            seg(up, a, V_BLUE, 1.3f, 1.0f);
            seg(down, b, V_BLUE, 1.3f, 1.0f);
        }
        up = a;
        down = b;
    }
    text(1, h - 8, "FOLDS", V_LABEL, CZ_ALIGN_LEFT);
    text((int)jx, h - 8, "VELUM", V_LABEL, CZ_ALIGN_CENTER);
    text(w - 2, h - 8, "LIPS", V_LABEL, CZ_ALIGN_RIGHT);
}

/* F2 to the left, F1 downwards, as phoneticians draw the mouth; and where the tract is now */
static void draw_vowels(int w, int h)
{
    static const struct {
        const char *ipa, *name;
    } SHOW[] = {{"i", "ee"}, {"ɪ", "ih"}, {"ɛ", "eh"}, {"æ", "ae"}, {"ɑ", "ah"}, {"ɔ", "aw"}, {"ʊ", "uh"}, {"u", "oo"},
                {"ʌ", "uh"}, {"ɝ", "er"}};
    static const float F1[3][2] = {{230, 950}, {280, 1150}, {300, 1250}}, F2[3][2] = {{700, 2700}, {800, 3200}, {900, 3500}};
#define VX(f2) (12.0f + logf(F2[g.body][1] / (f2)) / logf(F2[g.body][1] / F2[g.body][0]) * ((float)w - 24.0f))
#define VY(f1) (7.0f + logf((f1) / F1[g.body][0]) / logf(F1[g.body][1] / F1[g.body][0]) * ((float)h - 14.0f))
    transfer();
    const float a = F1[g.body][0] / F1[0][0], b = F2[g.body][0] / F2[0][0]; /* smaller heads sound higher */
    const pt frame[] = {{VX(2300 * b), VY(300 * a)}, {VX(850 * b), VY(320 * a)}, {VX(1050 * b), VY(760 * a)}, {VX(1750 * b), VY(780 * a)}};
    path(frame, 4, V_BLUE_DIM, 1.0f, 0.9f, true);
    for (int i = 0; i < CH_COUNT(SHOW); i++)
        for (int k = 0; k < ch_n_vowels; k++)
            if (ch_is(ch_vowel_table[k].ipa, SHOW[i].ipa)) {
                const uint16_t *f = ch_vowel_table[k].formant[g.body];
                text((int)VX((float)f[1]), (int)VY((float)f[0]) - 3, SHOW[i].name, V_LABEL, CZ_ALIGN_CENTER);
            }
    text(1, h - 8, "F1", V_BLUE_MID, CZ_ALIGN_LEFT);
    text(w - 1, 1, "F2", V_BLUE_MID, CZ_ALIGN_RIGHT);
    if (g.n_hz < 2)
        return;
    pt now = {(float)ch_clamp(VX(g.hz[1]), 3, w - 3), (float)ch_clamp(VY(g.hz[0]), 3, h - 3)};
    if (g.trail_n == CH_COUNT(g.trail))
        memmove(g.trail, g.trail + 1, sizeof(g.trail[0]) * (size_t)--g.trail_n);
    g.trail[g.trail_n++] = now;
    for (int i = 1; i < g.trail_n; i++)
        seg(g.trail[i - 1], g.trail[i], V_GREEN, 1.2f, 0.8f * (float)i / (float)g.trail_n);
    disc(now.x, now.y, 2.0f, V_GREEN, 1.0f);
    ring(now.x, now.y, 4.5f, 4.5f, V_GREEN, 1.0f, 0.8f);
}

void vis_instrument(int x, int y, int h, int kind)
{
    static void (*const DRAW[VIS_COUNT])(int, int) = {draw_scope, draw_spectrum, draw_spectrogram, draw_tube, draw_vowels};
    if (h > VIS_RIGHT_H + 40)
        h = VIS_RIGHT_H + 40;
    g_c = (canvas){g.right, VIS_RIGHT_W, h};
    memset(g.right, 0, (size_t)(VIS_RIGHT_W * h) * 2);
    DRAW[kind](VIS_RIGHT_W, h);
    cz_gfx_blit(x, y, VIS_RIGHT_W, h, g.right);
}
