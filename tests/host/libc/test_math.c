/* Host test: CardputerOS libm (musl port, symbols prefixed czl_) against the
 * host libm.  Reports the maximum error in ULP per function. */
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "czl.h"

static uint64_t rs = 0x9E3779B97F4A7C15ULL;
static uint64_t rnd64(void)
{
    rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17;
    return rs;
}
static double rnd_uniform(double lo, double hi) { return lo + (hi - lo) * ((rnd64() >> 11) * 0x1p-53); }
static double rnd_bits(void) { uint64_t u = rnd64(); double d; memcpy(&d, &u, 8); return d; }
static float rnd_bitsf(void) { uint32_t u = (uint32_t)rnd64(); float f; memcpy(&f, &u, 4); return f; }

static int64_t ord64(double d)
{
    int64_t i; memcpy(&i, &d, 8);
    return i < 0 ? INT64_MIN - i : i;
}
static int32_t ord32(float f)
{
    int32_t i; memcpy(&i, &f, 4);
    return i < 0 ? INT32_MIN - i : i;
}
/* ULP distance; NaN vs NaN = 0, NaN vs number = huge */
static double ulp_d(double a, double ref)
{
    if (isnan(a) || isnan(ref)) return (isnan(a) && isnan(ref)) ? 0 : 1e30;
    int64_t x = ord64(a), y = ord64(ref);
    uint64_t d = x > y ? (uint64_t)x - (uint64_t)y : (uint64_t)y - (uint64_t)x;
    return (double)d;
}
static double ulp_f(float a, float ref)
{
    if (isnan(a) || isnan(ref)) return (isnan(a) && isnan(ref)) ? 0 : 1e30;
    int64_t x = ord32(a), y = ord32(ref);
    return (double)(x > y ? x - y : y - x);
}

static const double specials[] = {
    0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 2.0, -2.0, 3.0, 10.0, -10.0, 100.0, 1e-300, -1e-300, 1e300, -1e300,
    4.9406564584124654e-324, -4.9406564584124654e-324, 2.2250738585072014e-308, 1.7976931348623157e308,
    -1.7976931348623157e308, INFINITY, -INFINITY, NAN, M_PI, -M_PI, M_PI_2, -M_PI_2, M_PI_4, 3 * M_PI_2,
    1e22, 1e-22, 0.1, 0.7, 0.99999999, 1.00000001, 709.78, -745.13, 710.0, -746.0, 1024.0, -1075.0,
    1e6, 1e15, 2.5, -2.5, 0.25, 6.0e-8, 1.5, -1.5, 33.0, 170.6, 171.7, -0.0001, 1e-10, 0.6931471805599453,
};
#define NSPEC (sizeof(specials) / sizeof(specials[0]))

typedef double (*fn1)(double);
typedef float (*fn1f)(float);
typedef double (*fn2)(double, double);
typedef float (*fn2f)(float, float);

static int fails;
static int verbose;
static int pos_bits;   /* use |random bits| (functions whose host reference is poor for x<0) */
/* positive random doubles below 1e300 (Apple lgamma returns inf near DBL_MAX/702 although the
 * exact result is finite) */
static double pos_rnd_bits(void) { double x = fabs(rnd_bits()); return x > 1e300 ? x * 0x1p-100 : x; }

static void report(const char *name, double maxu, double lim, double worst_x, double worst_y)
{
    int bad = maxu > lim;
    if (bad || verbose)
        printf("  %-12s max %.1f ulp (limit %.0f)%s x=%a y=%a\n", name, maxu, lim, bad ? "  FAIL" : "", worst_x, worst_y);
    if (bad) fails++;
}

static void t1(const char *name, fn1 mine, fn1 ref, double lo, double hi, double lim, int n)
{
    double maxu = 0, wx = 0;
    for (int i = 0; i < (int)NSPEC + 3 * n; i++) {
        double x = i < (int)NSPEC ? specials[i] : i < (int)NSPEC + n ? rnd_uniform(lo, hi)
                 : i < (int)NSPEC + 2 * n ? (pos_bits ? pos_rnd_bits() : rnd_bits()) : rnd_uniform(-1, 1) * 1e-3;
        double u = ulp_d(mine(x), ref(x));
        if (u > maxu) { maxu = u; wx = x; }
    }
    report(name, maxu, lim, wx, 0);
}

