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

#include "../../../tools/qpu_tmu.h"
#include "../../../tools/qpu_issue.h"
#include "../../../tools/qpu_l2.h"
#include "../../../tools/qpu_ilines.h"

static void instruction_paths(void)
{
    static ilines_t p;
    for (; p.group < 12; p.group++) {
        for (unsigned j = 0; j < 257; j++) ilines_record(&p, j);
    }
    ilines_flush(&p);
    assert(p.group == 0 && p.length == 0 && p.shared[2].fills == 257);
    assert(p.peak_lines == 257);
    assert(p.slice[0].fills == 257 && p.slice[2].fills == 257);
    ilines_record(&p, 0);
    p.group++;
    ilines_record(&p, 1);
    ilines_record(&p, 2);
    p.group++;
    ilines_flush(&p);
    assert(p.shared[2].fills == 258 && p.shared[0].fills == 258);
    assert(p.peak_lines == 257);
    assert(p.slice[0].fills == 260 && p.slice[2].fills == 257);
}

static void shared_l2(void)
{
    static l2_trace_t t;
    u32 desc[] = {1, (64u<<20) | (64u<<8) | 0x95};
    float uv[16] = {0};
    l2_fetch(&t, 0);
    t.slice = 1;
    l2_fetch(&t, 0);
    assert(t.models[0].instruction == 1 && t.code[1].fills == 1);
    l2_sample(&t, desc, uv, uv);
    assert(t.models[0].displaced_code == 1 && t.models[4].displaced_code == 0);
    t.slice = 2;
    l2_fetch(&t, 0);
    assert(t.models[0].instruction == 2 && t.models[0].displaced_texture == 1);
    assert(t.models[4].instruction == 1 && t.models[4].texture == 1);
    assert(t.models[16].instruction == 1 && t.models[16].texture == 1);
    desc[0] = 2;
    l2_sample(&t, desc, uv, uv);
    assert(t.models[4].texture == 2 && t.models[4].displaced_code == 0);
}

static void parallel_fetch(void)
{
    static fetch_trace_t f;
    unsigned pending = 1;
    f.pending = &pending;
    for (unsigned i = 0; i < 4; i++) {
        f.lane = i;
        fetch_record(&f, 0, i/2);
    }
    fetch_flush(&f);
    for (unsigned i = 0; i < 3; i++) {
        assert(f.model[i].misses == 2 && f.model[i].joined == 2);
        assert(f.model[i].wait == (i ? 80 : 120));
        assert(f.model[i].queue == (i ? 0 : 40));
    }
    assert(f.model[0].concurrent == 120 && f.model[1].concurrent == 80);
    pending = 0;
    assert(f.model[3].wait == 48 && f.model[3].joined == 2);
    f.lane = 0;
    fetch_record(&f, 0, 1);
    fetch_flush(&f);
    assert(f.model[1].misses == 2);
    f.slice = 1;
    fetch_record(&f, 0, 1);
    fetch_flush(&f);
    assert(f.model[1].misses == 3 && f.model[1].wait == 100);
    assert(f.model[1].concurrent == 80);
    f.pending = NULL;
}

static void issue_trace(void)
{
    issue_trace_t p = {0};
    issue_begin(&p, 0);
    uint64_t write = UINT64_C(1)<<49;
    uint64_t add = UINT64_C(1)<<24;
    issue_word(&p, 0, write | (UINT64_C(52)<<38));
    issue_word(&p, 1, write);
    issue_word(&p, 2, write | (UINT64_C(32)<<38));
    issue_word(&p, 3, add | (6u<<9) | (4u<<6));
    assert(p.sfu == 1 && p.r4_early == 1 && p.raw2 == 1);
    issue_word(&p, 8, add);
    assert(p.jumps == 1 && p.serial[0].fills == 2);
    issue_begin(&p, 1);
    issue_word(&p, 0, add);
    issue_word(&p, 16, add);
    assert(p.divergent == 1 && p.serial[0].fills == 3 && p.acc1 == 0);
    issue_word(&p, 17, write | (UINT64_C(32)<<38));
    issue_word(&p, 18, add);
    assert(p.acc1 == 1);
}
#include "../../../apps/v3d_lab/cachefactor.h"
#include "../../../apps/v3d_lab/issuefactor.h"
#include "../../../apps/v3d_lab/fetchfactor.h"
#include "../../../apps/v3d_lab/branchfactor.h"
#include "../../../apps/v3d_lab/texfactor.h"

