/* Host tests for kernel/core/pool.c with pthreads as cores (ThreadSanitizer
 * and ASan/UBSan).  smp_priv.h and the few kernel calls are replaced here.
 * All "core 0" threads share one big lock, as cooperative threads do. */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include "../../../kernel/core/smp_priv.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { __atomic_fetch_add(&fails, 1, __ATOMIC_RELAXED); \
    printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

/* ---- the kernel, more or less ---- */
static pthread_mutex_t core0 = PTHREAD_MUTEX_INITIALIZER, pool_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t note_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t note_cv = PTHREAD_COND_INITIALIZER;
static unsigned note[CZ_POOL_CORES];            /* core 0: a sequence number; workers: pending */
static __thread int my_prio = CZ_PRIO_NORMAL;
static u32 start_mask = 0xF;

void *cz_malloc(size_t n) { return malloc(n); }
void cz_free(void *p) { free(p); }
cz_thread_t *cz_thread_self(void) { return NULL; }
static int warnings;
const char *cz_thread_name(cz_thread_t *t) { (void)t; return "test"; }
void cz_log(int l, const char *tag, const char *fmt, ...) { (void)l; (void)tag; (void)fmt; warnings++; }
int cz_thread_get_prio(cz_thread_t *t) { (void)t; return my_prio; }
static __thread bool delay_yield;
void cz_yield(void)
{
    pthread_mutex_unlock(&core0);
    /* Model another runnable thread retaining core 0 after cancellation. */
    if (delay_yield) usleep(30000);
    sched_yield();
    pthread_mutex_lock(&core0);
}
u64 cz_time_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000u + (u64)t.tv_nsec / 1000u;
}
u64 cz_smp_lock(void) { pthread_mutex_lock(&pool_mu); return 0; }
void cz_smp_unlock(u64 f) { (void)f; pthread_mutex_unlock(&pool_mu); }
void cz_smp_notify(int c)
{
    pthread_mutex_lock(&note_mu);
    note[c]++;
    pthread_cond_broadcast(&note_cv);
    pthread_mutex_unlock(&note_mu);
}
void cz_smp_idle(int c)
{
    pthread_mutex_lock(&note_mu);
    while (!note[c]) pthread_cond_wait(&note_cv, &note_mu);
    note[c] = 0;
    pthread_mutex_unlock(&note_mu);
}
void cz_smp_wait(bool (*cond)(void *), void *arg, int ms)
{
    pthread_mutex_unlock(&core0);
    for (;;) {
        pthread_mutex_lock(&note_mu);
        unsigned seq = note[0];
        pthread_mutex_unlock(&note_mu);
        if (cond(arg)) break;
        pthread_mutex_lock(&note_mu);
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_nsec += (ms % 1000) * 1000000L;
        t.tv_sec += ms / 1000 + t.tv_nsec / 1000000000L;
        t.tv_nsec %= 1000000000L;
        int e = 0;
        while (note[0] == seq && !e)
            e = ms < 0 ? pthread_cond_wait(&note_cv, &note_mu) : pthread_cond_timedwait(&note_cv, &note_mu, &t);
        pthread_mutex_unlock(&note_mu);
        if (e) break;
    }
    pthread_mutex_lock(&core0);
}
void cz_smp_check_stack(int c) { (void)c; }
u32 cz_smp_online(void) { return start_mask; }
static __thread bool on_worker;
static void *worker(void *a) { on_worker = true; cz_pool_worker((int)(intptr_t)a); }
u32 cz_smp_start(void)
{
    static bool done;
    if (!done) {
        done = true;
        for (int c = 1; c < CZ_POOL_CORES; c++) {
            pthread_t t;
            if (start_mask >> c & 1) {
                pthread_create(&t, NULL, worker, (void *)(intptr_t)c);
                pthread_detach(t);
            }
        }
    }
    return start_mask;
}

/* ---- jobs ---- */
typedef struct {
    int n, w;               /* w > 0: grid, i needs i-1 (same row) and i-w */
    int spin;
    u32 *val;               /* plain memory on purpose: TSan checks the ordering */
    int now, max_now;       /* units running at the same time */
 int by_caller; } ctx_t;

