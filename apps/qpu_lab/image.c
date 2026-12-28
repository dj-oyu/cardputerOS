/* One 3x3 neighbourhood per SIMD lane. All loops here unroll at emission. */
#include "lab.h"

static void scale_result(qpu_asm_t *a, float factor)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R3, factor);
    qa_fmul(a, QR_R0, QR_R0, QR_R3);
}

static void clamp_result(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, -1.0f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R3, 1.0f);
    qa_fmax(a, QR_R0, QR_R0, QR_R2);
    qa_fmin(a, QR_R0, QR_R0, QR_R3);
}

static float clip_unit(float f)
{
    return f < -1 ? -1 : f > 1 ? 1 : f;
}

/* [1 2 1] along a row or column, consuming one A register per op. */
static void smooth(qpu_asm_t *a, int dst, int first, int stride)
{
    int mid = QRA(first + stride);
    qa_fadd(a, dst, mid, mid);
    qa_fadd(a, dst, dst, QRA(first));
    qa_fadd(a, dst, dst, QRA(first + 2 * stride));
}

static void sobel(qpu_asm_t *a)
{
    smooth(a, QR_R0, 2, 3);
    smooth(a, QR_R1, 0, 3);
    qa_fsub(a, QR_R0, QR_R0, QR_R1);
    smooth(a, QR_R1, 6, 1);
    smooth(a, QR_R2, 0, 1);
    qa_fsub(a, QR_R1, QR_R1, QR_R2);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fmul(a, QR_R1, QR_R1, QR_R1);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    scale_result(a, 1.0f / 128);
}

static float ref_sobel(const float *x)
{
    float dx = x[2] - x[0] + 2 * (x[5] - x[3]) + x[8] - x[6];
    float dy = x[6] - x[0] + 2 * (x[7] - x[1]) + x[8] - x[2];
    return (dx * dx + dy * dy) / 128;
}

static void median(qpu_asm_t *a)
{
    /* Keep the five smallest values sorted in rb0..4. Carry the larger
     * value through alternating accumulators to avoid B/B reads. */
    for (int i = 0; i < 9; i++) {
        int carry = QR_R1;
        qa_mov(a, QPU_COND_ALWAYS, carry, QRA(i));
        for (int j = 0; j < i && j < 5; j++) {
            int next = carry == QR_R1 ? QR_R2 : QR_R1;
            qa_fmax(a, next, carry, QRB(j));
            qa_fmin(a, QRB(j), carry, QRB(j));
            carry = next;
        }
        if (i < 5)
            qa_mov(a, QPU_COND_ALWAYS, QRB(i), carry);
    }
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QRB(4));
}

static float ref_median(const float *x)
{
    float sorted[9];
    for (int i = 0; i < 9; i++) {
        int j = i;
        while (j > 0 && sorted[j - 1] > x[i]) {
            sorted[j] = sorted[j - 1];
            j--;
        }
        sorted[j] = x[i];
    }
    return sorted[4];
}

static void sharpen(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 5.0f);
    qa_fmul(a, QR_R0, QRA(4), QR_R1);
    for (int i = 1; i < 9; i += 2)
        qa_fsub(a, QR_R0, QR_R0, QRA(i));
    clamp_result(a);
}

static float ref_sharpen(const float *x)
{
    return clip_unit(5 * x[4] - (x[1] + x[3] + x[5] + x[7]));
}

static void gauss(qpu_asm_t *a)
{
    smooth(a, QR_R0, 3, 1);
    qa_fadd(a, QR_R0, QR_R0, QR_R0);
    smooth(a, QR_R1, 0, 1);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    smooth(a, QR_R1, 6, 1);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    scale_result(a, 1.0f / 16);
}

static float ref_gauss(const float *x)
{
    return (x[0] + x[2] + x[6] + x[8] + 2 * (x[1] + x[3] + x[5] + x[7])
            + 4 * x[4]) / 16;
}

static void morph(qpu_asm_t *a)
{
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QRA(0));
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, QRA(0));
    for (int i = 1; i < 9; i++) {
        qa_fmax(a, QR_R0, QR_R0, QRA(i));
        qa_fmin(a, QR_R1, QR_R1, QRA(i));
    }
    qa_fsub(a, QR_R0, QR_R0, QR_R1);
    scale_result(a, 0.5f);
}

static float ref_morph(const float *x)
{
    float lo = x[0], hi = x[0];
    for (int i = 1; i < 9; i++) {
        if (x[i] < lo) lo = x[i];
        if (x[i] > hi) hi = x[i];
    }
    return (hi - lo) / 2;
}

static void variance(qpu_asm_t *a)
{
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QRA(0));
    qa_fmul(a, QR_R1, QRA(0), QRA(0));
    for (int i = 1; i < 9; i++) {
        qa_fadd(a, QR_R0, QR_R0, QRA(i));
        qa_fmul(a, QR_R2, QRA(i), QRA(i));
        qa_fadd(a, QR_R1, QR_R1, QR_R2);
    }
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R3, 1.0f / 9);
    qa_fmul(a, QR_R0, QR_R0, QR_R3);
    qa_fmul(a, QR_R1, QR_R1, QR_R3);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fsub(a, QR_R0, QR_R1, QR_R0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, 0.0f);
    qa_fmax(a, QR_R0, QR_R0, QR_R2);
}

static float ref_variance(const float *x)
{
    float mean = 0, sum = 0;
    for (int i = 0; i < 9; i++)
        mean += x[i] / 9;
    for (int i = 0; i < 9; i++)
        sum += (x[i] - mean) * (x[i] - mean);
    return sum / 9;
}

static void luma(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QRB(0), 0.299f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QRB(1), 0.587f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QRB(2), 0.114f);
    qa_dot3(a, QR_R0, QRA(0), QRA(1), QRA(2), QRB(0), QRB(1), QRB(2));
}

static float ref_luma(const float *x)
{
    return (299 * x[0] + 587 * x[1] + 114 * x[2]) / 1000;
}

static void yuvred(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 1.402f);
    qa_fmul(a, QR_R0, QR_R1, QRA(2));
    qa_fadd(a, QR_R0, QR_R0, QRA(0));
    clamp_result(a);
}

static float ref_yuvred(const float *x)
{
    return clip_unit(x[0] + 1402 * x[2] / 1000);
}

const cz_qpu_case_t cz_qpu_image[8] = {
    {"sobel", sobel, ref_sobel, 9},
    {"median", median, ref_median, 9},
    {"sharpen", sharpen, ref_sharpen, 8},
    {"gauss", gauss, ref_gauss, 9},
    {"morph", morph, ref_morph, 9},
    {"variance", variance, ref_variance, 9},
    {"luma", luma, ref_luma, 3},
    {"yuvred", yuvred, ref_yuvred, 3},
};
