/* Deterministic checks of the timing model, independent of device samples. */
#include <assert.h>
#include <cz/v3d.h>
#include "v3d_shaders.h"
#include "v3d_rt_heavy_shader.h"
#include "qpu_sim.h"
#include "v3d_user_shader.h"
#include "../../../apps/v3d_lab/training.h"

static void black(void *ctx, const float *s, const float *t, const u32 *desc, u32 *out)
{
    (void)ctx; (void)s; (void)t; (void)desc;
    memset(out, 0, 16*sizeof(*out));
}

#include "../../../apps/v3d_lab/cachefactor.h"
#include "../../../apps/v3d_lab/branchfactor.h"
#include "../../../apps/v3d_lab/texfactor.h"

static void factors(void)
{
    static u64 code[CZ_V3D_USER_MAX_WORDS];
    const u32 inputs[17] = { v3d_f32_bits(.25f) };
    for (unsigned axis = 0; axis < 3; axis++) {
        u32 pixel = 0, words = 0;
        for (unsigned j = 0; j < (axis == 2 ? CZ_ARRAY_SIZE(cache_stride) : 4); j++) {
            unsigned reads = axis == 0 ? 8 : 0;
            u32 n = axis == 0 ? locality_program(code, j) :
                    axis == 1 ? branch_program(code, j) : cache_program(code, j);
            assert(n && !v3d_user_check(code, n, 1, reads));
            qsim_t q = {.code = code, .words = n, .unif = inputs, .unif_words = 1+2*reads, .tmu = black};
            qperf_t p = { .tmu_latency = 84 };
            assert(!qsim_run_perf(&q, 4096, &p));
            if (!j) { pixel = q.color[0]; words = n; }
            assert(q.color[0] == pixel && n == words && p.tmu_quads == 4*reads);
            if (axis == 2) assert(p.words == 326 && p.branches == 4);
            if (axis == 1) {
                assert(p.words == n - (j > 1 ? 128*(j-1) : 0));
                assert(p.branches == (j ? 32 : 0));
            }
        }
    }
}

static void training(void)
{
    static u64 code[CZ_V3D_USER_MAX_WORDS];
    const u32 inputs[17] = { v3d_f32_bits(.25f) };
    for (u32 i = 0; i < 4; i++) {
        qsim_t q = {.code = code, .unif = inputs, .unif_words = 1, .tmu = black};
        q.words = v3d_fs_fx_build(code, i);
        assert(!qsim_run(&q, 4096));
        u32 pixel = q.color[0];
        q.words = training_code(code, i, 3200, 8, 24);
        q.unif_words = 17;
        assert(q.words && !v3d_user_check(code, q.words, 1, 8));
        qperf_t p = { .tmu_latency = 84 };
        assert(!qsim_run_perf(&q, 4096, &p));
        assert(p.tmu_quads == 32 && !p.tmu_wait && q.color[0] == pixel);
    }
}

static void control_flow(void)
{
    const uint64_t nop = v3d_qpu_nop(QPU_SIG_NONE);
    const uint64_t code[] = {
        v3d_qpu_branch(QPU_BR_ALWAYS, 4 * 8),
        v3d_qpu_ldi(QPU_W_ACC2, false, QPU_COND_ALWAYS, 0xffaaccee), nop, nop,
        nop, nop, nop, nop,             /* skipped, unlike the delay slots */
        v3d_qpu_write_tlb_z(QPU_SIG_SB_WAIT),
        v3d_qpu_write_tlb_color(QPU_SIG_PROG_END), nop, v3d_qpu_sb_unlock()
    };
    qsim_t s = { .code = code, .words = CZ_ARRAY_SIZE(code) };
    qperf_t p = { .sb_ready = 24 };
    assert(!qsim_run_perf(&s, 8, &p));
    assert(s.instructions == 8 && p.words == 8 && p.branches == 1);
    assert(p.valid_cycles == 32 && p.sb_wait == 8 && p.cycles == 40);
    assert(p.sb_at == 16 && p.sb_count == 1 && !p.locked);
    assert(p.icache_hits + p.icache_misses == p.words && p.dual == 0);
    assert(s.color_mask == 0xffff && s.color[0] == 0xffaaccee);
    assert(!qsim_run(&s, 8) && s.color[0] == 0xffaaccee);
    assert(qsim_run_perf(&s, 7, &p) != 0);   /* budget still applies */
}

static void cache_and_issue(void)
{
    qperf_t p = { .miss_latency = 12 };
    v3d_qpu_msf_t pair = v3d_qpu_idle_pair(QPU_SIG_NONE);
    pair.op_add = QPU_OP_ADD_FADD;
    pair.op_mul = QPU_OP_MUL_FMUL;
    pair.cond_add = pair.cond_mul = QPU_COND_ALWAYS;
    pair.waddr_add = QPU_W_ACC0;
    pair.waddr_mul = QPU_W_ACC1;
    const uint64_t nop = v3d_qpu_nop(QPU_SIG_NONE);
    qperf_step(&p, 0, v3d_qpu_msf(&pair));
    qperf_step(&p, QPERF_LINE_WORDS - 1, nop);
    qperf_step(&p, QPERF_LINES * QPERF_LINE_WORDS, nop);  /* evicts first line */
    qperf_step(&p, 0, nop);
    assert(p.dual == 1 && p.icache_hits == 1 && p.icache_misses == 3);
    assert(p.valid_cycles == 16 && p.cycles == 16 + 3 * 12);
}

static void texture_fifo(void)
{
    const uint64_t t = v3d_qpu_ldi(57, false, QPU_COND_ALWAYS, 0);
    const uint64_t s = v3d_qpu_ldi(56, false, QPU_COND_ALWAYS, 0);
    const uint64_t read = v3d_qpu_nop(10);   /* load TMU0 */
    const uint64_t serial[] = { t, s, read, t, s, read };
    const uint64_t queued[] = { t, s, t, s, read, read };
    qperf_t a = { .tmu_latency = 20 }, b = a;
    for (uint32_t i = 0; i < CZ_ARRAY_SIZE(serial); i++) {
        qperf_step(&a, i, serial[i]);
        qperf_step(&b, i, queued[i]);
    }
    assert(!a.fifo_errors && !b.fifo_errors);
    assert(a.tmu_quads == 8 && b.tmu_quads == 8);
    assert(a.tmu_wait == 32 && b.tmu_wait == 12);
    assert(a.cycles == 56 && b.cycles == 36);
    qperf_step(&b, 6, read);
    assert(b.fifo_errors == 1);
    /* A line fill during a pending lookup hides part of the response. */
    qperf_t c = { .miss_latency = 12, .tmu_latency = 20 };
    qperf_step(&c, QPERF_LINE_WORDS - 2, t);
    qperf_step(&c, QPERF_LINE_WORDS - 1, s);
    qperf_step(&c, QPERF_LINE_WORDS, read);
    assert(!c.pending && c.icache_misses == 2 && c.tmu_wait == 4);
}

int main(void)
{
    training();
    factors();
    control_flow();
    cache_and_issue();
    texture_fifo();
    puts("QPU performance model: control flow, scoreboard, cache, issue and TMU FIFO OK");
    return 0;
}
