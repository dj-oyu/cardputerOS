/* Independent checks on issue accounting; no hardware or model files. */
#include "../../../tools/jit_cycles.h"
#include <assert.h>

static jit_cycles_t trace;

static jit_cost_t finish(void)
{
    jit_cost_t c = jit_cycles_finish(&trace);
    assert(c.predicted_cycles == c.issue_cycles + c.fetch_cycles +
                                 c.tmu_cycles + c.scoreboard_cycles);
    return c;
}

static jit_cost_t paths(unsigned stride)
{
    jit_cycles_reset(&trace);
    for (unsigned i = 0; i < 3; i++) {
        qperf_t *p = jit_cycles_begin(&trace);
        for (unsigned j = 0; j < 2; j++) qperf_step(p, stride*i + j, 0);
        assert(jit_cycles_end(&trace));
    }
    return finish();  /* Partial slice and partial wave. */
}

static jit_cost_t texture(unsigned spacing)
{
    jit_cycles_reset(&trace);
    qperf_t *p = jit_cycles_begin(&trace);
    const uint32_t desc[2] = { 1, (64u << 20) | (64u << 8) | 5 };
    const float coords[16] = {0};
    jit_cycles_sample(&trace, desc, coords, coords);
    qperf_step(p, 0, (UINT64_C(1) << 49) | (UINT64_C(56) << 38));
    for (unsigned i = 0; i < spacing; i++) qperf_step(p, i+1, 0);
    qperf_step(p, spacing+1, UINT64_C(10) << 60);
    assert(jit_cycles_end(&trace));
    return finish();
}

int main(void)
{
    jit_cost_t same = paths(0), split = paths(8);
    assert(same.ic_fills == 1 && split.ic_fills == 3);
    assert(same.l2_fills == 1 && split.l2_fills == 3);
    assert(same.issue_cycles == split.issue_cycles && same.fetch_cycles < split.fetch_cycles);
    assert(!same.scoreboard_cycles && !same.tmu_cycles);

    jit_cost_t early = texture(0), late = texture(21);
    assert(early.texture_fills == 1 && late.texture_fills == 1);
    assert(early.tmu_cycles > late.tmu_cycles && late.tmu_cycles > 0);

    /* Four code lines occupy the same mixed L2 set. Texture line zero
     * now evicts one code line on the fifth fill. */
    jit_cycles_reset(&trace);
    qperf_t *request = jit_cycles_begin(&trace);
    for (unsigned i = 0; i < 4; i++)
        qperf_step(request, i * 128 * 8, 0);
    const float zero[16] = {0};
    const uint32_t tex[2] = { 1, (64u << 20) | (64u << 8) | 5 };
    qperf_step(request, 3073, (UINT64_C(1) << 49) | (UINT64_C(56) << 38));
    jit_cycles_sample(&trace, tex, zero, zero);
    qperf_step(request, 3074, UINT64_C(10) << 60);
    assert(jit_cycles_end(&trace));
    jit_cost_t conflict = finish();
    assert(conflict.conflict_fills == 1 && conflict.l2_fills == 5);

    jit_cycles_reset(&trace);
    for (unsigned i = 0; i < 2; i++) {
        qperf_t *p = jit_cycles_begin(&trace);
        qperf_step(p, 0, UINT64_C(4) << 60);
        for (unsigned j = 1; j < 32; j++) qperf_step(p, j, 0);
        qperf_step(p, 32, UINT64_C(5) << 60);
        assert(jit_cycles_end(&trace));
    }
    assert(trace.perf.sb_wait == 132 - 16);
    jit_cycles_tile(&trace);
    assert(trace.release[0] == 0 && trace.done[1] == 16);
    assert(finish().scoreboard_cycles > 0);

    jit_cycles_reset(&trace);
    qperf_step(jit_cycles_begin(&trace), 0, UINT64_C(10) << 60);
    assert(!jit_cycles_end(&trace));  /* no request preceding result */
    return 0;
}
