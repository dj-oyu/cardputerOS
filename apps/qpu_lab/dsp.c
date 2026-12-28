/* Independent signal windows per SIMD lane. Loops run at assembly time. */
#include "lab.h"

/* Power of the upper output of a radix-2 butterfly: |A + W B|^2. */
static void fftpower(qpu_asm_t *a)
{
    qa_mov(a, QPU_COND_ALWAYS, QR_R2, QRA(4));
    qa_mov(a, QPU_COND_ALWAYS, QR_R3, QRA(5));
    qa_fmul(a, QR_R0, QR_R2, QRA(2));
    qa_fmul(a, QR_R1, QR_R3, QRA(3));
    qa_fsub(a, QR_R0, QR_R0, QR_R1);
    qa_fadd(a, QR_R0, QR_R0, QRA(0));
    qa_fmul(a, QR_R1, QR_R2, QRA(3));
    qa_fmul(a, QR_R2, QR_R3, QRA(2));
    qa_fadd(a, QR_R1, QR_R1, QR_R2);
    qa_fadd(a, QR_R1, QR_R1, QRA(1));
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fmul(a, QR_R1, QR_R1, QR_R1);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
}

static float fftpower_ref(const float *x)
{
    double re = x[0] + (double)x[2]*x[4] - (double)x[3]*x[5];
    double im = x[1] + (double)x[3]*x[4] + (double)x[2]*x[5];
    return (float)(re*re + im*im);
}

/* Fold a symmetric low-pass filter around its central sample. */
static void fir9(qpu_asm_t *a)
{
    static const float taps[] = { 1, 8, 28, 56, 70 };
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, taps[4]/256);
    qa_fmul(a, QR_R0, QR_R0, QRA(4));
    for (int i = 0; i < 4; ++i) {
        qa_mov(a, QPU_COND_ALWAYS, QR_R1, QRA(i));
        qa_fadd(a, QR_R1, QR_R1, QRA(8-i));
        qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, taps[i]/256);
        qa_fmul(a, QR_R1, QR_R1, QR_R2);
        qa_fadd(a, QR_R0, QR_R0, QR_R1);
    }
}

static float fir9_ref(const float *x)
{
    double y[9];
    for (int i = 0; i < 9; ++i)
        y[i] = x[i];
    for (int n = 8; n > 0; --n)
        for (int i = 0; i < n; ++i)
            y[i] = .5*(y[i] + y[i+1]);
    return (float)y[0];
}

/* A double pole at 0.5. r0, r1 hold the two previous outputs. */
static void biquad(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, 0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R3, .25f);
    for (int i = 0; i < 9; ++i) {
        qa_fsub(a, QR_R2, QRA(i), QR_R1);
        qa_fmul(a, QR_R2, QR_R2, QR_R3);
        qa_mov(a, QPU_COND_ALWAYS, QR_R1, QR_R0);
        qa_fadd(a, QR_R0, QR_R0, QR_R2);
    }
}

static float biquad_ref(const float *x)
{
    double y = 0;
    for (int i = 0; i < 9; ++i)
        y += (i+1)*(double)x[8-i] / (4 << i);
    return (float)y;
}

/* Six-point DFT bin 1. 2*cos(pi/3) = 1 eliminates a multiplication. */
static void goertzel(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, 0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0);
    for (int i = 0; i < 6; ++i) {
        qa_fsub(a, QR_R2, QR_R0, QR_R1);
        qa_mov(a, QPU_COND_ALWAYS, QR_R1, QR_R0);
        qa_fadd(a, QR_R0, QR_R2, QRA(i));
    }
    qa_fmul(a, QR_R2, QR_R0, QR_R1);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fmul(a, QR_R1, QR_R1, QR_R1);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fsub(a, QR_R0, QR_R0, QR_R2);
}

static float goertzel_ref(const float *x)
{
    double re = x[0] - (double)x[3] + .5*((double)x[1] - x[2] - x[4] + x[5]);
    double im = (double)x[1] + x[2] - x[4] - x[5];
    return (float)(re*re + .75*im*im);
}

