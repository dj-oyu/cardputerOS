/* Portable helpers of the player service (also built on the host for
 * tests/host/music): spectrum analyser, natural sort, small PRNG. */
#pragma once
#include <cz/types.h>

#define CZP_FFT_N     512
#define CZP_BANDS     16

typedef struct {
    float win[CZP_FFT_N];             /* Hann window */
    float cs[CZP_FFT_N / 2], sn[CZP_FFT_N / 2];
    u16   rev[CZP_FFT_N];
    u16   edge[CZP_BANDS + 1];        /* FFT bin edges of the bands */
    float re[CZP_FFT_N], im[CZP_FFT_N];
} czp_spectrum_t;

void czp_spectrum_init(czp_spectrum_t *s);
/* 16 log-spaced bands (~86 Hz .. 22 kHz at 44.1 kHz), 0..255 (-50..0 dB with a
 * +0.8 dB/band tilt so pink-ish music looks flat).  Uses the first
 * CZP_FFT_N frames of pcm (zero padded if fewer). */
void czp_spectrum_compute(czp_spectrum_t *s, const i16 *pcm, int frames, int ch, u8 out[CZP_BANDS]);

/* Natural, case-insensitive compare ("track2" < "Track10"). */
int  czp_natcmp(const char *a, const char *b);

/* xorshift32 PRNG */
u32  czp_rand(u32 *state);

/* Fast float log2 (|error| < 0.01), x > 0. */
float czp_log2f(float x);
/* sin(x) for |x| <= ~10 (init-time use). */
float czp_sinf(float x);
