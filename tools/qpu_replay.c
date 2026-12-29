/* Host only. Read a trusted QRP1 or QRP2 diagnostic capture, never execute native
 * code. Reconstruct approximate fragment batches and replay their dynamic
 * paths. No hardware counters or shader names enter this model. */
#include "../tests/host/v3d/qpu_sim.h"
#include <stdlib.h>
#include <inttypes.h>
#include "qpu_tmu.h"
#include "qpu_issue.h"
#include "qpu_l2.h"
#include "qpu_ilines.h"
#include "jit_cycles.h"

static jit_cycles_t model;
static int cycles_only;

static ilines_t paths;
static FILE *paths_log;

static l2_trace_t l2;
static FILE *l2_log;

static issue_trace_t trace;
static fetch_trace_t fetches;
static FILE *fetch_log;
static FILE *issue_log;

static replay_slice_t caches[3], *active;
static FILE *cache_log, *line_log;
static tmu_grid_t grids[3];

static uint64_t programs[64][4096];
static uint32_t sizes[64], inputs[256];
static qsim_t sim;

static void require(int ok, const char *why)
{
    if (!ok) { fprintf(stderr, "qpu_replay: %s\n", why); exit(1); }
}

/* Normalized footprint proxy. Count distinct cells in a 32x32 grid per
 * group across all requests. QRP1 cannot distinguish texture identities. */
static uint64_t seen[16], cells;
static unsigned cell(float x)
{
    return !(x > 0) ? 0 : x >= 1 ? 31 : (unsigned)(x*32);
}

/* QRP2 provides sanitized descriptors. Texel contents are absent. Branches
 * depending on sample values will follow the transparent black path. */
static void sample(void *ctx, const float s[16], const float t[16],
                   const uint32_t desc[2], uint32_t out[16])
{
    if (cycles_only && desc[0]) jit_cycles_sample(&model, desc, s, t);
    if (l2_log && desc[0]) l2_sample(&l2, desc, s, t);
    if (active && desc[0]) tmu_request(active, desc, s, t);
    if (line_log && active && desc[0]) tmu_grid_request(&grids[active-caches], desc, s, t);
    if (ctx) for (unsigned i = 0; i < 16; i++) {
        unsigned id = cell(t[i])*32 + cell(s[i]);
        if (active && !desc[0]) replay_sample(active, id%32, id/32);
        uint64_t mask = UINT64_C(1) << (id%64);
        if (!(seen[id/64] & mask)) cells++;
        seen[id/64] |= mask;
    }
    memset(out, 0, 16 * sizeof(*out));
}

typedef struct {
    uint64_t issued, dual, branches, misses, quads, tmu, sb, groups;
} total_t;

/* Four consecutive groups share a fetch stream. Use three independent
 * instruction caches, twelve issue timelines and ordered tile writes.
 * This is a scheduling hypothesis, not a cycle-accurate rasterizer. */