static void tiled_texture(void)
{
    u32 d[] = {1, (64u<<20) | (64u<<8) | 5, 1, (64u<<20) | (64u<<8) | 0x95};
    assert(tmu_valid(d, 0) && tmu_valid(d, 1));
    d[2] = 3;
    assert(!tmu_valid(d, 1));
    d[2] = 1;
    d[3] ^= 1u << 8;
    assert(!tmu_valid(d, 1));
    assert(tmu_tile(9, 17, 8, 4) == 5); /* LT */
    assert(tmu_tile(64, 64, 16, 0) == 48);
    assert(tmu_tile(64, 64, 0, 32) == 224);
    assert(tmu_coord(-.2f, 64, 1, 1) == 0 && tmu_coord(1, 64, 1, 0) == 63);
    float xy[16];
    for (unsigned i = 0; i < 16; ++i) xy[i] = 4.f/64;
    replay_slice_t slice = {0};
    tmu_request(&slice, d, xy, xy);
    assert(slice.texture[2].fills == 4);
    tmu_request(&slice, d, xy, xy);
    assert(slice.texture[2].fills == 4);
    d[0] = 2;
    d[1] |= 0x90;
    tmu_request(&slice, d, xy, xy);
    assert(slice.texture[2].fills == 5);

    tmu_grid_t grid = {0};
    float s[16] = {0}, t[16] = {0};
    t[1] = 2.f/64;
    s[2] = 4.f/64;
    tmu_grid_request(&grid, d, s, t);
    assert(grid.model[1].fills == 3 && grid.model[5].fills == 2);
    assert(grid.model[9].fills == 1 && grid.model[13].fills == 1);
    d[0] = 1;
    tmu_grid_request(&grid, d, s, t);
    assert(grid.model[5].fills == 4 && grid.model[17].fills == 2);
    /* Distinct textures map to the same set. With two tags only the
     * direct-mapped case must reload the first texture. */
    d[0] = 2;
    tmu_grid_request(&grid, d, s, t);
    assert(grid.model[TMU_BASE + 5].fills == 6);
    assert(grid.model[TMU_BASE + TMU_GRID + 5].fills == 4);
    assert(grid.model[TMU_BASE + 2*TMU_GRID + 5].fills == 4);
}

static void cache_hypotheses(void)
{
    replay_slice_t s = {0};
    for (unsigned repeat = 0; repeat < 2; repeat++) {
        for (unsigned i = 0; i < 4; i++) replay_fetch(&s, i*64);
        replay_sample(&s, 7, 11);
    }
    assert(s.code[0].fills == 8 && s.code[1].fills == 8);
    assert(s.code[2].fills == 4 && s.code[3].fills == 4);
    assert(s.texture[0].fills == 1 && s.texture[3].fills == 1);
    replay_fetch(&s, 0);
    replay_fetch(&s, 256);
    replay_fetch(&s, 0);
    assert(s.code[2].fills == 5);
    replay_fetch(&s, 64);
    assert(s.code[2].fills == 6);
    for (unsigned i = 0; i < 1024; i++) replay_sample(&s, i%32, i/32);
    assert(s.texture[0].fills == 1025);
}