static u32 expect(const ctx_t *c, const u32 *v, int i)
{
    u32 x = (u32)i * 2654435761u;
    if (c->w && i % c->w) x ^= v[i - 1] * 31;
    if (c->w && i >= c->w) x += v[i - c->w] * 17;
    return x;
}
static void unit(void *p, int i)
{
    ctx_t *c = p;
    if (!on_worker) __atomic_add_fetch(&c->by_caller, 1, __ATOMIC_RELAXED);
    int k = __atomic_add_fetch(&c->now, 1, __ATOMIC_RELAXED), m = __atomic_load_n(&c->max_now, __ATOMIC_RELAXED);
    while (k > m && !__atomic_compare_exchange_n(&c->max_now, &m, k, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    for (volatile int s = 0; s < c->spin * (i % 7); s++) {}
    c->val[i] += expect(c, c->val, i);
    __atomic_sub_fetch(&c->now, 1, __ATOMIC_RELAXED);
}
static int ndeps(void *p, int i) { ctx_t *c = p; return (i % c->w != 0) + (i >= c->w); }
static int succs(void *p, int i, int *o)
{
    ctx_t *c = p;
    int k = 0;
    if (i % c->w != c->w - 1 && i + 1 < c->n) o[k++] = i + 1;
    if (i + c->w < c->n) o[k++] = i + c->w;
    return k;
}

static void run_q(int n, int w, int cores, int spin, bool quiet)
{
    ctx_t c = { .n = n, .w = w, .spin = spin, .val = calloc((size_t)n + 1, 4) };
    cz_pool_spec_t s = { .unit = unit, .ctx = &c, .n = n, .cores = cores, .ndeps = w ? ndeps : NULL, .succs = w ? succs : NULL, .quiet = quiet };
    pthread_mutex_lock(&core0);
    int r = cz_pool_run(&s);
    pthread_mutex_unlock(&core0);
    CHECK(r == 0, "run n=%d w=%d cores=%d: %d", n, w, cores, r);
    u32 *v = calloc((size_t)n + 1, 4);
    int bad = 0;
    for (int i = 0; i < n; i++) bad += c.val[i] != (v[i] = expect(&c, v, i));
    CHECK(!bad, "n=%d w=%d cores=%d: %d wrong units", n, w, cores, bad);
    if (quiet && start_mask > 1) CHECK(!c.by_caller, "quiet, but the caller ran %d units", c.by_caller);
    CHECK(c.max_now <= (cores ? cores : quiet && start_mask > 1 ? 3 : 4), "cores=%d but %d units at once", cores, c.max_now);
    free(v);
    free(c.val);
}

static void run(int n, int w, int cores, int spin) { run_q(n, w, cores, spin, false); }

static void *submitter(void *a)
{
    unsigned s = (unsigned)(intptr_t)a;
    my_prio = (int)(s % 4);
    for (int k = 0; k < 150; k++)
        run_q(rand_r(&s) % 200, rand_r(&s) % 3 ? 1 + rand_r(&s) % 12 : 0, rand_r(&s) % 5, 20, rand_r(&s) % 3 == 0);
    return NULL;
}

static void slow_unit(void *p, int i) { (void)p; if (i == 3) usleep(CZ_POOL_UNIT_US * 4); }

static void ms_unit(void *p, int i) { (void)p; (void)i; usleep(1000); }

static int cancel_after;
static bool cancelled(void *a) { (void)a; return --cancel_after <= 0; }
static int cyc_deps(void *p, int i) { (void)p; return i == 0 ? 0 : 1; }      /* 1 <-> 2 */
static int cyc_succs(void *p, int i, int *o) { (void)p; if (!i) return 0; o[0] = 3 - i; return 1; }

int main(int argc, char **argv)
{
    if (argc > 1) start_mask = (u32)strtoul(argv[1], NULL, 0);
    for (int cores = 0; cores <= 4; cores++) {
        run(0, 0, cores, 0);
        run(1, 0, cores, 0);
        run(2000, 0, cores, 50);
        run(1, 1, cores, 0);
        run(600, 24, cores, 200);
        run_q(2000, 0, cores, 50, true);
        run_q(600, 24, cores, 50, true);
        run_q(0, 0, cores, 0, true);
        run(300, 1, cores, 10);             /* a chain: never two at once */
    }
    pthread_t t[6];
    for (int i = 0; i < 6; i++) pthread_create(&t[i], NULL, submitter, (void *)(intptr_t)(i + 1));
    for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);

    ctx_t c = { .n = 5000, .spin = 200, .val = calloc(5000, 4) };
    cz_pool_spec_t s = { .unit = unit, .ctx = &c, .n = c.n, .cancelled = cancelled };
    pthread_mutex_lock(&core0);
    cancel_after = 3;
    CHECK(cz_pool_run(&s) == -CZ_ECANCELED && c.now == 0, "cancel");
    if (start_mask == 0xf) {
        s = (cz_pool_spec_t){ .unit = ms_unit, .n = 32, .cancelled = cancelled };
        cancel_after = 1;
        delay_yield = true;
        CHECK(cz_pool_run(&s) == -CZ_ECANCELED, "workers drained the job after cancellation");
        delay_yield = false;
    }
    cancel_after = 2;
    s = (cz_pool_spec_t){ .unit = ms_unit, .n = 20000, .cancelled = cancelled, .quiet = true };
    CHECK(cz_pool_run(&s) == -CZ_ECANCELED, "cancel a quiet job");
    s = (cz_pool_spec_t){ .unit = unit, .ctx = &c, .n = 3, .ndeps = cyc_deps, .succs = cyc_succs };
    CHECK(cz_pool_run(&s) == -CZ_EINVAL, "dependency cycle");
    s.succs = NULL;
    CHECK(cz_pool_run(&s) == -CZ_EINVAL, "ndeps without succs");
    cz_pool_stats_t st;
    cz_pool_stats(&st);
    CHECK(st.jobs == 0, "%d jobs left", st.jobs);
    /* a unit that takes too long is counted, and logged once in a while */
    u64 slow = st.slow;                     /* (a busy host may have made others slow) */
    s = (cz_pool_spec_t){ .unit = slow_unit, .n = 8 };
    for (int k = 0; k < 3; k++) CHECK(cz_pool_run(&s) == 0, "slow unit");
    cz_pool_stats(&st);
    CHECK(st.slow >= slow + 3 && st.max_us >= CZ_POOL_UNIT_US * 4, "slow units not counted: %llu", (unsigned long long)st.slow);
    CHECK(warnings >= 1 && warnings <= 3, "%d warnings", warnings);
    pthread_mutex_unlock(&core0);
    free(c.val);
    printf("units per core: %llu %llu %llu %llu\n", (unsigned long long)st.units[0], (unsigned long long)st.units[1],
           (unsigned long long)st.units[2], (unsigned long long)st.units[3]);
    printf(fails ? "%d FAILED\n" : "all pool tests passed\n", fails);
    fflush(stdout);
    _Exit(fails != 0);                      /* the workers never return */
}