static total_t predict(unsigned w, unsigned h, int target, unsigned vertices, unsigned latency)
{
    qperf_t slice[3] = {0};
    total_t sum = {0};
    if (cycles_only) jit_cycles_reset(&model);
    if (issue_log) memset(&trace, 0, sizeof(trace));
    if (fetch_log) {
        memset(&fetches, 0, sizeof(fetches));
        trace.fetch = &fetches;
    }
    if (paths_log) memset(&paths, 0, sizeof(paths));
    if (l2_log) memset(&l2, 0, sizeof(l2));
    memset(caches, 0, sizeof(caches));
    if (line_log) memset(grids, 0, sizeof(grids));
    for (unsigned y = 0; y < h; y += 64) for (unsigned x = 0; x < w; x += 64) {
        uint64_t done[12], release[3] = {0};
        for (unsigned i = 0; i < 12; i++) done[i] = 16*i;
        unsigned group = 0;
        for (unsigned tri = 0; tri < vertices/3; tri++) {
            unsigned px[1024], py[1024], count = 0;
            /* Include a 2x2 quad if at least one pixel centre is covered.
             * The original quad splits along (0,0) to (w,h). */
            for (unsigned by = y; by < y+64 && by < h; by += 4)
                for (unsigned bx = x; bx < x+64 && bx < w; bx += 4)
                  for (unsigned sub = 0; sub < 4; sub++) {
                    unsigned i = bx+2*(sub%2), j = by+2*(sub/2);
                    if (i >= w || j >= h) continue;
                    if (vertices == 6 && (tri ? (2*i+1)*h >= (2*j+3)*w
                                             : (2*i+3)*h < (2*j+1)*w)) continue;
                    px[count] = i;
                    py[count++] = j;
                }
            for (unsigned k = 0; k < count; k += 4, group++) {
                for (unsigned l = 0; l < 16; l++) {
                    unsigned q = k+l/4 < count ? k+l/4 : k;
                    float v = py[q] + (l/2 % 2) + .5f;
                    sim.vary[0][l] = px[q] + (l%2) + .5f;
                    sim.vary[1][l] = target ? v : h-v;
                }
                if (cycles_only) {
                    qperf_t *profile = jit_cycles_begin(&model);
                    require(!qsim_run_perf(&sim, 1000000, profile), sim.err);
                    require(jit_cycles_end(&model), "invalid cycle trace");
                    sum.groups++;
                    continue;
                }
                qperf_t *p = &slice[(group/4)%3];
                if (cache_log) {
                    active = &caches[(group/4)%3];
                    /* Sample a single fetch stream per four adjacent groups,
                     * even on divergent paths. All groups issue TMU reads. */
                    p->fetch = group%4 ? NULL : replay_fetch;
                    p->fetch_ctx = active;
                    p->previous_line = 0;
                }
                if (paths_log) {
                    p->fetch = ilines_record;
                    p->fetch_ctx = &paths;
                    p->previous_line = 0;
                }
                if (l2_log) {
                    l2.slice = group/4%3;
                    p->fetch = group%4 ? NULL : l2_fetch;
                    p->fetch_ctx = &l2;
                    p->previous_line = 0;
                }
                if (issue_log) {
                    issue_begin(&trace, group);
                    fetches.pending = &p->pending;
                    p->issue = issue_word;
                    p->issue_ctx = &trace;
                }
                unsigned lane = group%12;
                p->cycles = done[lane];
                p->sb_ready = release[(group/4)%3];
                p->tmu_latency = latency;
                p->miss_latency = 0;
                /* Count one representative fill stream per four QPUs. */
                uint64_t before = p->icache_misses;
                if (sim.tmu_ctx) memset(seen, 0, sizeof(seen));
                require(!qsim_run_perf(&sim, 1000000, p), sim.err);
                require(!p->fifo_errors && !p->pending && !p->locked, "unfinished group");
                if (!(group%4)) sum.misses += p->icache_misses - before;
                done[lane] = release[(group/4)%3] = p->cycles;
                sum.groups++;
                if (paths_log && ++paths.group == 12) ilines_flush(&paths);
                if (fetch_log && group%4 == 3) fetch_flush(&fetches);
            }
        }
        if (cycles_only) jit_cycles_tile(&model);
        if (fetch_log && group%4) fetch_flush(&fetches);
    }
    for (unsigned i = 0; i < 3; i++) {
        sum.issued += slice[i].words;
        sum.dual += slice[i].dual;
        sum.branches += slice[i].branches;
        /* On these filtered texture draws event 24 reports 16 units
         * per vector lookup (four per simulated 2x2 quad). */
        sum.quads += 4*slice[i].tmu_quads;
        sum.tmu += slice[i].tmu_wait;
        sum.sb += slice[i].sb_wait;
    }
    return sum;
}

