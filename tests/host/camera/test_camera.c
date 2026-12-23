/* Host tests for drivers/camera/isp.c (software ISP).
 *
 * A simulated sensor turns a linear RGB scene into RAW8 Bayer frames: the
 * colour response (red 0.55, green 1, blue 0.7, as the emulator's), exposure
 * x gain scaling and the black level 16. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "isp.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_NEAR(a, b, tol) do { checks++; double a_ = (double)(a), b_ = (double)(b); \
    if (fabs(a_ - b_) > (tol)) { fails++; \
    printf("FAIL %s:%d: %s = %.3f, want %.3f (+-%g)\n", __FILE__, __LINE__, #a, a_, b_, (double)(tol)); } } while (0)

static const char *bayer_name[] = { "RGGB", "GRBG", "GBRG", "BGGR" };

/* sRGB transfer, 0..255 linear -> 0..255 */
static int srgb(int l)
{
    double v = l / 255.0;
    v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
    int o = (int)(v * 255.0 + 0.5);
    return o > 255 ? 255 : o;
}

static void rgb565(u16 c, int *r, int *g, int *b)
{
    *r = (c >> 11) << 3;
    *g = ((c >> 5) & 63) << 2;
    *b = (c & 31) << 3;
}

/* ---- output sizes -------------------------------------------------------------- */
static void test_factor(void)
{
    CHECK(isp_factor(640, 480, 320, 240) == 1);
    CHECK(isp_factor(640, 480, 160, 120) == 2);
    CHECK(isp_factor(640, 480, 80, 60) == 4);
    CHECK(isp_factor(640, 480, 640, 480) == 0);
    CHECK(isp_factor(1280, 960, 320, 240) == 2);
    CHECK(isp_factor(640, 480, 40, 30) == -1);       /* k = 8 is not supported */
    CHECK(isp_factor(640, 480, 320, 200) == -1);
    CHECK(isp_factor(641, 480, 641, 480) == -1);     /* odd sizes */
    CHECK(isp_factor(0, 0, 0, 0) == -1);
    u8 raw[16] = { 0 };
    u16 out[16];
    isp_params_t p = { 256, 256, 0, false, false };
    CHECK(isp_convert(raw, 4, 4, 4, ISP_RGGB, out, 3, 3, 6, ISP_RGB565, &p, NULL) == -CZ_EINVAL);
    CHECK(isp_convert(raw, 4, 4, 3, ISP_RGGB, out, 2, 2, 4, ISP_RGB565, &p, NULL) == -CZ_EINVAL); /* stride */
    CHECK(isp_convert(raw, 4, 4, 4, ISP_RGGB, out, 2, 2, 3, ISP_RGB565, &p, NULL) == -CZ_EINVAL); /* ostride */
    CHECK(isp_convert(raw, 4, 4, 4, ISP_RGGB, out, 2, 2, 4, 7, &p, NULL) == -CZ_EINVAL);
    CHECK(isp_convert(raw, 4, 4, 4, ISP_RGGB, out, 2, 2, 4, ISP_RGB565, NULL, NULL) == -CZ_EINVAL);
    CHECK(isp_convert(raw, 4, 4, 4, ISP_RGGB, out, 2, 2, 4, ISP_RGB565, &p, NULL) == 0);
}

