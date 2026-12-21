/* Host tests for services/heavy: the unit contract that a multicore scheduler
 * relies on.  Units run in index order, in random legal orders and on real
 * threads (under ThreadSanitizer), and must give the golden digest. */
#include <cz/heavy.h>
#include "compile.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static cz_heavy_t mk(int kind, int scale)
{
    cz_heavy_t h;
    void *m = aligned_alloc(64, (cz_heavy_mem_size(kind, scale) + 63) & ~(size_t)63);
    if (!m || cz_heavy_init(&h, kind, scale, m)) { puts("init failed"); exit(1); }
    return h;
}

/* A minimal shared-queue scheduler: what the kernel's will have to do. */
typedef struct {
    cz_heavy_t *h;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int *ready, nready, done, *pending, cores;
    unsigned seed;
} pool_t;

static void *worker(void *arg)
{
    pool_t *p = arg;
    pthread_mutex_lock(&p->mu);
    int core = p->cores++;
    while (p->done < p->h->n) {
        if (!p->nready) {
            pthread_cond_wait(&p->cv, &p->mu);
            continue;
        }
        int k = rand_r(&p->seed) % p->nready, i = p->ready[k], s[2];
        p->ready[k] = p->ready[--p->nready];
        pthread_mutex_unlock(&p->mu);
        cz_heavy_unit(p->h, i, core);
        pthread_mutex_lock(&p->mu);
        p->done++;
        for (int j = cz_heavy_succs(p->h, i, s); j-- > 0;)
            if (--p->pending[s[j]] == 0)
                p->ready[p->nready++] = s[j];
        pthread_cond_broadcast(&p->cv);
    }
    pthread_mutex_unlock(&p->mu);
    return NULL;
}

static u32 run_pool(cz_heavy_t *h, int threads, unsigned seed)
{
    pool_t p = { .h = h, .seed = seed };
    pthread_t t[8];
    pthread_mutex_init(&p.mu, NULL);
    pthread_cond_init(&p.cv, NULL);
    p.ready = malloc(sizeof(int) * (size_t)h->n);
    p.pending = malloc(sizeof(int) * (size_t)h->n);
    cz_heavy_reset(h);
    for (int i = 0; i < h->n; i++)
        if ((p.pending[i] = cz_heavy_ndeps(h, i)) == 0)
            p.ready[p.nready++] = i;
    for (int i = 0; i < threads; i++)
        pthread_create(&t[i], NULL, worker, &p);
    for (int i = 0; i < threads; i++)
        pthread_join(t[i], NULL);
    free(p.ready);
    free(p.pending);
    return cz_heavy_digest(h);
}

/* Plain full-matrix edit distance, to check the tiled one. */
static void check_wave_distance(void)
{
    cz_heavy_t h = mk(CZ_HEAVY_WAVE, 1);
    enum { N = 24 * 256 };
    const u8 *a = h.mem, *b = a + N;              /* wave_layout(): a, then b */
    static int row[N + 1];
    for (int j = 0; j <= N; j++) row[j] = j;
    for (int i = 1; i <= N; i++) {
        int diag = row[0];
        row[0] = i;
        for (int j = 1; j <= N; j++) {
            int up = row[j], v = diag + (a[i - 1] != b[j - 1]);
            if (up + 1 < v) v = up + 1;
            if (row[j - 1] + 1 < v) v = row[j - 1] + 1;
            diag = up;
            row[j] = v;
        }
    }
    for (int i = 0; i < h.n; i++) cz_heavy_unit(&h, i, 0);
    const u16 *top = (const u16 *)(const void *)(b + N);
    int bad = 0;
    for (int j = 0; j < N; j++) bad += top[j] != row[j + 1];
    CHECK(!bad, "wave: %d of %d cells of the last row differ", bad, N);
    printf("wave: edit distance %d\n", row[N]);
    free(h.mem);
}

static void check_kind(int kind)
{
    cz_heavy_t h = mk(kind, 1);
    for (int i = 0; i < h.n; i++) cz_heavy_unit(&h, i, 0);
    u32 d = cz_heavy_digest(&h);
    CHECK(d == cz_heavy_golden(kind), "%s: digest 0x%08x, golden 0x%08x", cz_heavy_name(kind), d, cz_heavy_golden(kind));
    int *in = calloc((size_t)h.n, sizeof(int));
    for (int i = 0; i < h.n; i++) {
        int s[2];
        for (int j = cz_heavy_succs(&h, i, s); j-- > 0;) {
            CHECK(s[j] > i && s[j] < h.n, "%s: edge %d -> %d", cz_heavy_name(kind), i, s[j]);
            in[s[j]]++;
        }
    }
    for (int i = 0; i < h.n; i++) CHECK(in[i] == cz_heavy_ndeps(&h, i), "%s: ndeps(%d)", cz_heavy_name(kind), i);
    free(in);
    CHECK(run_pool(&h, 1, 1) == d, "%s: random order", cz_heavy_name(kind));
    CHECK(run_pool(&h, 4, 2) == d, "%s: 4 threads", cz_heavy_name(kind));
    cz_heavy_unit(&h, h.n - 1, 0);
    CHECK(cz_heavy_digest(&h) != d, "%s: a unit that ran twice is not noticed", cz_heavy_name(kind));
    printf("%s: %d units, digest %08x\n", cz_heavy_name(kind), h.n, d);
    free(h.mem);
}

