/* Private experiment registry. Each lane consumes up to nine independent FP32
 * samples in ra0..ra8 and returns a scalar in r0. */
#pragma once
#include "v3d_raytrace_shader.h"

enum { QLAB_WORDS = 208, QLAB_LANES = 16, QLAB_ROWS = 9, QLAB_COUNT = 30 };
typedef struct {
    const char *name;
    void (*emit)(qpu_asm_t *);
    float (*reference)(const float *);
    unsigned rows;  /* contiguous prefix of input rows, one 64-byte vector each */
} cz_qpu_case_t;

extern const cz_qpu_case_t cz_qpu_math[8], cz_qpu_image[8], cz_qpu_dsp[8];
const cz_qpu_case_t *cz_qlab_case(unsigned index);
u32 cz_qlab_build(const cz_qpu_case_t *test, u64 *code);
void cz_qlab_inputs(float *data, unsigned pattern);
bool cz_qlab_compare(const cz_qpu_case_t *test, const float *data, const float *out,
                     unsigned *bad_lane);