/* ---- colour: flat fields through every mode and Bayer order -------------------- */
static void test_flat(void)
{
    enum { W = 64, H = 48 };
    static const u8 colours[][3] = { { 200, 40, 10 }, { 10, 180, 30 }, { 20, 60, 220 }, { 128, 128, 128 },
                                     { 0, 0, 0 }, { 249, 249, 249 } };
    u8 *rgb = malloc(W * H * 3), *raw = malloc(W * H);
    u16 *out = malloc(W * H * 2);
    u8 *grey = malloc(W * H);
    for (unsigned ci = 0; ci < sizeof(colours) / 3; ci++) {
        for (int i = 0; i < W * H; i++)
            memcpy(rgb + i * 3, colours[ci], 3);
        for (int bayer = 0; bayer < 4; bayer++) {
            isp_mosaic(rgb, W, H, bayer, raw);
            isp_params_t p = { 256, 256, 0, false, false };
            static const u32 sizes[][2] = { { W, H }, { W / 2, H / 2 }, { W / 4, H / 4 }, { W / 8, H / 8 } };
            for (int si = 0; si < 4; si++) {
                u32 ow = sizes[si][0], oh = sizes[si][1];
                isp_stats_t st;
                CHECK(isp_convert(raw, W, H, W, bayer, out, ow, oh, ow * 2, ISP_RGB565, &p, &st) == 0);
                int bad = 0;
                for (u32 i = 0; i < ow * oh; i++) {
                    int r, g, b;
                    rgb565(out[i], &r, &g, &b);
                    if (abs(r - (srgb(colours[ci][0]) & ~7)) > 0 || abs(g - (srgb(colours[ci][1]) & ~3)) > 0 ||
                        abs(b - (srgb(colours[ci][2]) & ~7)) > 0)
                        bad++;
                }
                CHECK(bad == 0);
                if (bad)
                    printf("  colour %u %s %ux%u: %d wrong pixels\n", ci, bayer_name[bayer], ow, oh, bad);
                CHECK(st.n_all == ow * oh);
                CHECK(st.n == ow * oh);
                CHECK(st.sum_luma == (u64)colours[ci][1] * ow * oh);
                CHECK(st.sum_r == (u64)colours[ci][0] * ow * oh);
                CHECK(st.sum_b == (u64)colours[ci][2] * ow * oh);
                /* grey output = luma of the gamma values */
                CHECK(isp_convert(raw, W, H, W, bayer, grey, ow, oh, ow, ISP_GRAY8, &p, NULL) == 0);
                int want = (77 * srgb(colours[ci][0]) + 150 * srgb(colours[ci][1]) + 29 * srgb(colours[ci][2])) >> 8;
                CHECK(grey[0] == want && grey[ow * oh - 1] == want);
            }
        }
    }
    /* neutral detection: the grey field is neutral, the coloured ones are not */
    for (int i = 0; i < W * H; i++)
        memcpy(rgb + i * 3, colours[3], 3);
    isp_mosaic(rgb, W, H, ISP_RGGB, raw);
    isp_params_t p = { 256, 256, 0, false, false };
    isp_stats_t st;
    isp_convert(raw, W, H, W, ISP_RGGB, out, W / 2, H / 2, W, ISP_RGB565, &p, &st);
    CHECK(st.n_neutral == st.n_all);
    for (int i = 0; i < W * H; i++)
        memcpy(rgb + i * 3, colours[0], 3);
    isp_mosaic(rgb, W, H, ISP_RGGB, raw);
    isp_convert(raw, W, H, W, ISP_RGGB, out, W / 2, H / 2, W, ISP_RGB565, &p, &st);
    CHECK(st.n_neutral == 0);
    free(rgb); free(raw); free(out); free(grey);
}

/* ---- in parts (the worker cores): same pixels and sums as in one go ------------- */
static void test_rows(void)
{
    enum { W = 64, H = 48 };
    static u8 raw[W * H];
    static u16 a[W * H], b[W * H];
    u32 seed = 99;
    for (int i = 0; i < W * H; i++)
        raw[i] = (u8)((seed = seed * 1103515245u + 12345u) >> 16);
    static const u32 sizes[][2] = { { W, H }, { W / 2, H / 2 }, { W / 4, H / 4 }, { W / 8, H / 8 } };
    for (int si = 0; si < 4; si++)
        for (int flip = 0; flip < 2; flip++)
            for (u32 parts = 1; parts <= 16; parts++) {
                u32 ow = sizes[si][0], oh = sizes[si][1];
                isp_params_t p = { 400, 300, 16, flip, flip };
                isp_stats_t one, sum, st;
                memset(a, 0x55, sizeof(a));
                memset(b, 0x55, sizeof(b));
                CHECK(isp_convert(raw, W, H, W, ISP_GRBG, a, ow, oh, ow * 2, ISP_RGB565, &p, &one) == 0);
                isp_job_t j;
                CHECK(isp_begin(&j, raw, W, H, W, ISP_GRBG, b, ow, oh, ow * 2, ISP_RGB565, &p) == 0);
                memset(&sum, 0, sizeof(sum));
                for (u32 i = parts; i-- > 0;) {
                    isp_rows(&j, oh * i / parts, oh * (i + 1) / parts, &st);
                    isp_stats_add(&sum, &st);
                }
                CHECK(!memcmp(a, b, sizeof(a)));
                CHECK(sum.sum_r == one.sum_r && sum.sum_g == one.sum_g && sum.sum_b == one.sum_b && sum.n == one.n);
                CHECK(sum.sum_nr == one.sum_nr && sum.sum_ng == one.sum_ng && sum.sum_nb == one.sum_nb);
                CHECK(sum.n_neutral == one.n_neutral && sum.sum_luma == one.sum_luma && sum.n_all == one.n_all);
                CHECK(sum.saturated == one.saturated && sum.out_luma_sum == one.out_luma_sum);
            }
}