static void issue_programs(void)
{
    static u64 code[CZ_V3D_USER_MAX_WORDS];
    u32 phase = v3d_f32_bits(.25f);
    for (unsigned axis = 0; axis < 4; axis++) {
        u64 issued = 0;
        for (unsigned level = 0; level < ISSUE_LEVELS; level++) {
            issue_trace_t tr = {0};
            for (unsigned group = 0; group < 4; group++) {
                unsigned n = training_code(code, 1, 0, 0, 0);
                qsim_t q = {.code=code, .words=n, .unif=&phase, .unif_words=1};
                for (unsigned i = 0; i < 16; i++) q.vary[0][i] = group*4 + i%4 + .5f;
                assert(!qsim_run(&q, 4096));
                u32 color[16];
                memcpy(color, q.color, sizeof(color));
                n = issue_program(code, axis, level);
                assert(n && !v3d_user_check(code, n, 1, 0));
                q.words = n;
                issue_begin(&tr, group);
                qperf_t p = {.issue = issue_word, .issue_ctx = &tr};
                assert(!qsim_run_perf(&q, 4096, &p));
                assert(!memcmp(color, q.color, sizeof(color)));
                if (!issued) issued = p.words;
                assert(issued == p.words);
            }
            if (axis == 0) assert(tr.r4_early == (level ? 4 : 260));
            if (axis == 1 && level == 1) assert(tr.divergent);
            if (axis == 3) assert(tr.raw2 >= level*256);
        }
    }
}

static void fetch_programs(void)
{
    static u64 code[CZ_V3D_USER_MAX_WORDS];
    u32 input = v3d_f32_bits(.25f);
    for (unsigned id = 0; id < FETCH_CASES; id++) {
        for (unsigned x = 0; x <= 4; x += 4) {
            qsim_t q = {.code=code, .words=training_code(code, 1, 0, 0, 0),
                        .unif=&input, .unif_words=1};
            for (unsigned i = 0; i < 16; i++) q.vary[0][i] = x + i%4 + .5f;
            assert(!qsim_run(&q, 5000));
            u32 colors[16];
            memcpy(colors, q.color, sizeof(colors));
            q.words = fetch_program(code, id);
            assert(q.words == fetch_sizes[id/3] && !v3d_user_check(code, q.words, 1, 0));
            qperf_t p = {0};
            assert(!qsim_run_perf(&q, 5000, &p));
            assert(!memcmp(colors, q.color, sizeof(colors)) && !p.tmu_quads);
            assert(p.branches == (id%3 ? 2 : 0));
            assert(p.words == q.words - (id%3 ? q.words/32*8 + 8 : 0));
        }
    }
    assert(!fetch_program(code, FETCH_CASES));
}

static void overlap_programs(void)
{
    static u64 code[CZ_V3D_USER_MAX_WORDS];
    const u32 inputs[17] = {v3d_f32_bits(.25f)};
    u32 pixel = 0;
    for (unsigned id = 0; id < OVERLAP_CASES; id++) {
        unsigned n = overlap_program(code, id);
        assert(n && n == overlap_size[id/6] && !v3d_user_check(code, n, 1, 8));
        qsim_t q = {.code=code, .words=n, .unif=inputs, .unif_words=17, .tmu=black};
        qperf_t p = {.tmu_latency=84};
        assert(!qsim_run_perf(&q, 4096, &p));
        if (!id) pixel = q.color[0];
        assert(q.color[0] == pixel && p.words == n && p.tmu_quads == 32);
        assert(p.tmu_wait == (id/2%3 == 0 ? 576 : id/2%3 == 1 ? 192 : 0));
    }
    assert(!overlap_program(code, OVERLAP_CASES));
}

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
    instruction_paths();
    shared_l2();
    parallel_fetch();
    issue_trace();
    issue_programs();
    fetch_programs();
    overlap_programs();
    tiled_texture();
    cache_hypotheses();
    factors();
    control_flow();
    cache_and_issue();
    texture_fifo();
    puts("QPU performance model: control flow, scoreboard, cache, issue and TMU FIFO OK");
    return 0;
}
