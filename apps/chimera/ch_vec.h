/* CHIMERA for CardputerOS: four numbers at a time. The airway network runs in single precision on the Cortex-A53's
 * NEON; with CH_DOUBLE (the host tests, which compare with upstream) the same code runs in double. */
#ifndef CH_VEC_H
#define CH_VEC_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef CH_DOUBLE
typedef double ch_real;
typedef int64_t ch_int;
#define ch_sqrtr sqrt
#define ch_absr fabs
#else
typedef float ch_real;
typedef int32_t ch_int;
#define ch_sqrtr sqrtf
#define ch_absr fabsf
#endif

typedef ch_real ch_v4 __attribute__((vector_size(4 * sizeof(ch_real))));
typedef ch_int ch_m4 __attribute__((vector_size(4 * sizeof(ch_int))));
#define CH_INLINE static inline __attribute__((always_inline))

CH_INLINE ch_v4 v4_load(const ch_real *p)
{
    ch_v4 v;
    __builtin_memcpy(&v, p, sizeof(v)); /* one load: plain memcpy is a call with -ffreestanding */
    return v;
}
CH_INLINE void v4_store(ch_real *p, ch_v4 v)
{
    __builtin_memcpy(p, &v, sizeof(v));
}
CH_INLINE ch_v4 v4_all(double x)
{
    ch_real r = (ch_real)x;
    return (ch_v4){r, r, r, r};
}
CH_INLINE ch_v4 v4_pick(ch_m4 m, ch_v4 a, ch_v4 b)
{
    return (ch_v4)((m & (ch_m4)a) | (~m & (ch_m4)b));
}
CH_INLINE ch_real v4_sum(ch_v4 v)
{
    return (v[0] + v[1]) + (v[2] + v[3]);
}

/* Reciprocals, roots, least and greatest are there twice; neon is a constant where they are used. The A53's divider and
 * square root are not pipelined, so there estimates with two Newton steps (good to 23 bits) may win. An emulator computes
 * those in software and real divisions on the host's own floating point unit. The app measures which is faster. */
#if defined(__aarch64__) && !defined(CH_DOUBLE)
#include <arm_neon.h>
#define CH_NEON 1
#else
#define CH_NEON 0
#endif

CH_INLINE ch_v4 v4_inv(ch_v4 x, bool neon)
{
#if CH_NEON
    if (neon) {
        float32x4_t v = (float32x4_t)x, e = vrecpeq_f32(v);
        e = vmulq_f32(e, vrecpsq_f32(v, e));
        return (ch_v4)vmulq_f32(e, vrecpsq_f32(v, e));
    }
#endif
    (void)neon;
    return v4_all(1.0) / x;
}
/* x > 0 */
CH_INLINE ch_v4 v4_sqrt(ch_v4 x, bool neon)
{
#if CH_NEON
    float32x4_t v = (float32x4_t)x, e;
    if (!neon)
        return (ch_v4)vsqrtq_f32(v);
    e = vrsqrteq_f32(v);
    e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(v, e), e));
    e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(v, e), e));
    return (ch_v4)vmulq_f32(v, e);
#else
    (void)neon;
    return (ch_v4){ch_sqrtr(x[0]), ch_sqrtr(x[1]), ch_sqrtr(x[2]), ch_sqrtr(x[3])};
#endif
}
CH_INLINE ch_v4 v4_max(ch_v4 a, ch_v4 b, bool neon)
{
#if CH_NEON
    if (neon)
        return (ch_v4)vmaxq_f32((float32x4_t)a, (float32x4_t)b);
#endif
    (void)neon;
    return v4_pick(a > b, a, b);
}
CH_INLINE ch_v4 v4_min(ch_v4 a, ch_v4 b, bool neon)
{
#if CH_NEON
    if (neon)
        return (ch_v4)vminq_f32((float32x4_t)a, (float32x4_t)b);
#endif
    (void)neon;
    return v4_pick(a < b, a, b);
}
CH_INLINE ch_v4 v4_abs(ch_v4 a)
{
#if CH_NEON
    return (ch_v4)vabsq_f32((float32x4_t)a);
#else
    return v4_pick(a < v4_all(0.0), -a, a);
#endif
}

#endif