/* ---- black level, white balance, saturation ----------------------------------- */
static void test_levels(void)
{
    enum { W = 16, H = 16 };
    u8 raw[W * H];
    u16 out[W * H];
    isp_stats_t st;
    /* the black level is black, everything below it too */
    memset(raw, 16, sizeof(raw));
    raw[0] = 3;
    isp_params_t p = { 256, 256, 16, false, false };
    CHECK(isp_convert(raw, W, H, W, ISP_RGGB, out, W, H, W * 2, ISP_RGB565, &p, &st) == 0);
    CHECK(out[0] == 0 && out[W * H - 1] == 0);
    CHECK(st.sum_luma == 0);
    /* full scale stays full scale after the black level */
    memset(raw, 255, sizeof(raw));
    CHECK(isp_convert(raw, W, H, W, ISP_RGGB, out, W / 2, H / 2, W, ISP_RGB565, &p, &st) == 0);
    CHECK(out[0] == 0xFFFF);
    CHECK(st.saturated == st.n_all && st.n == 0);
    /* mid grey 16 + 100: linear 100 * 255 / 239 = 106 */
    memset(raw, 116, sizeof(raw));
    CHECK(isp_convert(raw, W, H, W, ISP_RGGB, out, W / 2, H / 2, W, ISP_RGB565, &p, &st) == 0);
    CHECK(st.sum_luma == 106u * st.n_all);
    /* white balance gains scale red and blue only, and clip */
    isp_params_t wb = { 512, 128, 16, false, false };
    CHECK(isp_convert(raw, W, H, W, ISP_RGGB, out, W / 2, H / 2, W, ISP_RGB565, &wb, &st) == 0);
    int r, g, b;
    rgb565(out[0], &r, &g, &b);
    CHECK(r == (srgb(212) & ~7) && g == (srgb(106) & ~3) && b == (srgb(53) & ~7));
    memset(raw, 200, sizeof(raw));
    CHECK(isp_convert(raw, W, H, W, ISP_RGGB, out, W / 2, H / 2, W, ISP_RGB565, &wb, &st) == 0);
    rgb565(out[0], &r, &g, &b);
    CHECK(r == 248);                                    /* clipped at 255 */
    /* the mean output brightness */
    CHECK(isp_mean_luma(&st) == (u8)(st.out_luma_sum / st.n_all));
    CHECK(isp_mean_luma(NULL) == 0);
}

/* ---- geometry: flips, quadrant layout, edges --------------------------------- */
static void test_geometry(void)
{
    enum { W = 32, H = 24 };
    u8 rgb[W * H * 3], raw[W * H];
    u16 out[W * H];
    /* left half red, right half blue; top rows a bit brighter */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            u8 *px = rgb + (y * W + x) * 3;
            u8 v = y < H / 2 ? 200 : 100;
            px[0] = x < W / 2 ? v : 0;
            px[1] = 0;
            px[2] = x < W / 2 ? 0 : v;
        }
    for (int bayer = 0; bayer < 4; bayer++) {
        isp_mosaic(rgb, W, H, bayer, raw);
        for (int f = 0; f < 4; f++) {
            isp_params_t p = { 256, 256, 0, f & 1, (f >> 1) & 1 };
            static const u32 ows[] = { W, W / 2, W / 4 };
            for (int si = 0; si < 3; si++) {
                u32 ow = ows[si], oh = ow * H / W;
                CHECK(isp_convert(raw, W, H, W, bayer, out, ow, oh, ow * 2, ISP_RGB565, &p, NULL) == 0);
                /* corners: away from the colour edge in the bilinear case */
                u16 tl = out[0], tr = out[ow - 1], bl = out[(oh - 1) * ow], br = out[oh * ow - 1];
                int r, g, b;
                rgb565(p.hflip ? tr : tl, &r, &g, &b);
                CHECK(r > 0 && b == 0);
                rgb565(p.hflip ? tl : tr, &r, &g, &b);
                CHECK(b > 0 && r == 0);
                int top, bottom;
                rgb565(p.vflip ? bl : tl, &r, &g, &b); top = r + b;
                rgb565(p.vflip ? tl : bl, &r, &g, &b); bottom = r + b;
                CHECK(top > bottom);
                (void)br;
            }
        }
    }
    /* bilinear on a 2x2 frame (every neighbour is a reflection) stays in bounds */
    u8 tiny[4] = { 10, 20, 30, 40 };
    u16 o[4];
    isp_params_t p = { 256, 256, 0, false, false };
    CHECK(isp_convert(tiny, 2, 2, 2, ISP_RGGB, o, 2, 2, 4, ISP_RGB565, &p, NULL) == 0);
    /* a larger stride than the width */
    u8 padded[4 * 8];
    memset(padded, 0xEE, sizeof(padded));
    for (int y = 0; y < 4; y++)
        memset(padded + y * 8, 100, 4);
    CHECK(isp_convert(padded, 4, 4, 8, ISP_RGGB, o, 2, 2, 4, ISP_RGB565, &p, NULL) == 0);
    CHECK(o[0] == o[3]);
    int r, g, b;
    rgb565(o[0], &r, &g, &b);
    CHECK(r == (srgb(100) & ~7) && g == (srgb(100) & ~3));
}

