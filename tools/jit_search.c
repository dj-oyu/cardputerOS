/* Host-only code generation search. Compare the same fullscreen IR through
 * the production compiler, validator and 16-lane simulator. */
#include "shader.h"
#define QSIM_SUM(exact, f) sl_chop(exact)
#define QSIM_MUL(a,b) sl_product(a,b)
#define QSIM_FN(f,of) sl_rough(f,of)
#include "qpu_sim.h"
#include "v3d_user_shader.h"
#include "v3d_qpu_sched.h"
#include "jit_cycles.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

u32 jit_pattern;
unsigned jit_schedule, jit_constants, jit_remat, jit_unroll;
static unsigned candidate;
u32 cz_v3d_pack(u64 *code, u32 n) { return v3d_qpu_pack_program(code, n); }

enum { GROUPS = 36 };
static struct { u32 color[16], depth[16]; } ref[GROUPS];
static jit_cycles_t cycles;
static qsim_t sim;

/* Make both sampled coordinates and descriptor observable. No texture files. */
static void sample(void *ctx, const float s[16], const float t[16], const u32 p[2], u32 out[16])
{
    /* Synthetic 304x108 linear RGBA texture per sampler. Keep the original
     * sample result unchanged so frozen pixel references still compare. */
    const u32 desc[2] = {p[0] + 1, (108u << 20) | (304u << 8) | 5u};
    jit_cycles_sample(&cycles, desc, s, t);
    for (int i = 0; i < 16; i++) {
        u32 a, b;
        memcpy(&a, &s[i], 4);
        memcpy(&b, &t[i], 4);
        out[i] = (a * 2654435761u) ^ (b * 2246822519u) ^ p[0] ^ (p[1] << 12);
    }
}

static int evaluate(const sl_prog_t *p)
{
    if (!p->words || v3d_user_check(p->code, p->words, p->inputs, p->lookups)) return 1;
    jit_cycles_reset(&cycles);
    for (unsigned j = 0; j < GROUPS; j++) {
        u32 u[SL_MAX_UNIFORMS], in[SL_MAX_INPUTS + 2 * SL_MAX_LOOKUPS];
        for (unsigned i = 0; i < SL_MAX_UNIFORMS; i++)
            u[i] = (tgl_cell_t){.f = .25f + .125f * ((i+j/12)%7)}.u;
        u[0] = (tgl_cell_t){.f = (float)(j/12 * 3)}.u;
        sl_inputs(p, u, 1.25f + j/12, j/12 + 1, NULL, 304, 108, in);
        for (u32 i = 0; i < p->lookups; i++) {
            in[p->inputs + 2*i] = p->lookup[i];
            in[p->inputs + 2*i+1] = 77 + p->lookup[i];
        }
        memset(&sim, 0, sizeof(sim));
        sim.code = p->code;
        sim.words = p->words;
        sim.unif = in;
        sim.unif_words = p->inputs + 2*p->lookups;
        sim.tmu = sample;
        for (int l = 0; l < 16; l++) {
            sim.vary[0][l] = (j*7%19)*16 + l + .5f;
            sim.vary[1][l] = (j*37%108) + .5f;
        }
        if (qsim_run_perf(&sim, 4000000, jit_cycles_begin(&cycles)) || sim.color_writes != 1 ||
            sim.depth_writes != 1 || sim.color_mask != 65535 || sim.depth_mask != 65535)
            return 2;
        if (!jit_cycles_end(&cycles)) return 4;
        if (!candidate) {
            memcpy(ref[j].color, sim.color, sizeof(sim.color));
            memcpy(ref[j].depth, sim.depth, sizeof(sim.depth));
        } else if (memcmp(ref[j].color, sim.color, sizeof(sim.color)) ||
                   memcmp(ref[j].depth, sim.depth, sizeof(sim.depth))) return 3;
    }
    jit_cost_t c = jit_cycles_finish(&cycles);
    if (!candidate) {
        FILE *out = fopen("pixels.bin", "wb");
        if (!out || fwrite(ref, sizeof(ref), 1, out) != 1 || fclose(out)) exit(2);
    }
    printf("%u,%u,%" PRIu64 ",%u,%" PRIu64 ",%" PRIu64,
           candidate, p->words, cycles.perf.words, cycles.paths.peak_lines,
           cycles.perf.dual, cycles.paths.shared[2].fills);
    printf(",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
           ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
           c.predicted_cycles, c.issue_cycles, c.fetch_cycles, c.tmu_cycles,
           c.scoreboard_cycles, c.ic_fills, c.conflict_fills, c.l2_fills, c.texture_fills);
    char path[32];
    snprintf(path, sizeof(path), "%u.hex", candidate);
    FILE *f = fopen(path, "w");
    if (!f) exit(2);
    for (u32 i = 0; i < p->words; i++)
        if (fprintf(f, "%016" PRIx64 "\n", (uint64_t)p->code[i]) < 0) exit(2);
    if (fclose(f)) exit(2);
    return 0;
}

int main(int argc, char **argv)
{
    static char src[65536];
    size_t n = fread(src, 1, sizeof(src), stdin);
    if (!n || !feof(stdin) || ferror(stdin)) return 1;
    sl_like_v3d = 1;
    puts("pattern,words,issued,peak_lines,dual,l2_fills,predicted_cycles,issue_cycles,"
         "fetch_cycles,tmu_cycles,scoreboard_cycles,ic_fills,conflict_fills,"
         "shared_l2_fills,texture_fills");
    for (int i = 0; i < argc; i++) {
        candidate = i ? (unsigned)atoi(argv[i]) : 0;
        if (i && (!candidate || candidate > 511)) return 1;
        jit_pattern = candidate <= 256 ? candidate : 0;
        unsigned axes = candidate > 256 ? candidate - 256 : 0;
        jit_schedule = axes & 3;
        jit_constants = (axes >> 2) & 3;
        jit_remat = (axes >> 4) & 3;
        jit_unroll = (axes >> 6) & 3;
        tgl_error_t err = {0};
        sl_prog_t *p = sl_compile(src, n, &err);
        int rc = p && sl_qpu(p, &err) ? evaluate(p) : 5;
        if (p) sl_free(p);
        if (rc) {
            fprintf(stderr, "pattern=%u rejected=%d %s\n", candidate, rc, err.msg);
            if (!i) return 1;
        }
    }
    return 0;
}
