/* `sched`: what the scheduler costs.  To compare before and after a change: the same clock (`power policy performance`), nothing else running. */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/resident.h>
#include <cz/smp.h>
#include <cz/tty.h>
#include <stdlib.h>
#include <string.h>

#define N      2000
#define ROUNDS 9

typedef struct { cz_sem_t a, b, done; cz_mutex_t m; volatile bool stop;
#ifdef CZ_POOL_RESIDENT
    cz_resident_t r;
#endif
} sb_t;

static int by_size(const void *a, const void *b) { u32 x = *(const u32 *)a, y = *(const u32 *)b; return x < y ? -1 : x > y; }

static void yields(void *arg)
{
    sb_t *s = arg;
    while (!s->stop)
        cz_yield();
    cz_sem_post(&s->done);
}
static void answers(void *arg)
{
    sb_t *s = arg;
    for (;;) {
        cz_sem_wait(&s->a, -1);
        if (s->stop)
            break;
        cz_sem_post(&s->b);
    }
    cz_sem_post(&s->done);
}
static void locks(void *arg)
{
    sb_t *s = arg;
    while (!s->stop) {
        cz_mutex_lock(&s->m);
        cz_yield();                  /* the other one comes to wait for it */
        cz_mutex_unlock(&s->m);
    }
    cz_sem_post(&s->done);
}
static void nothing(void *arg, int i, int core) { (void)arg; (void)i; (void)core; }
static void no_item(void *arg) { (void)arg; }
#ifdef CZ_POOL_RESIDENT
static int no_work(void *arg) { (void)arg; return 0; }
#endif

static void one(sb_t *s, int what)
{
    switch (what) {
    case 0: cz_mutex_lock(&s->m); cz_mutex_unlock(&s->m); break;
    case 1: case 2: cz_yield(); break;
    case 3: cz_sem_post(&s->a); cz_sem_wait(&s->b, -1); break;
    case 4: cz_mutex_lock(&s->m); cz_yield(); cz_mutex_unlock(&s->m); break;
    case 5: cz_parallel_for(CZ_MAX_CORES, nothing, NULL); break;
    case 6: cz_offload(no_item, NULL); break;
#ifdef CZ_POOL_RESIDENT
    case 7:
        if (!cz_res_start(&s->r, no_work, NULL))
            cz_res_join(&s->r, NULL);
        break;
#endif
    }
}

static int cmd_sched(cz_tty_t *t, int argc, char **argv)
{
    static const struct { const char *name; cz_thread_fn beside; int n; } W[] = {
        { "lock and unlock a free mutex", NULL, N }, { "yield, nobody else", NULL, N }, { "yield to another and back", yields, N },
        { "semaphore, there and back", answers, N }, { "mutex, two that want it", locks, N }, { "an empty cz_parallel_for", NULL, N / 4 },
        { "an empty cz_offload", NULL, N / 4 },
#ifdef CZ_POOL_RESIDENT
        { "an empty resident", NULL, N / 4 },
#endif

    };
    if (argc < 2 || strcmp(argv[1], "bench")) {
        cz_tty_puts(t, "usage: sched bench\n");
        return 1;
    }
    sb_t *s = cz_calloc(1, sizeof(*s));
    if (!s)
        return 1;
    const int prio = cz_thread_get_prio(cz_thread_self());
    u32 got[200];
    cz_tty_puts(t, "ns each, fastest / median / slowest of 9 rounds\n");
    for (int w = 0; w < (int)CZ_ARRAY_SIZE(W); w++) {
        s->stop = false;
        if (W[w].beside && !cz_thread_create("schedbench", W[w].beside, s, 8192, prio))
            break;
        one(s, w);                   /* the other thread and the cores are there */
        const u32 rings = cz_irq_count(CZ_IRQ_LOCAL_MBOX0);
        for (int r = 0; r < ROUNDS; r++) {
            const u64 at = cz_time_us();
            for (int i = 0; i < W[w].n; i++)
                one(s, w);
            got[r] = (u32)((cz_time_us() - at) * 1000 / W[w].n);
        }
        s->stop = true;
        if (W[w].beside) {
            cz_sem_post(&s->a);
            cz_sem_wait(&s->done, -1);
            cz_sem_init(&s->a, 0);
        }
        qsort(got, ROUNDS, sizeof(got[0]), by_size);
        const u32 rung = (cz_irq_count(CZ_IRQ_LOCAL_MBOX0) - rings) * 100 / (u32)(ROUNDS * W[w].n);
        cz_tty_printf(t, "%-30s %6u %6u %6u", W[w].name, got[0], got[ROUNDS / 2], got[ROUNDS - 1]);
        cz_tty_printf(t, rung ? "   %u.%02u interrupts by workers\n" : "\n", rung / 100, rung % 100);
    }
    for (int i = 0; i < (int)CZ_ARRAY_SIZE(got); i++) {
        const u64 at = cz_time_us();
        cz_sleep_us(2000);
        got[i] = (u32)(cz_time_us() - at - 2000);
    }
    qsort(got, CZ_ARRAY_SIZE(got), sizeof(got[0]), by_size);
    cz_tty_printf(t, "late after sleeping 2 ms, us: median %u, 1 of 100 %u, most %u\n", got[100], got[197], got[199]);
    cz_free(s);
    return 0;
}
CZ_SHELL_CMD(sched, "sched bench - what switching, locks and wakeups cost", cmd_sched);