/* ---- simulated sensor ------------------------------------------------------- */
enum { SW = 160, SH = 120 };
static const double response[3] = { 0.55, 1.0, 0.7 };

/* a scene with sky, grass, a beige wall, a grey card and a white patch */
static void scene(double *lin)
{
    for (int y = 0; y < SH; y++)
        for (int x = 0; x < SW; x++) {
            double *c = lin + (y * SW + x) * 3;
            double v = (double)y / SH, u = (double)x / SW;
            if (v < 0.4) { c[0] = 0.25; c[1] = 0.45; c[2] = 0.85; }
            else if (v > 0.75) { c[0] = 0.10; c[1] = 0.32; c[2] = 0.07; }
            else if (u < 0.5) { c[0] = 0.70; c[1] = 0.62; c[2] = 0.45; }
            else if (u < 0.75) { c[0] = c[1] = c[2] = 0.18; }
            else { c[0] = c[1] = c[2] = 0.85; }
        }
}

/* raw = black + scene * response * (exposure x gain) / 10 ms, + saturation */
static void expose(const double *lin, double light, u32 exp_us, u32 gain_x256, u8 *raw)
{
    double f = light * exp_us * (gain_x256 / 256.0) / 10000.0;
    for (int y = 0; y < SH; y++)
        for (int x = 0; x < SW; x++) {
            int ch = (y & 1) ? ((x & 1) ? 2 : 1) : ((x & 1) ? 1 : 0);    /* RGGB */
            double v = 16.0 + lin[(y * SW + x) * 3 + ch] * response[ch] * 239.0 * f;
            raw[y * SW + x] = (u8)(v > 255 ? 255 : v + 0.5);
        }
}

static void test_awb(void)
{
    double *lin = malloc(SW * SH * 3 * sizeof(double));
    u8 *raw = malloc(SW * SH);
    u16 *out = malloc(SW * SH * 2);
    scene(lin);
    expose(lin, 1.0, 6000, 256, raw);
    isp_stats_t st;
    /* from unity gains, the daylight prior the camera starts from and
     * guesses up to ~40 % off it settles on the grey patches: 256 / response */
    static const u16 starts[][2] = { { 256, 256 }, { 410, 384 }, { 300, 400 }, { 560, 220 }, { 520, 560 } };
    for (int s = 0; s < 5; s++) {
        isp_params_t p = { starts[s][0], starts[s][1], 16, false, false };
        for (int i = 0; i < 60; i++) {
            isp_convert(raw, SW, SH, SW, ISP_RGGB, out, SW / 2, SH / 2, SW, ISP_RGB565, &p, &st);
            isp_awb_update(&p, &st);
        }
        CHECK_NEAR(p.r_gain, 256 / response[0], 256 / response[0] * 0.04);
        CHECK_NEAR(p.b_gain, 256 / response[2], 256 / response[2] * 0.04);
        if (fails)
            printf("  start %u/%u -> %u/%u\n", starts[s][0], starts[s][1], p.r_gain, p.b_gain);
    }
    /* A guess far off (much bluer light) locks onto the beige wall, which
     * then looks grey: grey world cannot tell a beige wall in daylight from a
     * grey card under warm light.  That is why the camera starts from the
     * sensor's daylight prior.  The gains stay in range. */
    {
        isp_params_t p = { 330, 560, 16, false, false };
        for (int i = 0; i < 60; i++) {
            isp_convert(raw, SW, SH, SW, ISP_RGGB, out, SW / 2, SH / 2, SW, ISP_RGB565, &p, &st);
            isp_awb_update(&p, &st);
        }
        CHECK(p.r_gain >= 128 && p.r_gain <= 1024 && p.b_gain >= 128 && p.b_gain <= 1024);
    }
    /* nothing neutral in view (grass only): slow plain grey world, bounded */
    for (int i = 0; i < SW * SH; i++) {
        lin[i * 3] = 0.10; lin[i * 3 + 1] = 0.32; lin[i * 3 + 2] = 0.07;
    }
    expose(lin, 1.0, 6000, 256, raw);
    isp_params_t p = { 466, 366, 16, false, false };
    isp_convert(raw, SW, SH, SW, ISP_RGGB, out, SW / 2, SH / 2, SW, ISP_RGB565, &p, &st);
    CHECK(st.n_neutral == 0);
    u16 r0 = p.r_gain;
    isp_awb_update(&p, &st);
    CHECK(p.r_gain > r0 && p.r_gain - r0 < (1024 - r0) * 0.06);       /* rate 0.05 */
    for (int i = 0; i < 400; i++) {
        isp_convert(raw, SW, SH, SW, ISP_RGGB, out, SW / 2, SH / 2, SW, ISP_RGB565, &p, &st);
        isp_awb_update(&p, &st);
    }
    CHECK(p.r_gain <= 1024 && p.b_gain <= 1024 && p.r_gain >= 128 && p.b_gain >= 128);
    /* too dark: no change */
    memset(raw, 16, SW * SH);
    p = (isp_params_t){ 400, 300, 16, false, false };
    isp_convert(raw, SW, SH, SW, ISP_RGGB, out, SW / 2, SH / 2, SW, ISP_RGB565, &p, &st);
    CHECK(!isp_awb_update(&p, &st));
    CHECK(p.r_gain == 400 && p.b_gain == 300);
    CHECK(!isp_awb_update(&p, NULL));
    free(lin); free(raw); free(out);
}

