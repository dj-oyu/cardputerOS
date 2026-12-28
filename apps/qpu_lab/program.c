/* Single-QPU compute programs, without a tile job or a graphics context. */
#include "lab.h"
#include <math.h>

enum {
    ELEMENT = 38, HOST_IRQ = 38, VPM = 48, SETUP = 49, DMA_ADDR_WAIT = 50,
    TMU0_S = 56, LOAD_TMU0 = 10
};

/* OR with identical inputs implements a register move. Write swap selects
 * the B side of the VPM registers (store rather than load). */
static void transfer(qpu_asm_t *a, u32 dst, bool swap, u32 mux, u32 src)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.op_add = QPU_OP_ADD_OR;
    i.cond_add = QPU_COND_ALWAYS;
    i.waddr_add = dst;
    i.ws = swap;
    i.mux_add_a = i.mux_add_b = mux;
    if (mux == QPU_MUX_A) i.raddr_a = src;
    if (mux == QPU_MUX_B) i.raddr_b = src;
    qa_raw(a, v3d_qpu_msf(&i), dst < 32 ? (int)dst : -1, -1, false);
}

static void setup(qpu_asm_t *a, bool store, u32 value)
{
    qa_raw(a, v3d_qpu_ldi(SETUP, store, QPU_COND_ALWAYS, value), -1, -1, false);
}

static void load_rows(qpu_asm_t *a, unsigned rows)
{
    /* 32-bit horizontal, MPITCH=3 (64 bytes), 16 columns, VPM row pitch 1. */
    setup(a, false, 0x83001000u | (rows << 16));
    transfer(a, DMA_ADDR_WAIT, false, QPU_MUX_A, QPU_R_UNIF);
    transfer(a, QPU_W_NOP, false, QPU_MUX_A, DMA_ADDR_WAIT);
    setup(a, false, (rows << 20) | 0x1a00u);
    for (unsigned i = 0; i < 3; i++) qa_nop(a, QPU_SIG_NONE);
    for (unsigned row = 0; row < rows; row++)
        transfer(a, row, false, QPU_MUX_A, VPM);
    qa_nop(a, QPU_SIG_NONE);
}

static void copy_row(qpu_asm_t *a)
{
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QRA(0));
}

static void tmu_row(qpu_asm_t *a)
{
    /* Direct word lookup. Only S is written, with aligned addresses. */
    qa_unif(a, QR_R1);
    transfer(a, QPU_W_ACC0, false, QPU_MUX_A, ELEMENT);
    qa_add_c(a, QPU_OP_ADD_ADD, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QR_R0);
    qa_add_c(a, QPU_OP_ADD_ADD, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QR_R0);
    qa_add_c(a, QPU_OP_ADD_ADD, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QR_R1);
    transfer(a, TMU0_S, false, QPU_MUX_R0, 0);
    qa_nop(a, LOAD_TMU0);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QR_R4);
}

static float identity(const float *x) { return x[0]; }

static void dual(qpu_asm_t *a)
{
    /* One instruction computes x+y and x*y in independent accumulators. */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, QRA(0));
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.raddr_a = 1;
    i.cond_add = i.cond_mul = QPU_COND_ALWAYS;
    i.op_add = QPU_OP_ADD_FADD;
    i.op_mul = QPU_OP_MUL_FMUL;
    i.mux_add_a = i.mux_mul_a = QPU_MUX_R0;
    i.mux_add_b = i.mux_mul_b = QPU_MUX_A;
    i.waddr_add = QPU_W_ACC1;
    i.waddr_mul = QPU_W_ACC2;
    qa_raw(a, v3d_qpu_msf(&i), -1, -1, false);
    qa_fsub(a, QR_R0, QR_R1, QR_R2);
}

static float dual_ref(const float *x) { return x[0] + x[1] - x[0]*x[1]; }

/* Minimum signed margin to the six homogeneous clip planes. */
static void frustum(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R3, 0);
    for (int j = 0; j < 3; j++) {
        qa_fsub(a, QR_R1, QR_R3, QRA(j));
        qa_fmax(a, QR_R1, QR_R1, QRA(j));
        if (!j) qa_mov(a, QPU_COND_ALWAYS, QR_R0, QR_R1);
        else qa_fmax(a, QR_R0, QR_R0, QR_R1);
    }
    qa_fsub(a, QR_R0, QRA(3), QR_R0);
}

static float margin(const float *x)
{
    float d = x[3] - fabsf(x[0]);
    for (int j = 1; j < 3; j++)
        if (x[3] - fabsf(x[j]) < d) d = x[3] - fabsf(x[j]);
    return d;
}

