/* CHIMERA for CardputerOS: maths and physical constants.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt).
 * CGS units throughout: cm, g, s; pressure in dyn/cm2, volume velocity in cm3/s. */
#ifndef CH_MATH_H
#define CH_MATH_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define CH_PI 3.14159265358979323846
#define CH_TAU (CH_PI * 2.0)

#define CH_RHO 1.14e-3     /* air density at body temperature, saturated */
#define CH_C_SOUND 35000.0 /* speed of sound in warm humid air */
#define CH_MU 1.86e-4      /* dynamic viscosity of air */
#define CH_NU (CH_MU / CH_RHO)
#define CH_RHO_C2 (CH_RHO * CH_C_SOUND * CH_C_SOUND)
#define CH_CM_H2O 980.665 /* 1 cm H2O */
#define CH_RE_CRIT 1800.0 /* onset of turbulence noise */

#define CH_COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static inline double ch_min(double a, double b)
{
    return a < b ? a : b;
}
static inline double ch_max(double a, double b)
{
    return a > b ? a : b;
}
static inline double ch_clamp(double x, double lo, double hi)
{
    return x < lo ? lo : x > hi ? hi : x;
}
static inline double ch_lerp(double a, double b, double t)
{
    return a + (b - a) * t;
}
static inline double ch_smoothstep(double e0, double e1, double x)
{
    double t = ch_clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}
/* nearest integer, halves toward +infinity */
static inline double ch_round(double x)
{
    double r = floor(x);
    return x - r >= 0.5 ? r + 1.0 : r;
}
static inline double ch_sign(double x)
{
    return x > 0.0 ? 1.0 : x < 0.0 ? -1.0 : x;
}
static inline double ch_midi_to_hz(double m)
{
    return 440.0 * pow(2.0, (m - 69.0) / 12.0);
}
static inline double ch_hz_to_midi(double f)
{
    return 69.0 + 12.0 * log2(ch_max(1e-6, f) / 440.0);
}

/* mulberry32, uniform in [0,1) */
typedef struct {
    uint32_t s;
} ch_rng;

static inline ch_rng ch_rng_new(uint32_t seed)
{
    ch_rng r = {seed ? seed : 1};
    return r;
}
static inline double ch_rng_next(ch_rng *r)
{
    r->s += 0x6d2b79f5u;
    uint32_t t = r->s;
    t = (t ^ (t >> 15)) * (t | 1u);
    t ^= t + (t ^ (t >> 7)) * (t | 61u);
    return (double)(t ^ (t >> 14)) / 4294967296.0;
}
static inline double ch_rng_bipolar(ch_rng *r)
{
    return ch_rng_next(r) * 2.0 - 1.0;
}
static inline double ch_rng_gauss(ch_rng *r)
{
    double a = ch_rng_next(r), b = ch_rng_next(r), c = ch_rng_next(r), d = ch_rng_next(r);
    return (a + b + c + d - 2.0) * 1.7320508;
}

/* one-pole smoother, time constant in samples */
typedef struct {
    double value, a;
} ch_smoother;

static inline ch_smoother ch_smoother_new(double initial, double tau)
{
    ch_smoother s = {initial, tau > 0.0 ? exp(-1.0 / tau) : 0.0};
    return s;
}
static inline double ch_smoother_step(ch_smoother *s, double target)
{
    s->value = target + (s->value - target) * s->a;
    return s->value;
}

/* 1/f-ish slow random drift, stepped at control rate, about unit variance */
typedef struct {
    double y[3], a[3];
    ch_rng rng;
} ch_drift;

static inline ch_drift ch_drift_new(double rate, double base_hz, uint32_t seed)
{
    ch_drift d = {{0}, {0}, ch_rng_new(seed)};
    double f = base_hz;
    for (int i = 0; i < 3; i++, f *= 3.0)
        d.a[i] = exp((-CH_TAU * f) / rate);
    return d;
}
static inline double ch_drift_step(ch_drift *d)
{
    double s = 0.0;
    for (int i = 0; i < 3; i++) {
        double a = d->a[i];
        d->y[i] = a * d->y[i] + sqrt(1.0 - a * a) * ch_rng_gauss(&d->rng);
        s += d->y[i] / (i + 1.0);
    }
    return s / 1.4;
}

#endif
