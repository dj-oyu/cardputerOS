/* Host only. Read a trusted QRP1 diagnostic capture, never execute native
 * code. Reconstruct approximate fragment batches and replay their dynamic
 * paths. No hardware counters or shader names enter this model. */
#include "../tests/host/v3d/qpu_sim.h"
#include <stdlib.h>
#include <inttypes.h>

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

/* TMU descriptors and texture contents are deliberately absent. Branches
 * depending on sample values will follow the transparent black path. */
static void sample(void *ctx, const float s[16], const float t[16],
                   const uint32_t desc[2], uint32_t out[16])
{
    (void)desc;
    if (ctx) for (unsigned i = 0; i < 16; i++) {
        unsigned id = cell(t[i])*32 + cell(s[i]);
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
                qperf_t *p = &slice[(group/4)%3];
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
            }
        }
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
    require(argc == 2 || argc == 3, "usage: qpu_replay capture.bin [footprint.csv]");
    FILE *f = fopen(argv[1], "rb");
    require(f != NULL, "open capture");
    uint32_t header[4];
    require(fread(header, sizeof(header), 1, f) == 1 && header[0] == 0x31505251 &&
            header[1] <= 1048576 && header[2] && header[2] <= 32768 &&
            header[3] && header[3] <= 64, "invalid QRP1 header");
    FILE *extra = argc == 3 ? fopen(argv[2], "w") : NULL;
    require(argc == 2 || extra, "open footprint");
    if (extra) fprintf(extra, "index,words,groups,cells\n");
    unsigned unique = 0;
    puts("index,program,width,height,target,vertices,words,lookups,groups,dual,branches,qpu_valid_cycles,tmu_quads,icache_misses,qpu_tmu_wait_cycles,qpu_scoreboard_wait_cycles");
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
        sim.code = programs[id];
        sim.words = sizes[id];
        sim.unif = inputs;
        sim.unif_words = u+2*tex;
        sim.tmu = sample;
        sim.tmu_ctx = extra;
        cells = 0;
        total_t a = predict(w,h,r[2],r[3],84);
        printf("%u,%u,%u,%u,%u,%u,%u,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64
               ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
               i,id,w,h,r[2],r[3],sizes[id],tex,a.groups,a.dual,a.branches,
               a.issued*4,a.quads,a.misses,a.tmu,a.sb);
        if (extra) fprintf(extra, "%u,%u,%" PRIu64 ",%" PRIu64 "\n", i, sizes[id], a.groups, cells);
        fflush(stdout);
    }
    require(unique==header[3] && ftell(f)==header[1] && fgetc(f)==EOF, "size or program count mismatch");
    if (extra) require(!fclose(extra), "write footprint");
    fclose(f);
    return 0;
}