static void test_ae(void)
{
    double *lin = malloc(SW * SH * 3 * sizeof(double));
    u8 *raw = malloc(SW * SH);
    u16 *out = malloc(SW * SH * 2);
    scene(lin);
    isp_params_t p = { 466, 366, 16, false, false };
    isp_stats_t st;
    static const double lights[] = { 1.0, 8.0, 0.05, 0.002 };
    for (int li = 0; li < 4; li++) {
        isp_ae_t ae = { 10000, 256, 100, 66000, 16 * 256, 46 };
        int changes = 0;
        for (int i = 0; i < 40; i++) {
            expose(lin, lights[li], ae.exposure_us, ae.gain_x256, raw);
            isp_convert(raw, SW, SH, SW, ISP_RGGB, out, SW / 2, SH / 2, SW, ISP_RGB565, &p, &st);
            changes += isp_ae_update(&ae, &st);
        }
        double mean = (double)st.sum_luma / st.n_all;
        CHECK(ae.exposure_us >= ae.exp_min_us && ae.exposure_us <= ae.exp_max_us);
        CHECK(ae.gain_x256 >= 256 && ae.gain_x256 <= ae.gain_max_x256);
        if (lights[li] >= 0.004) {
            /* settled near the target, inside the dead band */
            CHECK(mean > 46 * 0.85 && mean < 46 * 1.15);
            CHECK(changes < 20);
            /* gain only when the exposure is at its limit */
            CHECK(ae.gain_x256 == 256 || ae.exposure_us == ae.exp_max_us);
        } else {
            /* too dark for the range: everything at the maximum */
            CHECK(ae.exposure_us == ae.exp_max_us && ae.gain_x256 == ae.gain_max_x256);
        }
        if (fails)
            printf("  light %.3f: exposure %u us gain %u mean %.1f\n", lights[li], ae.exposure_us,
                   ae.gain_x256, mean);
    }
    /* clipped highlights pull the exposure down even with a dark mean */
    for (int i = 0; i < SW * SH * 3; i++)
        lin[i] = (i / 3) % 10 == 0 ? 5.0 : 0.02;
    isp_ae_t ae = { 10000, 256, 100, 66000, 16 * 256, 46 };
    expose(lin, 1.0, ae.exposure_us, ae.gain_x256, raw);
    isp_convert(raw, SW, SH, SW, ISP_RGGB, out, SW / 2, SH / 2, SW, ISP_RGB565, &p, &st);
    CHECK(st.saturated * 100 > st.n_all * 3);
    CHECK(isp_ae_update(&ae, &st));
    CHECK(ae.exposure_us < 10000);
    /* no statistics: nothing happens */
    isp_ae_t keep = ae;
    CHECK(!isp_ae_update(&ae, NULL));
    CHECK(memcmp(&ae, &keep, sizeof(ae)) == 0);
    free(lin); free(raw); free(out);
}

int main(void)
{
    test_factor();
    test_flat();
    test_rows();
    test_levels();
    test_geometry();
    test_awb();
    test_ae();
    printf("camera host tests: %d checks, %d failures\n", checks, fails);
    printf(fails ? "FAILED\n" : "PASSED\n");
    return fails ? 1 : 0;
}