/* Project X to a 320-pixel viewport with W = 2 + input[1]. */
static void project(qpu_asm_t *a)
{
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_SFU_RCP, QRA(1), QPU_SIMM_2_0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 160);
    qa_fmul(a, QR_R0, QRA(0), QR_R1);
    qa_fmul(a, QR_R0, QR_R0, QR_R4);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
}

static float screen_x(const float *x) { return 160 * (1 + x[0] / (2 + x[1])); }

/* Apply two rows of a 2x2 transform and return the squared screen radius. */
static void radius(qpu_asm_t *a)
{
    qa_mov(a, QPU_COND_ALWAYS, QRB(0), QRA(0));
    qa_mov(a, QPU_COND_ALWAYS, QRB(1), QRA(1));
    for (int j = 0; j < 2; j++) {
        qa_fmul(a, QR_R2, QRA(2 + 2*j), QRB(0));
        qa_fmul(a, QR_R3, QRA(3 + 2*j), QRB(1));
        qa_fadd(a, QR_R2, QR_R2, QR_R3);
        qa_fmul(a, j ? QR_R1 : QR_R0, QR_R2, QR_R2);
    }
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
}

static float radius_ref(const float *x)
{
    float a = x[2]*x[0] + x[3]*x[1], b = x[4]*x[0] + x[5]*x[1];
    return a*a + b*b;
}

static const cz_qpu_case_t transforms[] = {
    {"frustum", frustum, margin, 4}, {"project", project, screen_x, 2}, {"radius", radius, radius_ref, 6}
};

const cz_qpu_case_t *cz_qlab_case(unsigned index)
{
    static const cz_qpu_case_t probes[] = {
        {"vpmcopy", copy_row, identity, 1}, {"tmucopy", tmu_row, identity, 1},
        {"dual", dual, dual_ref, 2}
    };
    if (index < 3) return &probes[index];
    if (index < 11) return &cz_qpu_math[index - 3];
    if (index < 19) return &cz_qpu_image[index - 11];
    if (index < 27) return &cz_qpu_dsp[index - 19];
    if (index < QLAB_COUNT) return &transforms[index - 27];
    return NULL;
}

u32 cz_qlab_build(const cz_qpu_case_t *test, u64 *code)
{
    qpu_asm_t a = {code, 0, QLAB_WORDS, -1, -1, 0};
    if (!test->rows || test->rows > QLAB_ROWS) return 0;
    if (test->emit != tmu_row)
        load_rows(&a, test->rows);
    test->emit(&a);
    /* Write r0 to VPM row 0 and drain exactly one 16-word row. */
    setup(&a, true, 0x1a00u);
    transfer(&a, VPM, true, QPU_MUX_R0, 0);
    setup(&a, true, 0x80904000u);
    transfer(&a, DMA_ADDR_WAIT, true, QPU_MUX_A, QPU_R_UNIF);
    transfer(&a, QPU_W_NOP, false, QPU_MUX_B, DMA_ADDR_WAIT);
    qa_raw(&a, v3d_qpu_ldi(HOST_IRQ, false, QPU_COND_ALWAYS, 1), -1, -1, false);
    qa_nop(&a, QPU_SIG_PROG_END);
    qa_nop(&a, QPU_SIG_NONE);
    qa_nop(&a, QPU_SIG_NONE);
    return a.n <= a.cap ? a.n : 0;
}

void cz_qlab_inputs(float *data, unsigned pattern)
{
    u32 state = 0x532ab31u + pattern;
    for (unsigned i = 0; i < QLAB_ROWS * QLAB_LANES; i++) {
        state = 1664525u * state + 1013904223u;
        data[i] = pattern == 1 ? 0 : pattern == 2 ? (i % 3) - 1.0f :
                  (float)(state >> 16) / 32768.0f - 1.0f;
    }
}

bool cz_qlab_compare(const cz_qpu_case_t *test, const float *data, const float *out,
                     unsigned *bad_lane)
{
    bool sfu = test == &cz_qpu_math[5] || test == &cz_qpu_math[6] || test->emit == project;
    for (unsigned lane = 0; lane < QLAB_LANES; lane++) {
        float x[QLAB_ROWS];
        for (unsigned j = 0; j < QLAB_ROWS; j++) x[j] = data[j * QLAB_LANES + lane];
        float ref = test->reference(x);
        float tol = (sfu ? .002f : .00002f) * (1 + fabsf(ref));
        if (!isfinite(ref) || !isfinite(out[lane]) || fabsf(out[lane] - ref) > tol) {
            *bad_lane = lane;
            return false;
        }
    }
    return true;
}
