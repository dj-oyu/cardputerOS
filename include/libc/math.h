/* CardputerOS libm (lib/libc/math, ported from musl 1.2.5).
 * double and float versions; long double functions are not provided
 * (long double is 128-bit software float on AArch64 — avoid it).
 *
 * Classification macros use GCC builtins (type generic).  Simple functions
 * that map to a single AArch64 instruction (sqrt, fabs, floor, ceil, trunc,
 * round, rint, nearbyint, fmin, fmax, copysign) are routed to
 * __builtin_* so that they are inlined even though every module is compiled
 * with -ffreestanding (which implies -fno-builtin).  Define
 * CZ_LIBM_NO_BUILTINS before including <math.h> to get plain calls. */
#ifndef _CZ_LIBC_MATH_H
#define _CZ_LIBC_MATH_H

#ifdef __cplusplus
extern "C" {
#endif

typedef float  float_t;
typedef double double_t;

#define HUGE_VAL   __builtin_huge_val()
#define HUGE_VALF  __builtin_huge_valf()
#define HUGE_VALL  __builtin_huge_vall()
#ifndef INFINITY       /* C23 <float.h> defines these too */
#define INFINITY   __builtin_inff()
#endif
#ifndef NAN
#define NAN        __builtin_nanf("")
#endif

#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4

#define FP_ILOGBNAN (-1 - 0x7fffffff)
#define FP_ILOGB0   FP_ILOGBNAN

#define MATH_ERRNO     1
#define MATH_ERREXCEPT 2
#define math_errhandling 2   /* errors are reported through FP exceptions, errno is not set */

#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, (x))
#define isnan(x)      __builtin_isnan(x)
#define isinf(x)      __builtin_isinf(x)
#define isfinite(x)   __builtin_isfinite(x)
#define isnormal(x)   __builtin_isnormal(x)
#define signbit(x)    __builtin_signbit(x)
#define isgreater(x, y)      __builtin_isgreater(x, y)
#define isgreaterequal(x, y) __builtin_isgreaterequal(x, y)
#define isless(x, y)         __builtin_isless(x, y)
#define islessequal(x, y)    __builtin_islessequal(x, y)
#define islessgreater(x, y)  __builtin_islessgreater(x, y)
#define isunordered(x, y)    __builtin_isunordered(x, y)

#define M_E        2.7182818284590452354   /* e */
#define M_LOG2E    1.4426950408889634074   /* log_2 e */
#define M_LOG10E   0.43429448190325182765  /* log_10 e */
#define M_LN2      0.69314718055994530942  /* log_e 2 */
#define M_LN10     2.30258509299404568402  /* log_e 10 */
#define M_PI       3.14159265358979323846  /* pi */
#define M_PI_2     1.57079632679489661923  /* pi/2 */
#define M_PI_4     0.78539816339744830962  /* pi/4 */
#define M_1_PI     0.31830988618379067154  /* 1/pi */
#define M_2_PI     0.63661977236758134308  /* 2/pi */
#define M_2_SQRTPI 1.12837916709551257390  /* 2/sqrt(pi) */
#define M_SQRT2    1.41421356237309504880  /* sqrt(2) */
#define M_SQRT1_2  0.70710678118654752440  /* 1/sqrt(2) */
#define M_TAU      6.28318530717958647692  /* 2*pi */

extern int signgam;

double acos(double);
float  acosf(float);
double acosh(double);
float  acoshf(float);
double asin(double);
float  asinf(float);
double asinh(double);
float  asinhf(float);
double atan(double);
float  atanf(float);
double atan2(double, double);
float  atan2f(float, float);
double atanh(double);
float  atanhf(float);
double cbrt(double);
float  cbrtf(float);
double ceil(double);
float  ceilf(float);
double copysign(double, double);
float  copysignf(float, float);
double cos(double);
float  cosf(float);
double cosh(double);
float  coshf(float);
double erf(double);
float  erff(float);
double erfc(double);
float  erfcf(float);
double exp(double);
float  expf(float);
double exp2(double);
float  exp2f(float);
double exp10(double);
float  exp10f(float);
double expm1(double);
float  expm1f(float);
double fabs(double);
float  fabsf(float);
double fdim(double, double);
float  fdimf(float, float);
double floor(double);
float  floorf(float);
double fma(double, double, double);
float  fmaf(float, float, float);
double fmax(double, double);
float  fmaxf(float, float);
double fmin(double, double);
float  fminf(float, float);
double fmod(double, double);
float  fmodf(float, float);
double frexp(double, int *);
float  frexpf(float, int *);
double hypot(double, double);
float  hypotf(float, float);
int    ilogb(double);
int    ilogbf(float);
double ldexp(double, int);
float  ldexpf(float, int);
double lgamma(double);
float  lgammaf(float);
double lgamma_r(double, int *);
float  lgammaf_r(float, int *);
long long llrint(double);
long long llrintf(float);
long long llround(double);
long long llroundf(float);
double log(double);
float  logf(float);
double log10(double);
float  log10f(float);
double log1p(double);
float  log1pf(float);
double log2(double);
float  log2f(float);
double logb(double);
float  logbf(float);
long   lrint(double);
long   lrintf(float);
long   lround(double);
long   lroundf(float);
double modf(double, double *);
float  modff(float, float *);
double nan(const char *);
float  nanf(const char *);
double nearbyint(double);
float  nearbyintf(float);
double nextafter(double, double);
float  nextafterf(float, float);
double pow(double, double);
float  powf(float, float);
double remainder(double, double);
float  remainderf(float, float);
double remquo(double, double, int *);
float  remquof(float, float, int *);
double rint(double);
float  rintf(float);
double round(double);
float  roundf(float);
double scalbln(double, long);
float  scalblnf(float, long);
double scalbn(double, int);
float  scalbnf(float, int);
double sin(double);
float  sinf(float);
void   sincos(double, double *, double *);
void   sincosf(float, float *, float *);
double sinh(double);
float  sinhf(float);
double sqrt(double);
float  sqrtf(float);
double tan(double);
float  tanf(float);
double tanh(double);
float  tanhf(float);
double tgamma(double);
float  tgammaf(float);
double trunc(double);
float  truncf(float);

#if !defined(CZ_LIBM_NO_BUILTINS) && !defined(CZ_LIBM_IMPL) && defined(__GNUC__)
#define sqrt(x)        __builtin_sqrt(x)
#define sqrtf(x)       __builtin_sqrtf(x)
#define fabs(x)        __builtin_fabs(x)
#define fabsf(x)       __builtin_fabsf(x)
#define floor(x)       __builtin_floor(x)
#define floorf(x)      __builtin_floorf(x)
#define ceil(x)        __builtin_ceil(x)
#define ceilf(x)       __builtin_ceilf(x)
#define trunc(x)       __builtin_trunc(x)
#define truncf(x)      __builtin_truncf(x)
#define round(x)       __builtin_round(x)
#define roundf(x)      __builtin_roundf(x)
#define rint(x)        __builtin_rint(x)
#define rintf(x)       __builtin_rintf(x)
#define nearbyint(x)   __builtin_nearbyint(x)
#define nearbyintf(x)  __builtin_nearbyintf(x)
#define fmin(x, y)     __builtin_fmin(x, y)
#define fminf(x, y)    __builtin_fminf(x, y)
#define fmax(x, y)     __builtin_fmax(x, y)
#define fmaxf(x, y)    __builtin_fmaxf(x, y)
#define copysign(x, y) __builtin_copysign(x, y)
#define copysignf(x, y) __builtin_copysignf(x, y)
#endif

#ifdef __cplusplus
}
#endif
#endif