int main(int argc, char **argv)
{
    require(argc >= 2 && argc <= 5, "usage: qpu_replay capture.bin [footprint.csv [cache.csv [lines.csv]]]");
    FILE *f = fopen(argv[1], "rb");
    require(f != NULL, "open capture");
    uint32_t header[4];
    require(fread(header, sizeof(header), 1, f) == 1 &&
            (header[0] == 0x31505251 || header[0] == 0x32505251) &&
            header[1] <= 1048576 && header[2] && header[2] <= 32768 &&
            header[3] && header[3] <= 64, "invalid QRP header");
    if (argc == 3 && !strcmp(argv[2], "--cycles")) {
        require(header[0] == 0x32505251, "cycle estimates require QRP2");
        cycles_only = 1;
        argc = 2;
    }
    if (argc == 4 && !strcmp(argv[2], "--ilines")) {
        paths_log = fopen(argv[3], "w");
        require(paths_log != NULL, "open instruction path log");
        fprintf(paths_log, "index,words,groups,lookups,ic,ways1,ways2,ways4,ways8,peak_lines\n");
        argc = 2;
    }
    if (argc == 4 && !strcmp(argv[2], "--l2")) {
        require(header[0] == 0x32505251, "L2 requires QRP2");
        l2_log = fopen(argv[3], "w");
        require(l2_log != NULL, "open L2 log");
        fprintf(l2_log, "index,words,groups,code_reads,texture_reads");
        for (unsigned k = 0; k < L2_MODELS; k++)
            fprintf(l2_log, ",code%u,tex%u,evict_code%u,evict_tex%u", k,k,k,k);
        fputc('\n', l2_log);
        argc = 2;
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[2], "--issue")) {
        if (argc == 5) {
            fetch_log = fopen(argv[4], "w");
            require(fetch_log != NULL, "open fetch log");
            fprintf(fetch_log, "index,words,groups");
            for (unsigned k = 0; k < FETCH_MODELS; k++)
                fprintf(fetch_log, ",fill%u,wait%u,joined%u,queue%u,concurrent%u", k,k,k,k,k);
            fputc('\n', fetch_log);
        }
        issue_log = fopen(argv[3], "w");
        require(issue_log != NULL, "open issue log");
        fprintf(issue_log, "index,words,groups,jumps,sfu,r4_early,raw2,acc1,divergent,serial\n");
        argc = 2;
    }
    FILE *extra = argc >= 3 ? fopen(argv[2], "w") : NULL;
    require(argc == 2 || extra, "open footprint");
    if (extra) fprintf(extra, "index,words,groups,cells\n");
    if (argc == 5) {
        require(header[0] == 0x32505251, "line sweep requires QRP2");
        line_log = fopen(argv[4], "w");
        require(line_log != NULL, "open line log");
        fprintf(line_log, "index,words,groups");
        for (unsigned k = 0; k < TMU_GRID; k++)
            fprintf(line_log, ",b%uk%u", 32u << (k/4), 4u << (k%4));
        fprintf(line_log, ",rowmajor,merged,fixed128,nearest");
        for (unsigned ways = 1; ways <= 8; ways *= 2)
            if (ways != 4) for (unsigned k = 0; k < TMU_GRID; k++)
                fprintf(line_log, ",b%uk%uw%u", 32u << (k/4), 4u << (k%4), ways);
        fputc('\n', line_log);
    }
    if (argc >= 4) {
        cache_log = fopen(argv[3], "w");
        require(cache_log != NULL, "open cache log");
        fprintf(cache_log, "index,words,groups,i1,i2,i4,i8,t16,t32,t64,t128\n");
    }
    unsigned unique = 0;
    if (cycles_only)
        puts("index,program,words,groups,issued,predicted_cycles,issue_cycles,fetch_cycles,"
             "tmu_cycles,scoreboard_cycles,ic_fills,conflict_fills,l2_fills,texture_fills");
    else puts("index,program,width,height,target,vertices,words,lookups,groups,dual,branches,qpu_valid_cycles,tmu_quads,icache_misses,qpu_tmu_wait_cycles,qpu_scoreboard_wait_cycles");
    for (unsigned i = 0; i < header[2]; i++) {
        uint32_t r[8];
        require(fread(r, sizeof(r), 1, f) == 1, "missing record");
        unsigned w=r[0], h=r[1], id=r[4], n=r[5], u=r[6], tex=r[7];
        require(w && w<=512 && h && h<=512 && r[2]<=1 && (r[3]==3 || r[3]==6) &&
                id<64 && n<=4096 && u<=256 && tex<=64 && u+2*tex<=256, "invalid record");
        if (n) {
            require(id==unique && fread(programs[id],8,n,f)==n, "bad program");
            sizes[unique++] = n;
        }
        memset(inputs, 0, sizeof(inputs));
        require(id<unique && fread(inputs,4,u,f)==u, "bad reference or uniform stream");
        if (header[0] == 0x32505251) {
            require(fread(inputs+u, 8, tex, f) == tex, "missing texture descriptors");
            for (unsigned j = 0; j < tex; j++)
                require(tmu_valid(inputs+u, j), "invalid texture descriptor");
        }
        sim.code = programs[id];
        sim.words = sizes[id];
        sim.unif = inputs;
        sim.unif_words = u+2*tex;
        sim.tmu = sample;
        sim.tmu_ctx = extra;
        cells = 0;
        total_t a = predict(w,h,r[2],r[3],84);
        if (cycles_only) {
            jit_cost_t cost = jit_cycles_finish(&model);
            printf("%u,%u,%u,%" PRIu64 ",%" PRIu64, i, id, sizes[id], a.groups, model.perf.words);
            const uint64_t metrics[] = {
                cost.predicted_cycles, cost.issue_cycles, cost.fetch_cycles, cost.tmu_cycles,
                cost.scoreboard_cycles, cost.ic_fills, cost.conflict_fills, cost.l2_fills,
                cost.texture_fills
            };
            for (unsigned k = 0; k < sizeof(metrics)/sizeof(metrics[0]); ++k)
                printf(",%" PRIu64, metrics[k]);
            putchar('\n');
            continue;
        }
        printf("%u,%u,%u,%u,%u,%u,%u,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64
               ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
               i,id,w,h,r[2],r[3],sizes[id],tex,a.groups,a.dual,a.branches,
               a.issued*4,a.quads,a.misses,a.tmu,a.sb);
        if (extra) fprintf(extra, "%u,%u,%" PRIu64 ",%" PRIu64 "\n", i, sizes[id], a.groups, cells);
        if (cache_log) {
            fprintf(cache_log, "%u,%u,%" PRIu64, i, sizes[id], a.groups);
            for (unsigned k = 0; k < 8; k++) {
                uint64_t total = 0;
                for (unsigned j = 0; j < 3; j++)
                    total += k < 4 ? caches[j].code[k].fills : caches[j].texture[k-4].fills;
                fprintf(cache_log, ",%" PRIu64, total);
            }
            fputc('\n', cache_log);
        }
        if (line_log) {
            fprintf(line_log, "%u,%u,%" PRIu64, i, sizes[id], a.groups);
            for (unsigned k = 0; k < TMU_MODELS; k++) {
                uint64_t total = 0;
                for (unsigned j = 0; j < 3; j++) total += grids[j].model[k].fills;
                fprintf(line_log, ",%" PRIu64, total);
            }
            fputc('\n', line_log);
        }
        if (issue_log)
            fprintf(issue_log, "%u,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
                    ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
                    i, sizes[id], a.groups, trace.jumps, trace.sfu, trace.r4_early,
                    trace.raw2, trace.acc1, trace.divergent,
                    trace.serial[0].fills + trace.serial[1].fills + trace.serial[2].fills);
        if (fetch_log) {
            require(!fetches.overflow, "fetch trace exceeds transition limit");
            fprintf(fetch_log, "%u,%u,%" PRIu64, i, sizes[id], a.groups);
            for (unsigned k = 0; k < FETCH_MODELS; k++) {
                fetch_model_t *m = &fetches.model[k];
                fprintf(fetch_log, ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64,
                        m->misses, m->wait, m->joined, m->queue);
                fprintf(fetch_log, ",%" PRIu64, m->concurrent);
            }
            fputc('\n', fetch_log);
        }
        if (l2_log) {
            uint64_t reads = 0, samples = 0;
            for (unsigned j = 0; j < 3; j++) {
                reads += l2.code[j].fills;
                samples += l2.texture[j].fills;
            }
            fprintf(l2_log, "%u,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64, i, sizes[id], a.groups, reads, samples);
            for (unsigned k = 0; k < L2_MODELS; k++) {
                l2_candidate_t *m = &l2.models[k];
                fprintf(l2_log, ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64,
                        m->instruction, m->texture, m->displaced_code, m->displaced_texture);
            }
            fputc('\n', l2_log);
        }
        if (paths_log) {
            ilines_flush(&paths);
            require(!paths.overflow, "instruction path exceeds replay limits");
            uint64_t ic = paths.slice[0].fills + paths.slice[1].fills + paths.slice[2].fills;
            fprintf(paths_log, "%u,%u,%" PRIu64 ",%u,%" PRIu64, i, sizes[id], a.groups, tex, ic);
            for (unsigned k = 0; k < 4; k++) fprintf(paths_log, ",%" PRIu64, paths.shared[k].fills);
            fprintf(paths_log, ",%u\n", paths.peak_lines);
        }
        fflush(stdout);
    }
    require(unique==header[3] && ftell(f)==header[1] && fgetc(f)==EOF, "size or program count mismatch");
    if (extra) require(!fclose(extra), "write footprint");
    if (cache_log) require(!fclose(cache_log), "write cache log");
    if (line_log) require(!fclose(line_log), "write line log");
    if (issue_log) require(!fclose(issue_log), "write issue log");
    if (fetch_log) require(!fclose(fetch_log), "write fetch log");
    if (l2_log) require(!fclose(l2_log), "write L2 log");
    if (paths_log) require(!fclose(paths_log), "write instruction path log");
    fclose(f);
    return 0;
}