/* Cubic Hermite resampling between x1 and x2 using centred slopes. */
static void cubic(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R3, .5f);
    qa_fmul(a, QR_R0, QRA(4), QR_R3);
    qa_fadd(a, QRB(0), QR_R0, QR_R3);           /* t */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QRA(2));
    qa_fsub(a, QR_R1, QR_R0, QRA(0));
    qa_fmul(a, QRB(1), QR_R1, QR_R3);           /* m1 */
    qa_fsub(a, QR_R0, QR_R0, QRA(1));          /* delta */
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, QRA(3));
    qa_fsub(a, QR_R1, QR_R1, QRA(1));
    qa_fmul(a, QR_R1, QR_R1, QR_R3);           /* m2 */
    qa_fsub(a, QR_R2, QRB(1), QR_R0);
    qa_fsub(a, QR_R1, QR_R1, QR_R0);
    qa_fadd(a, QR_R1, QR_R1, QR_R2);           /* a3 */
    qa_fsub(a, QR_R0, QR_R0, QRB(1));
    qa_fsub(a, QR_R0, QR_R0, QR_R1);           /* a2 */
    qa_fmul(a, QR_R1, QR_R1, QRB(0));
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fmul(a, QR_R0, QR_R0, QRB(0));
    qa_fadd(a, QR_R0, QR_R0, QRB(1));
    qa_fmul(a, QR_R0, QR_R0, QRB(0));
    qa_fadd(a, QR_R0, QR_R0, QRA(1));
}

static float cubic_ref(const float *x)
{
    double t = .5*(1 + (double)x[4]), u = 1-t;
    return (float)(u*u*(1+2*t)*x[1] + t*t*(1+2*u)*x[2]
                   + .5*t*u*(u*(x[2]-x[0]) - t*(x[3]-x[1])));
}

/* Energy of the four finest-scale orthonormal Haar coefficients. */
static void haar(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, 0);
    for (int i = 0; i < 8; i += 2) {
        qa_mov(a, QPU_COND_ALWAYS, QR_R1, QRA(i));
        qa_fsub(a, QR_R1, QR_R1, QRA(i+1));
        qa_fmul(a, QR_R1, QR_R1, QR_R1);
        qa_fadd(a, QR_R0, QR_R0, QR_R1);
    }
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, .5f);
    qa_fmul(a, QR_R0, QR_R0, QR_R1);
}

static float haar_ref(const float *x)
{
    double e = 0;
    for (int i = 0; i < 8; i += 2) {
        double d = (x[i] - (double)x[i+1]) * .7071067811865475;
        e += d*d;
    }
    return (float)e;
}

static void autocorr(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, 0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, 0);
    for (int i = 0; i < 8; ++i) {
        int acc = i & 1 ? QR_R2 : QR_R0;
        qa_mov(a, QPU_COND_ALWAYS, QR_R1, QRA(i));
        qa_fmul(a, QR_R1, QR_R1, QRA(i+1));
        qa_fadd(a, acc, acc, QR_R1);
    }
    qa_fadd(a, QR_R0, QR_R0, QR_R2);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, .125f);
    qa_fmul(a, QR_R0, QR_R0, QR_R1);
}

static float autocorr_ref(const float *x)
{
    double sum = 0;
    for (int i = 1; i < 9; ++i)
        sum += (double)x[i-1]*x[i];
    return (float)(sum/8);
}

/* Median of five. Alternate banks along the sorting network. */
static void deglitch(qpu_asm_t *a)
{
    const int v[] = { QRA(9), QRB(0), QRA(10), QRB(1), QRA(11) };
    for (int i = 0; i < 5; ++i)
        qa_mov(a, QPU_COND_ALWAYS, v[i], QRA(i));
    for (int n = 4; n >= 2; --n)
        for (int i = 0; i < n; ++i) {
            qa_fmin(a, QR_R0, v[i], v[i+1]);
            qa_fmax(a, v[i+1], v[i], v[i+1]);
            qa_mov(a, QPU_COND_ALWAYS, v[i], QR_R0);
        }
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, v[2]);
}

static float deglitch_ref(const float *x)
{
    for (int i = 0; i < 5; ++i) {
        int below = 0, above = 0;
        for (int j = 0; j < 5; ++j) {
            below += x[j] < x[i];
            above += x[j] > x[i];
        }
        if (below <= 2 && above <= 2)
            return x[i];
    }
    return 0;
}

const cz_qpu_case_t cz_qpu_dsp[8] = {
    { "fftpower", fftpower, fftpower_ref, 6 },
    { "fir9", fir9, fir9_ref, 9 },
    { "biquad", biquad, biquad_ref, 9 },
    { "goertzel", goertzel, goertzel_ref, 6 },
    { "cubic", cubic, cubic_ref, 5 },
    { "haar", haar, haar_ref, 8 },
    { "autocorr", autocorr, autocorr_ref, 9 },
    { "deglitch", deglitch, deglitch_ref, 5 },
};