static void check_plan(void)
{
    cz_heavy_t h = mk(CZ_HEAVY_WAVE, 1);
    u32 *t = malloc(sizeof(u32) * (size_t)h.n);
    u64 *scratch = malloc(sizeof(u64) * 2 * (size_t)h.n);
    cz_heavy_plan_t p;
    for (int i = 0; i < h.n; i++) t[i] = 10;
    cz_heavy_plan(&h, t, 1, scratch, &p);
    CHECK(p.work_us == 5760 && p.queue_us == 5760 && p.split_us == 5760, "wave: 1 core");
    CHECK(p.span_us == 470, "wave: span %llu, not 24 + 24 - 1 units", (unsigned long long)p.span_us);
    for (int c = 2; c <= 8; c++) {
        cz_heavy_plan(&h, t, c, scratch, &p);
        u64 lb = CZ_MAX(p.span_us, p.work_us / (u64)c);
        /* Graham: any greedy schedule is within work/c + span */
        CHECK(p.queue_us >= lb && p.queue_us <= p.work_us / (u64)c + p.span_us, "wave: queue on %d cores", c);
        CHECK(p.split_us >= lb, "wave: split on %d cores", c);
    }
    h.kind = CZ_HEAVY_HASH;              /* no dependencies, 1 slow unit first */
    h.n = 4;
    t[0] = 30;
    cz_heavy_plan(&h, t, 2, scratch, &p);
    CHECK(p.work_us == 60 && p.span_us == 30 && p.queue_us == 30 && p.split_us == 40, "independent: %llu %llu %llu %llu",
          (unsigned long long)p.work_us, (unsigned long long)p.span_us, (unsigned long long)p.queue_us,
          (unsigned long long)p.split_us);
    free(t); free(scratch); free(h.mem);
}

/* The sources and results of all packages as one C program for the host's
 * compiler: it prints the packages whose result it does not agree with. */
static void emit_c(const char *path, int scale)
{
    cz_heavy_t h = mk(CZ_HEAVY_COMPILE, scale);
    int pkgs = COMPILE_PKGS * scale;
    u32 lo = ~0u, hi = 0, sum = 0;
    for (int i = 0; i < h.n; i++) cz_heavy_unit(&h, i, 0);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "#include <stdio.h>\ntypedef unsigned u32;\n");
    for (int i = 0; i < pkgs * COMPILE_FILES; i++) {
        u32 n;
        const char *s = compile_source(h.mem, i, &n);
        CHECK(n, "file %d does not fit", i);
        fwrite(s, 1, n, f);
        lo = CZ_MIN(lo, n);
        hi = CZ_MAX(hi, n);
        sum += n;
    }
    fprintf(f, "int main(void)\n{\n    int bad = 0;\n");
    for (int p = 0; p < pkgs; p++) {
        char e[32];
        u32 v;
        bool ok = compile_value(h.mem, pkgs, p, &v);
        CHECK(ok, "package %d was not built", p);
        compile_entry_name(p, e);
        fprintf(f, "    if (%s(%du, 7u) != %uu) { bad++; printf(\"package %d differs\\n\"); }\n", e, p, v, p);
    }
    fprintf(f, "    printf(\"%d packages, %%d differ from the host compiler\\n\", bad);\n    return bad != 0;\n}\n", pkgs);
    fclose(f);
    printf("compile: %d files, %u KB, %u..%u bytes\n", pkgs * COMPILE_FILES, sum / 1024, lo, hi);
    free(h.mem);
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "--emit-c")) {
        emit_c(argv[2], atoi(argv[3]));
        return fails != 0;
    }
    CHECK(!cz_heavy_mem_size(CZ_HEAVY_KINDS, 1) && !cz_heavy_mem_size(0, 0) &&
          !cz_heavy_mem_size(0, CZ_HEAVY_SCALE_MAX + 1), "bad arguments accepted");
    for (int k = 0; k < CZ_HEAVY_KINDS; k++) check_kind(k);
    check_wave_distance();
    check_plan();
    printf(fails ? "%d FAILED\n" : "all heavy tests passed\n", fails);
    return fails != 0;
}