static void t1f(const char *name, fn1f mine, fn1 refd, float lo, float hi, double lim, int n)
{
    double maxu = 0, wx = 0;
    for (int i = 0; i < (int)NSPEC + 3 * n; i++) {
        float x = i < (int)NSPEC ? (float)specials[i] : i < (int)NSPEC + n ? (float)rnd_uniform(lo, hi)
                : i < (int)NSPEC + 2 * n ? rnd_bitsf() : (float)(rnd_uniform(-1, 1) * 1e-3);
        double u = ulp_f(mine(x), (float)refd((double)x));
        if (u > maxu) { maxu = u; wx = x; }
    }
    report(name, maxu, lim, wx, 0);
}

static void t2(const char *name, fn2 mine, fn2 ref, double lo, double hi, double lim, int n)
{
    double maxu = 0, wx = 0, wy = 0;
    for (int i = 0; i < (int)(NSPEC * NSPEC) + 2 * n; i++) {
        double x, y;
        if (i < (int)(NSPEC * NSPEC)) { x = specials[i / NSPEC]; y = specials[i % NSPEC]; }
        else if (i < (int)(NSPEC * NSPEC) + n) { x = rnd_uniform(lo, hi); y = rnd_uniform(lo, hi); }
        else { x = rnd_bits(); y = rnd_bits(); }
        double u = ulp_d(mine(x, y), ref(x, y));
        if (u > maxu) { maxu = u; wx = x; wy = y; }
    }
    report(name, maxu, lim, wx, wy);
}

static void t2f(const char *name, fn2f mine, fn2 refd, float lo, float hi, double lim, int n)
{
    double maxu = 0, wx = 0, wy = 0;
    for (int i = 0; i < (int)(NSPEC * NSPEC) + 2 * n; i++) {
        float x, y;
        if (i < (int)(NSPEC * NSPEC)) { x = (float)specials[i / NSPEC]; y = (float)specials[i % NSPEC]; }
        else if (i < (int)(NSPEC * NSPEC) + n) { x = (float)rnd_uniform(lo, hi); y = (float)rnd_uniform(lo, hi); }
        else { x = rnd_bitsf(); y = rnd_bitsf(); }
        double u = ulp_f(mine(x, y), (float)refd((double)x, (double)y));
        if (u > maxu) { maxu = u; wx = x; wy = y; }
    }
    report(name, maxu, lim, wx, wy);
}

/* pow reference for float: double pow is exact enough */
#ifdef __APPLE__
static double exp10_ref(double x) { return __exp10(x); }
#else
static double exp10_ref(double x) { return pow(10.0, x); }
#endif
static double pos_only_tgamma(double x) { return tgamma(x); }

int test_math(int argc, char **argv)
{
    (void)argc; (void)argv;
    verbose = getenv("VERBOSE") != NULL;
    fails = 0;
    int N = 200000;
    printf("math: %d random inputs per function\n", 3 * N);
    t1("sqrt", czl_sqrt, sqrt, 0, 1e10, 0, N);
    t1("fabs", czl_fabs, fabs, -1e10, 1e10, 0, N);
    t1("floor", czl_floor, floor, -1e6, 1e6, 0, N);
    t1("ceil", czl_ceil, ceil, -1e6, 1e6, 0, N);
    t1("round", czl_round, round, -1e6, 1e6, 0, N);
    t1("trunc", czl_trunc, trunc, -1e6, 1e6, 0, N);
    t1("rint", czl_rint, rint, -1e6, 1e6, 0, N);
    t1("nearbyint", czl_nearbyint, nearbyint, -1e6, 1e6, 0, N);
    t1("sin", czl_sin, sin, -10, 10, 1, N);
    t1("cos", czl_cos, cos, -10, 10, 1, N);
    /* Apple libm tan/erf/erfc/lgamma(x<0) are off by several ulp themselves
     * (checked against mpmath); our results were within 1 ulp of exact. */
    t1("tan", czl_tan, tan, -10, 10, 4, N);
    t1("asin", czl_asin, asin, -1, 1, 1, N);
    t1("acos", czl_acos, acos, -1, 1, 1, N);
    t1("atan", czl_atan, atan, -10, 10, 1, N);
    t1("sinh", czl_sinh, sinh, -20, 20, 2, N);
    t1("cosh", czl_cosh, cosh, -20, 20, 2, N);
    t1("tanh", czl_tanh, tanh, -20, 20, 2, N);
    t1("asinh", czl_asinh, asinh, -20, 20, 2, N);
    t1("acosh", czl_acosh, acosh, 1, 20, 2, N);
    t1("atanh", czl_atanh, atanh, -1, 1, 2, N);
    t1("exp", czl_exp, exp, -700, 700, 1, N);
    t1("exp2", czl_exp2, exp2, -1000, 1000, 1, N);
    t1("exp10", czl_exp10, exp10_ref, -300, 300, 3, N);   /* musl exp10: <= 3 ulp */
    t1("expm1", czl_expm1, expm1, -40, 40, 1, N);
    t1("log", czl_log, log, 0, 1e5, 1, N);
    t1("log2", czl_log2, log2, 0, 1e5, 1, N);
    t1("log10", czl_log10, log10, 0, 1e5, 2, N);
    t1("log1p", czl_log1p, log1p, -1, 1e5, 1, N);
    t1("logb", czl_logb, logb, -1e5, 1e5, 0, N);
    t1("cbrt", czl_cbrt, cbrt, -1e5, 1e5, 1, N);
    t1("erf", czl_erf, erf, -6, 6, 4, N);
    t1("erfc", czl_erfc, erfc, -6, 27, 8, N);
    pos_bits = 1;
    t1("tgamma", czl_tgamma, pos_only_tgamma, 0.01, 170, 8, N);
    t1("lgamma", czl_lgamma, lgamma, 0.01, 1e5, 4, N);
    pos_bits = 0;
    t2("atan2", czl_atan2, atan2, -10, 10, 2, N);
    t2("pow", czl_pow, pow, 0, 100, 1, N);
    t2("hypot", czl_hypot, hypot, -1e3, 1e3, 1, N);
    t2("fmod", czl_fmod, fmod, -1e3, 1e3, 0, N);
    t2("remainder", czl_remainder, remainder, -1e3, 1e3, 0, N);
    t2("fdim", czl_fdim, fdim, -1e3, 1e3, 0, N);
    t2("fmin", czl_fmin, fmin, -1e3, 1e3, 0, N);
    t2("fmax", czl_fmax, fmax, -1e3, 1e3, 0, N);
    t2("copysign", czl_copysign, copysign, -1e3, 1e3, 0, N);
    t2("nextafter", czl_nextafter, nextafter, -1e3, 1e3, 0, N);

    t1f("sqrtf", czl_sqrtf, sqrt, 0, 1e10f, 0, N);
    t1f("floorf", czl_floorf, floor, -1e6f, 1e6f, 0, N);
    t1f("ceilf", czl_ceilf, ceil, -1e6f, 1e6f, 0, N);
    t1f("roundf", czl_roundf, round, -1e6f, 1e6f, 0, N);
    t1f("truncf", czl_truncf, trunc, -1e6f, 1e6f, 0, N);
    t1f("sinf", czl_sinf, sin, -10, 10, 1, N);
    t1f("cosf", czl_cosf, cos, -10, 10, 1, N);
    t1f("tanf", czl_tanf, tan, -10, 10, 1, N);
    t1f("asinf", czl_asinf, asin, -1, 1, 1, N);
    t1f("acosf", czl_acosf, acos, -1, 1, 1, N);
    t1f("atanf", czl_atanf, atan, -10, 10, 1, N);
    t1f("sinhf", czl_sinhf, sinh, -20, 20, 2, N);
    t1f("coshf", czl_coshf, cosh, -20, 20, 2, N);
    t1f("tanhf", czl_tanhf, tanh, -20, 20, 2, N);
    t1f("expf", czl_expf, exp, -100, 100, 1, N);
    t1f("exp2f", czl_exp2f, exp2, -150, 130, 1, N);
    t1f("expm1f", czl_expm1f, expm1, -20, 20, 1, N);
    t1f("logf", czl_logf, log, 0, 1e5f, 1, N);
    t1f("log2f", czl_log2f, log2, 0, 1e5f, 1, N);
    t1f("log10f", czl_log10f, log10, 0, 1e5f, 1, N);
    t1f("log1pf", czl_log1pf, log1p, -1, 1e5f, 1, N);
    t1f("cbrtf", czl_cbrtf, cbrt, -1e5f, 1e5f, 1, N);
    t1f("erff", czl_erff, erf, -6, 6, 2, N);
    t2f("atan2f", czl_atan2f, atan2, -10, 10, 2, N);
    t2f("powf", czl_powf, pow, 0, 100, 1, N);
    t2f("hypotf", czl_hypotf, hypot, -1e3f, 1e3f, 1, N);
    t2f("fmodf", czl_fmodf, fmod, -1e3f, 1e3f, 0, N);
    t2f("remainderf", czl_remainderf, remainder, -1e3f, 1e3f, 0, N);

    /* functions with integer / pointer arguments */
    int bad = 0;
    for (int i = 0; i < N; i++) {
        double x = i < (int)NSPEC ? specials[i] : (i & 1) ? rnd_bits() : rnd_uniform(-1e6, 1e6);
        int e1, e2;
        double m1 = czl_frexp(x, &e1), m2 = frexp(x, &e2);
        if (ulp_d(m1, m2) != 0 || (isfinite(x) && e1 != e2)) { if (bad++ < 5) printf("  frexp(%a) mismatch\n", x); }
        double i1, i2;
        m1 = czl_modf(x, &i1); m2 = modf(x, &i2);
        if (ulp_d(m1, m2) != 0 || ulp_d(i1, i2) != 0) { if (bad++ < 5) printf("  modf(%a) mismatch\n", x); }
        int k = (int)(rnd64() % 4200) - 2100;
        if (ulp_d(czl_ldexp(x, k), ldexp(x, k)) != 0) { if (bad++ < 5) printf("  ldexp(%a,%d) mismatch\n", x, k); }
        if (ulp_d(czl_scalbn(x, k), scalbn(x, k)) != 0) { if (bad++ < 5) printf("  scalbn(%a,%d) mismatch\n", x, k); }
        if (ulp_d(czl_scalbln(x, k), scalbln(x, k)) != 0) { if (bad++ < 5) printf("  scalbln mismatch\n"); }
        float xf = (float)x;
        if (ulp_f(czl_ldexpf(xf, k), ldexpf(xf, k)) != 0) { if (bad++ < 5) printf("  ldexpf(%a,%d) mismatch\n", xf, k); }
        int e3, e4;
        float f1 = czl_frexpf(xf, &e3), f2 = frexpf(xf, &e4);
        if (ulp_f(f1, f2) != 0 || (isfinite(xf) && e3 != e4)) { if (bad++ < 5) printf("  frexpf mismatch\n"); }
        if (isfinite(x) && fabs(x) < 1e15) {
            if (czl_lround(x) != lround(x)) { if (bad++ < 5) printf("  lround(%a) mismatch\n", x); }
            if (czl_llround(x) != llround(x)) { if (bad++ < 5) printf("  llround(%a) mismatch\n", x); }
            if (czl_lrint(x) != lrint(x)) { if (bad++ < 5) printf("  lrint(%a) mismatch\n", x); }
            if (czl_llrint(x) != llrint(x)) { if (bad++ < 5) printf("  llrint(%a) mismatch\n", x); }
            if (czl_lroundf(xf) != lroundf(xf)) { if (bad++ < 5) printf("  lroundf mismatch\n"); }
        }
        if (x != 0 && isfinite(x) && czl_ilogb(x) != ilogb(x)) { if (bad++ < 5) printf("  ilogb(%a) mismatch\n", x); }
        double y = rnd_uniform(-100, 100);
        int q1, q2;
        m1 = czl_remquo(x, y, &q1); m2 = remquo(x, y, &q2);
        if (ulp_d(m1, m2) != 0 || (isfinite(m1) && (q1 & 7) != (q2 & 7))) { if (bad++ < 5) printf("  remquo(%a,%a) mismatch %d %d\n", x, y, q1, q2); }
        double s1, c1;
        czl_sincos(x, &s1, &c1);
        if (ulp_d(s1, czl_sin(x)) != 0 || ulp_d(c1, czl_cos(x)) != 0) { if (bad++ < 5) printf("  sincos(%a) mismatch\n", x); }
        double fm = rnd_uniform(-10, 10), fz = rnd_uniform(-10, 10);
        if (ulp_d(czl_fma(x, fm, fz), fma(x, fm, fz)) != 0) { if (bad++ < 5) printf("  fma mismatch\n"); }
    }
    if (!isnan(czl_nan("")) || !isnan(czl_nanf(""))) bad++;
    if (bad) { printf("  integer/pointer-argument functions: %d mismatches  FAIL\n", bad); fails++; }

    printf("math: %s (%d failing functions)\n", fails ? "FAIL" : "ok", fails);
    return fails;
}
