/* Kernel self test, built only with -D CZ_SELFTEST (tools/build.py -D CZ_SELFTEST).
 *
 * Extra variants (combine with -D CZ_SELFTEST):
 *   -D CZ_SELFTEST_CANARY   after the tests, overflow a thread stack: expect
 *                           "KERNEL PANIC: stack overflow in thread 'canary'"
 *   -D CZ_SELFTEST_PANIC    after the tests, panic on purpose (panic screen)
 *   -D CZ_SELFTEST_CONSOLE  console RX echo ("console rx: '<line>'") and a
 *                           TX burst; build with --skip services/shell so the
 *                           shell does not compete for console input
 * See tests/host/kernel/run.sh.
 */
#ifdef CZ_SELFTEST
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <string.h>
#include <stdio.h>
#include <cz/hal.h>
#include <cz/proc.h>
#include <cz/smp.h>
#include "sched_priv.h"

static int fails;
/* QEMU wakes a vCPU halted in WFI with host timer slack (macOS: up to ~10 ms),
 * so upper bounds on idle wakeups are generous; "never early" is strict. */
#define SLACK_US 15000
#define CHECK(c) do { if (!(c)) { fails++; CZ_LOGE("selftest", "FAIL %s:%d %s", __FILE__, __LINE__, #c); } } while (0)
#define LOG(...) CZ_LOGI("selftest", __VA_ARGS__)
/* a check inside a loop: counts into `bad` and logs the first few lines that failed */
#define BAD(c) do { if (c) { if (bad++ < 4) CZ_LOGE("selftest", "bad %s:%d %s", __FILE__, __LINE__, #c); } } while (0)
/* let lower-priority threads run until `cond` holds, at most `ms` ms. A fixed cz_sleep_ms(1)
 * is not enough: under a loaded host QEMU's clock can pass 1 ms before they got the CPU. */
#define WAIT_UNTIL(cond, ms) do { for (int w_ = 0; w_ < (ms) && !(cond); w_++) cz_sleep_ms(1); } while (0)

static u32 rng_state = 0x12345678;
static u32 rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

/* ---- basic: sleep, waitq timeout, sem, periodic timer ----------------------- */
static cz_waitq_t wq;
static volatile int counter;
static cz_sem_t sem;

static void worker(void *arg)
{
    int id = (int)(uintptr_t)arg;
    for (int i = 0; i < 3; i++) {
        cz_sleep_ms(10 * (id + 1));
        counter++;
    }
    cz_sem_post(&sem);
}

static void tcb(cz_timer_t *t, void *arg) { (*(int *)arg)++; }

static void test_basic(void)
{
    u64 t0 = cz_time_us();
    cz_sleep_ms(50);
    u64 dt = cz_time_us() - t0;
    CHECK(dt >= 50000 && dt < 50000 + SLACK_US);
    LOG("sleep 50ms -> %llu us", (unsigned long long)dt);

    cz_waitq_init(&wq);
    t0 = cz_time_us();
    int r = cz_waitq_wait(&wq, 30);
    CHECK(r == -CZ_ETIMEDOUT);
    CHECK(cz_time_us() - t0 >= 30000);
    CHECK(cz_waitq_wait(&wq, 0) == -CZ_ETIMEDOUT);
    CHECK(cz_waitq_wait_until(&wq, cz_time_us()) == -CZ_ETIMEDOUT);

    cz_sem_init(&sem, 0);
    counter = 0;
    for (int i = 0; i < 4; i++)
        CHECK(cz_thread_create("worker", worker, (void *)(uintptr_t)i, 0, CZ_PRIO_NORMAL) != NULL);
    for (int i = 0; i < 4; i++)
        CHECK(cz_sem_wait(&sem, 1000) == 0);
    CHECK(counter == 12);

    int ticks = 0;
    cz_timer_t tm = {0};
    cz_timer_start(&tm, 10, 10, tcb, &ticks);
    cz_sleep_ms(105);
    cz_timer_stop(&tm);
    CHECK(ticks >= 9 && ticks <= 11);
    LOG("periodic timer ticks in 105ms: %d", ticks);

    char buf[128];
    snprintf(buf, sizeof(buf), "%d %u %x %s %5.2f %-4s| %08llx %c", -42, 42u, 0xbeef, "str", 3.14159, "ab", 0x1234ULL, 'z');
    CHECK(strcmp(buf, "-42 42 beef str  3.14 ab  | 00001234 z") == 0);
    LOG("printf: '%s'", buf);
}

/* Wakeup precision: lateness of 20 x 5 ms sleeps, idle (WFI) and while
 * another thread keeps the CPU busy (no WFI).  Under QEMU the idle numbers
 * include the host's timer slack. */
static volatile bool spin_run;
static void spinner(void *arg)
{
    while (spin_run)
        cz_yield();
}

static void sleep_jitter(const char *what)
{
    u64 mn = ~0ULL, mx = 0, sum = 0;
    for (int i = 0; i < 20; i++) {
        u64 t0 = cz_time_us();
        cz_sleep_us(5000);
        u64 late = cz_time_us() - t0 - 5000;
        sum += late;
        if (late < mn) mn = late;
        if (late > mx) mx = late;
    }
    LOG("wakeup lateness (%s): min %llu avg %llu max %llu us", what, (unsigned long long)mn,
        (unsigned long long)(sum / 20), (unsigned long long)mx);
}

static void test_precision(void)
{
    sleep_jitter("idle/WFI");
    spin_run = true;
    cz_thread_t *t = cz_thread_create("spin", spinner, NULL, 4096, CZ_PRIO_LOW);
    sleep_jitter("CPU busy");
    spin_run = false;
    cz_thread_join(t);
}

/* ---- threads: create / exit / join ------------------------------------------- */
static volatile int tcount;
static void short_thread(void *arg)
{
    int mode = (int)(uintptr_t)arg;
    if (mode == 1)
        cz_yield();
    else if (mode == 2)
        cz_sleep_ms(1);
    tcount++;
    if (mode == 3)
        cz_thread_exit();
}

static void sleeper_thread(void *arg) { cz_sleep_ms((u32)(uintptr_t)arg); }

static void test_threads(void)
{
    cz_sched_stats_t st0, st1;
    cz_heap_stats_t h0, h1;
    cz_sleep_ms(2);
    cz_sched_stats(&st0);
    cz_heap_stats(&h0);
    u64 t0 = cz_time_us();
    tcount = 0;
    for (int i = 0; i < 100; i++) {
        cz_thread_t *t = cz_thread_create("short", short_thread, (void *)(uintptr_t)(i % 4), 4096, i % 3);
        CHECK(t != NULL);
        cz_thread_join(t);
        CHECK(tcount == i + 1);
    }
    /* batch: 20 at once, joined in reverse order */
    cz_thread_t *ts[20];
    for (int i = 0; i < 20; i++)
        ts[i] = cz_thread_create("batch", short_thread, (void *)(uintptr_t)(i % 4), 4096, CZ_PRIO_NORMAL);
    for (int i = 19; i >= 0; i--)
        cz_thread_join(ts[i]);
    CHECK(tcount == 120);
    u64 dt = cz_time_us() - t0;

    /* late join: the exited thread's handle must not be reused by a new one */
    cz_thread_t *a = cz_thread_create("late", short_thread, (void *)0, 4096, CZ_PRIO_NORMAL);
    cz_sleep_ms(3);   /* a exits and gets reaped */
    cz_thread_t *b = cz_thread_create("other", sleeper_thread, (void *)(uintptr_t)50, 4096, CZ_PRIO_NORMAL);
    CHECK(a != b);
    u64 tj = cz_time_us();
    cz_thread_join(a);
    CHECK(cz_time_us() - tj < 2000);   /* no sleep involved */
    cz_thread_join(b);
    CHECK(cz_time_us() - tj >= 45000);
    cz_thread_join(cz_thread_self());   /* must not deadlock */

    cz_sleep_ms(2);   /* let the last zombies be reaped */
    cz_sched_stats(&st1);
    cz_heap_stats(&h1);
    CHECK(st1.threads == st0.threads);
    /* TCBs, also the 32 in the graveyard, are not in the heap: they would split it */
    CHECK(h1.used <= h0.used + 4 * 1024);
    LOG("threads: 123 create/exit/join in %llu us, %llu ctx switches, heap delta %ld",
        (unsigned long long)dt, (unsigned long long)(st1.ctx_switches - st0.ctx_switches),
        (long)(h1.used - h0.used));
}

/* ---- mutex contention ----------------------------------------------------------- */
static cz_mutex_t mtx;          /* zero-initialised on purpose */
static volatile int shared, inside, violations;
static cz_sem_t mdone;

static void mutex_thread(void *arg)
{
    for (int i = 0; i < 200; i++) {
        cz_mutex_lock(&mtx);
        if (inside)
            violations++;
        inside = 1;
        int v = shared;
        if (i % 3 == 0)
            cz_yield();
        else if (i % 17 == 0)
            cz_sleep_ms(1);
        shared = v + 1;
        inside = 0;
        cz_mutex_unlock(&mtx);
        if (i % 5 == 0)
            cz_yield();
    }
    cz_sem_post(&mdone);
}

static void trylock_thread(void *arg) { *(volatile bool *)arg = cz_mutex_trylock(&mtx); }

static void test_mutex(void)
{
    shared = inside = violations = 0;
    cz_sem_init(&mdone, 0);
    u64 t0 = cz_time_us();
    for (int i = 0; i < 4; i++)
        cz_thread_create("mtx", mutex_thread, NULL, 4096, i & 1 ? CZ_PRIO_NORMAL : CZ_PRIO_LOW);
    for (int i = 0; i < 4; i++)
        CHECK(cz_sem_wait(&mdone, 5000) == 0);
    CHECK(shared == 800);
    CHECK(violations == 0);
    /* recursion + trylock from another thread */
    cz_mutex_lock(&mtx);
    cz_mutex_lock(&mtx);
    CHECK(cz_mutex_trylock(&mtx));
    volatile bool got = true;
    cz_thread_t *t = cz_thread_create("try", trylock_thread, (void *)&got, 4096, CZ_PRIO_NORMAL);
    cz_thread_join(t);
    CHECK(!got);
    cz_mutex_unlock(&mtx);
    cz_mutex_unlock(&mtx);
    cz_mutex_unlock(&mtx);
    CHECK(mtx.owner == NULL);
    LOG("mutex: 4x200 contended sections ok in %llu us", (unsigned long long)(cz_time_us() - t0));
}

/* ---- priority inheritance ----------------------------------------------------------
 * LOW holds a mutex across a sleep (like SD I/O under vfs_lock), NORMAL keeps
 * the CPU (yielding), HIGH waits for the mutex.  Without inheritance LOW
 * cannot run again until NORMAL is done (~400 ms); with it LOW runs at HIGH,
 * releases the mutex, and HIGH gets it after LOW's 20 ms sleep.            */
static cz_mutex_t pi_m1, pi_m2;
static volatile bool pi_spin;
static volatile int pi_low_prio_boosted, pi_low_prio_after;
static volatile u64 pi_high_wait_us;
static cz_sem_t pi_done;

static void pi_low(void *arg)
{
    cz_mutex_lock(&pi_m1);
    cz_sleep_ms((u32)(uintptr_t)arg);
    pi_low_prio_boosted = cz_thread_get_prio(cz_thread_self());
    cz_mutex_unlock(&pi_m1);
    pi_low_prio_after = cz_thread_get_prio(cz_thread_self());
    cz_sem_post(&pi_done);
}

static void pi_spinner(void *arg)
{
    u64 end = cz_time_us() + 400000;
    while (pi_spin && cz_time_us() < end)
        cz_yield();
    cz_sem_post(&pi_done);
}

static void pi_high(void *arg)
{
    u64 t0 = cz_time_us();
    cz_mutex_lock(&pi_m1);
    pi_high_wait_us = cz_time_us() - t0;
    cz_mutex_unlock(&pi_m1);
    pi_spin = false;
    cz_sem_post(&pi_done);
}

/* chain: B (NORMAL) holds m2 and waits for m1 (held by A, LOW); C (HIGH)
 * waits for m2: A must run at HIGH */
static void pi_mid(void *arg)
{
    cz_mutex_lock(&pi_m2);
    cz_mutex_lock(&pi_m1);
    cz_mutex_unlock(&pi_m1);
    cz_mutex_unlock(&pi_m2);
    cz_sem_post(&pi_done);
}

static void pi_top(void *arg)
{
    cz_mutex_lock(&pi_m2);
    cz_mutex_unlock(&pi_m2);
    cz_sem_post(&pi_done);
}

static void test_prio_inherit(void)
{
    cz_sem_init(&pi_done, 0);
    /* set_prio / get_prio */
    cz_thread_t *self = cz_thread_self();
    cz_thread_set_prio(self, CZ_PRIO_HIGH);
    CHECK(cz_thread_get_prio(self) == CZ_PRIO_HIGH);
    cz_thread_set_prio(self, CZ_PRIO_NORMAL);
    CHECK(cz_thread_get_prio(self) == CZ_PRIO_NORMAL);

    pi_spin = true;
    pi_high_wait_us = 0;
    cz_thread_create("pi-low", pi_low, (void *)(uintptr_t)20, 4096, CZ_PRIO_LOW);
    WAIT_UNTIL(pi_m1.owner != NULL, 1000);  /* pi-low takes the mutex and sleeps */
    CHECK(pi_m1.owner != NULL);
    cz_thread_create("pi-spin", pi_spinner, NULL, 4096, CZ_PRIO_NORMAL);
    cz_thread_create("pi-high", pi_high, NULL, 4096, CZ_PRIO_HIGH);
    for (int i = 0; i < 3; i++)
        CHECK(cz_sem_wait(&pi_done, 2000) == 0);
    CHECK(pi_low_prio_boosted == CZ_PRIO_HIGH);
    CHECK(pi_low_prio_after == CZ_PRIO_LOW);
    CHECK(pi_high_wait_us > 0 && pi_high_wait_us < 100000);
    LOG("prio inherit: HIGH waited %llu us for LOW's mutex while NORMAL spun (LOW ran at %d)",
        (unsigned long long)pi_high_wait_us, pi_low_prio_boosted);

    /* A holds m1 for 300 ms: long enough to look at the chain even when QEMU's host is busy */
    cz_thread_t *a = cz_thread_create("pi-a", pi_low, (void *)(uintptr_t)300, 4096, CZ_PRIO_LOW);
    WAIT_UNTIL(pi_m1.owner == a, 1000);
    cz_thread_t *b = cz_thread_create("pi-b", pi_mid, NULL, 4096, CZ_PRIO_NORMAL);
    WAIT_UNTIL(pi_m2.owner == b, 1000);
    cz_thread_t *c = cz_thread_create("pi-c", pi_top, NULL, 4096, CZ_PRIO_HIGH);
    WAIT_UNTIL(cz_thread_get_prio(a) == CZ_PRIO_HIGH, 200);
    CHECK(pi_m1.owner == a);              /* A still holds m1: the chain is still there */
    CHECK(cz_thread_get_prio(b) == CZ_PRIO_HIGH);
    CHECK(cz_thread_get_prio(a) == CZ_PRIO_HIGH);
    for (int i = 0; i < 3; i++)
        CHECK(cz_sem_wait(&pi_done, 2000) == 0);
    cz_thread_join(c);
    CHECK(pi_m1.owner == NULL && pi_m2.owner == NULL);
}

/* ---- processes --------------------------------------------------------------------- */
static volatile int pr_closed, pr_atexit, pr_ready;
static void pr_close(void *obj) { pr_closed++; cz_free(obj); }
static const cz_handle_ops_t pr_ops = { "test", pr_close };
static void pr_atexit_fn(void *arg) { pr_atexit++; }

static void pr_helper(void *arg)
{
    while (!cz_proc_stopping())
        cz_proc_sleep_ms(10000);
}

static int pr_main(void *arg)
{
    cz_proc_thread_create("pr-helper", pr_helper, NULL, 4096, CZ_PRIO_LOW);
    cz_handle_add(&pr_ops, cz_malloc(32));
    int h = cz_handle_add(&pr_ops, cz_malloc(32));
    if (cz_handle_get(h, &pr_ops) == NULL)
        return 1;
    cz_proc_atexit(pr_atexit_fn, NULL);
    void *keep = cz_proc_malloc(1000);       /* never freed: the cleanup frees it */
    void *q = cz_proc_realloc(cz_proc_malloc(10), 5000);
    if (!keep || !q || cz_proc_usable_size(q) != 5000)
        return 2;
    pr_ready++;
    while (!cz_proc_sleep_ms(10000))
        ;
    return 7;
}

static int pr_limit_main(void *arg)
{
    if (cz_proc_malloc(8192))
        return 1;
    void *a = cz_proc_malloc(3000);
    if (!a || cz_proc_malloc(2000))
        return 2;
    cz_proc_free(a);
    return cz_proc_malloc(4000) ? 0 : 3;
}

static void pr_exiter(void *arg) { cz_proc_exit(3); }

/* a thread a LOW process asks to create at HIGH runs at LOW */
static void pr_idle(void *arg) { }
static int pr_prio_main(void *arg)
{
    /* the worker of a service, started on its first use: the kernel's */
    cz_thread_t *k = cz_thread_create("pr-svc", pr_idle, NULL, 4096, CZ_PRIO_HIGH);
    cz_proc_info_t me;
    if (!k || cz_thread_get_prio(k) != CZ_PRIO_HIGH || cz_proc_info(cz_proc_getpid(), &me) || me.threads != 1)
        return -2;
    cz_thread_join(k);
    cz_thread_t *t = cz_proc_thread_create("pr-hi", pr_idle, NULL, 4096, CZ_PRIO_HIGH);
    int prio = t ? cz_thread_get_prio(t) : -1;
    if (t)
        cz_thread_join(t);
    return prio;
}
static int pr_exit_main(void *arg)
{
    cz_proc_thread_create("pr-exit", pr_exiter, NULL, 4096, CZ_PRIO_LOW);
    while (!cz_proc_sleep_ms(10000))
        ;
    return 0;                                /* ignored: cz_proc_exit(3) came first */
}

static int pr_quick(void *arg) { return (int)(uintptr_t)arg; }

/* every process has ended (only zombies are left), and `gone` is not listed */
static bool pr_all_ended(cz_pid_t gone)
{
    cz_proc_info_t list[CZ_PROC_MAX];
    int n = cz_proc_list(list, CZ_PROC_MAX);
    for (int i = 0; i < n; i++)
        if (list[i].state != CZ_PROC_ZOMBIE || list[i].pid == gone)
            return false;
    return true;
}

static void test_proc(void)
{
    CHECK(cz_proc_getpid() == 0 && cz_proc_self() == NULL);
    CHECK(cz_handle_add(&pr_ops, NULL) == -CZ_ENOSYS);
    CHECK(cz_proc_kill(32767, CZ_SIGTERM) == -CZ_ENOENT);
    cz_proc_spec_t spec = { .name = "pr", .main = pr_main, .prio = CZ_PRIO_LOW, .stack_size = 8192 };
    cz_heap_stats_t h0, h1;
    u64 t0 = cz_time_us();
    int bad = 0;
    for (int i = 0; i < 240; i++) {
        if (i == 40)                         /* warm-up done: the graveyard of exited TCBs is full */
            cz_heap_stats(&h0);
        int c0 = pr_closed, a0 = pr_atexit, r0 = pr_ready;
        cz_pid_t pid = cz_proc_spawn(&spec);
        if (pid <= 0) {
            bad++;
            break;
        }
        WAIT_UNTIL(pr_ready != r0, 1000);   /* let it set itself up */
        cz_proc_info_t pi;
        BAD(cz_proc_info(pid, &pi) != 0);
        BAD(pi.threads != 2);
        BAD(pi.handles != 2);
        BAD(pi.mem_used != 6000);
        BAD(pi.state != CZ_PROC_RUNNING);
        int st = -1;
        CHECK(cz_proc_kill(pid, i & 1 ? CZ_SIGKILL : CZ_SIGTERM) == 0);
        BAD(cz_proc_wait(pid, &st, 2000) != 0 || st != 7);
        BAD(pr_closed != c0 + 2 || pr_atexit != a0 + 1);
        BAD(cz_proc_info(pid, &pi) != -CZ_ENOENT);
    }
    cz_heap_stats(&h1);
    CHECK(bad == 0);
    long delta = (long)h1.used - (long)h0.used;
    CHECK(delta < 4096);
    LOG("proc: 240 spawn/kill/wait in %llu us, heap delta over the last 200: %ld bytes",
        (unsigned long long)(cz_time_us() - t0), delta);

    int st = -1;
    spec.main = pr_limit_main;
    spec.mem_limit = 4096;
    cz_pid_t pid = cz_proc_spawn(&spec);
    CHECK(pid > 0 && cz_proc_wait(pid, &st, 2000) == 0 && st == 0);
    spec.mem_limit = 0;
    spec.main = pr_exit_main;
    pid = cz_proc_spawn(&spec);
    CHECK(pid > 0 && cz_proc_wait(pid, &st, 2000) == 0 && st == 3);

    spec.main = pr_prio_main;
    pid = cz_proc_spawn(&spec);
    CHECK(pid > 0 && cz_proc_wait(pid, &st, 2000) == 0 && st == CZ_PRIO_LOW);

    /* zombies are capped; AUTOREAP leaves none */
    spec.main = pr_quick;
    for (int i = 0; i < CZ_PROC_ZOMBIES + 6; i++) {
        spec.arg = (void *)(uintptr_t)i;
        CHECK(cz_proc_spawn(&spec) > 0);
    }
    spec.flags = CZ_PROC_F_AUTOREAP;
    pid = cz_proc_spawn(&spec);
    WAIT_UNTIL(pr_all_ended(pid), 1000);
    cz_proc_info_t list[CZ_PROC_MAX];
    int n = cz_proc_list(list, CZ_PROC_MAX), zombies = 0;
    for (int i = 0; i < n; i++) {
        zombies += list[i].state == CZ_PROC_ZOMBIE;
        CHECK(list[i].pid != pid);
    }
    CHECK(zombies == CZ_PROC_ZOMBIES);
    for (int i = 0; i < n; i++)
        cz_proc_wait(list[i].pid, &st, 0);
    CHECK(cz_proc_list(list, CZ_PROC_MAX) == 0);
}

/* ---- ports --------------------------------------------------------------------------- */
#include <cz/port.h>

/* "add": answers a + b; "late" keeps the call and never answers */
static int po_service(void *arg)
{
    cz_port_t *p = cz_port_create("st", 2, 8, NULL);
    if (!p)
        return 1;
    for (;;) {
        cz_msg_t m;
        u32 v[2];
        int r = cz_port_recv(p, &m, v, sizeof v, -1);
        if (r == -CZ_ECANCELED)
            return 0;                        /* the port is closed by the cleanup */
        if (r != 8)
            return 2;
        u32 sum = v[0] + v[1];
        cz_port_publish(p, &sum, sizeof sum);
        if (!sum || !m.id)
            continue;                        /* leaves the caller waiting */
        if (cz_port_reply(p, &m, &sum, sizeof sum) != 0)
            return 3;
        if (cz_port_reply(p, &m, &sum, sizeof sum) != -CZ_ENOENT)
            return 4;                        /* answered twice */
    }
}

static volatile int po_result, po_seen;
static void po_caller(void *arg)
{
    u32 v[2] = { 0, 0 }, res;                /* sum 0: never answered */
    po_result = cz_port_call("st", v, 8, &res, 4, -1);
}
static int po_caller_main(void *arg) { po_caller(arg); return 0; }
static void po_watcher(void *arg)
{
    u32 seq = 0, v;
    int r;
    while ((r = cz_port_watch("st", &seq, &v, 4, -1)) == 4)
        po_seen = (int)v;
    po_result = r;
}

/* The test's port among those of the kernel's services: 1, or 0 if there is none. */
static int po_info(cz_port_info_t *out)
{
    static cz_port_info_t all[16];
    int n = CZ_MIN(cz_port_list(all, CZ_ARRAY_SIZE(all)), (int)CZ_ARRAY_SIZE(all));
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].name, "st")) {
            *out = all[i];
            return 1;
        }
    return 0;
}

static void test_port(void)
{
    cz_heap_stats_t h0 = { 0 }, h1;
    cz_proc_spec_t spec = { .name = "st-service", .main = po_service, .prio = CZ_PRIO_LOW, .stack_size = 8192 };
    cz_proc_spec_t cl = { .name = "st-caller", .main = po_caller_main, .prio = CZ_PRIO_LOW, .stack_size = 8192 };
    u32 v[2] = { 40, 2 }, res = 0, seq = 0;
    CHECK(cz_port_call("st", v, 8, &res, 4, 0) == -CZ_ENOENT);
    CHECK(cz_port_wait("st", 5) == -CZ_ETIMEDOUT);
    int bad = 0;
    for (int i = 0; i < 60; i++) {
        if (i == 20)
            cz_heap_stats(&h0);
        int st = -1, e = 0;
        cz_pid_t pid = cz_proc_spawn(&spec);
        BAD(cz_port_wait("st", 1000) != 0);
        BAD(cz_port_create("st", 1, 1, &e) != NULL || e != -CZ_EEXIST);
        BAD(cz_port_watch("st", &seq, &res, 4, 0) != -CZ_ETIMEDOUT);       /* nothing published yet */
        BAD(cz_port_call("st", v, 8, &res, 4, 1000) != 4 || res != 42);
        BAD(cz_port_watch("st", &seq, &res, 4, 0) != 4 || res != 42);
        BAD(cz_port_call("st", v, 9, &res, 4, 0) != -CZ_EINVAL);
        BAD(cz_port_call("st", v, 8, &res, 3, 1000) != -CZ_ENOSPC);
        /* the queue: LOW service, so it does not run in between */
        BAD(cz_port_send("st", v, 8) != 0 || cz_port_send("st", v, 8) != 0);
        BAD(cz_port_send("st", v, 8) != -CZ_EAGAIN);
        cz_port_info_t pi;
        WAIT_UNTIL(po_info(&pi) == 1 && !pi.queued && !pi.pending, 1000);   /* both read */
        /* give up while queued, and while the service has the call */
        u32 zero[2] = { 0, 0 };
        BAD(cz_port_call("st", zero, 8, &res, 4, 0) != -CZ_ETIMEDOUT);
        BAD(cz_port_call("st", zero, 8, &res, 4, 2) != -CZ_ETIMEDOUT);
        BAD(po_info(&pi) != 1 || pi.queued || pi.pending || pi.pid != pid);
        /* a caller that is killed */
        cz_pid_t c = cz_proc_spawn(&cl);
        WAIT_UNTIL(po_info(&pi) == 1 && pi.pending == 1, 1000);
        BAD(po_info(&pi) != 1 || pi.pending != 1);
        cz_proc_kill(c, CZ_SIGTERM);
        BAD(cz_proc_wait(c, &st, 1000) != 0 || po_result != -CZ_ECANCELED);
        BAD(po_info(&pi) != 1 || pi.pending);
        /* a service that is killed under a caller and a watcher */
        cz_thread_t *a = cz_thread_create("po-call", po_caller, NULL, 8192, CZ_PRIO_NORMAL);
        WAIT_UNTIL(po_info(&pi) == 1 && pi.pending == 1, 1000);
        BAD(pi.pending != 1);
        po_seen = 0;
        cz_thread_t *w = cz_thread_create("po-watch", po_watcher, NULL, 8192, CZ_PRIO_NORMAL);
        BAD(cz_port_call("st", v, 8, &res, 4, 1000) != 4);
        WAIT_UNTIL(po_seen == 42, 1000);
        BAD(po_seen != 42);
        po_result = 0;
        cz_proc_kill(pid, CZ_SIGKILL);
        BAD(cz_proc_wait(pid, &st, 1000) != 0 || st != 0);
        cz_thread_join(a);
        BAD(po_result != -CZ_ECLOSED);
        cz_thread_join(w);
        BAD(po_result != -CZ_ECLOSED);
        BAD(po_info(&pi) != 0);
    }
    cz_heap_stats(&h1);
    CHECK(bad == 0);
    long delta = (long)h1.used - (long)h0.used;
    CHECK(delta < 4096);
    /* a port of the kernel, and one that is not the caller's */
    cz_port_t *p = cz_port_create("st2", 1, 0, NULL);
    CHECK(p && cz_port_send("st2", NULL, 0) == 0);
    cz_msg_t m;
    CHECK(cz_port_recv(p, &m, NULL, 0, 0) == 0 && m.id == 0 && m.from == 0);
    CHECK(cz_port_recv(p, &m, NULL, 0, 2) == -CZ_ETIMEDOUT);
    CHECK(cz_port_close(p) == 0 && cz_port_send("st2", NULL, 0) == -CZ_ENOENT);
    LOG("port: 60 services started, used and killed, %d errors, heap delta %ld bytes", bad, delta);
}

/* ---- semaphore timeouts / wait_event ---------------------------------------------- */
static cz_sem_t tsem;
static void post_later(cz_timer_t *t, void *arg) { cz_sem_post((cz_sem_t *)arg); }
static volatile int ev_flag;
static cz_waitq_t ev_wq;
static void set_flag(cz_timer_t *t, void *arg) { ev_flag = 1; cz_waitq_wake_all(&ev_wq); }

static void test_sem(void)
{
    cz_sem_init(&tsem, 0);
    u64 t0 = cz_time_us();
    CHECK(cz_sem_wait(&tsem, 0) == -CZ_ETIMEDOUT);
    CHECK(cz_time_us() - t0 < 1000);
    t0 = cz_time_us();
    CHECK(cz_sem_wait(&tsem, 20) == -CZ_ETIMEDOUT);
    u64 dt = cz_time_us() - t0;
    CHECK(dt >= 20000 && dt < 20000 + SLACK_US);
    LOG("sem 20 ms timeout -> %llu us", (unsigned long long)dt);
    cz_timer_t tm = {0};
    cz_timer_start(&tm, 10, 0, post_later, &tsem);
    t0 = cz_time_us();
    CHECK(cz_sem_wait(&tsem, 200) == 0);
    dt = cz_time_us() - t0;
    CHECK(dt >= 10000 && dt < 10000 + SLACK_US);
    for (int i = 0; i < 3; i++)
        cz_sem_post(&tsem);
    for (int i = 0; i < 3; i++)
        CHECK(cz_sem_wait(&tsem, 0) == 0);
    CHECK(cz_sem_wait(&tsem, 0) == -CZ_ETIMEDOUT);

    cz_waitq_t zwq;
    memset(&zwq, 0, sizeof(zwq));            /* zero-initialised waitq */
    CHECK(cz_waitq_wait(&zwq, 1) == -CZ_ETIMEDOUT);

    ev_flag = 0;
    cz_waitq_init(&ev_wq);
    cz_timer_start(&tm, 15, 0, set_flag, NULL);
    t0 = cz_time_us();
    CHECK(cz_wait_event(&ev_wq, ev_flag != 0, 500) == 0);
    dt = cz_time_us() - t0;
    CHECK(dt >= 15000 && dt < 15000 + SLACK_US);
    t0 = cz_time_us();
    CHECK(cz_wait_event(&ev_wq, ev_flag == 2, 10) == -CZ_ETIMEDOUT);
    CHECK(cz_time_us() - t0 >= 10000);
    CHECK(cz_wait_event(&ev_wq, ev_flag == 1, 0) == 0);
    CHECK(cz_wait_event(&ev_wq, ev_flag == 2, 0) == -CZ_ETIMEDOUT);
}

/* ---- many software timers --------------------------------------------------------- */
#define NTIMERS 64
static struct { cz_timer_t t; u64 due, fired_at; int fired; } tms[NTIMERS];
static void many_cb(cz_timer_t *t, void *arg)
{
    int i = (int)(uintptr_t)arg;
    tms[i].fired++;
    tms[i].fired_at = cz_time_us();
}

static void test_timers(void)
{
    memset(tms, 0, sizeof(tms));
    u64 t0 = cz_time_us();
    for (int i = 0; i < NTIMERS; i++) {
        u32 d = 1 + (u32)((i * 37) % 60);
        tms[i].due = t0 + d * 1000;
        cz_timer_start(&tms[i].t, d, 0, many_cb, (void *)(uintptr_t)i);
    }
    for (int i = 0; i < NTIMERS; i += 4)             /* cancel a quarter */
        cz_timer_stop(&tms[i].t);
    tms[1].due = cz_time_us() + 70000;   /* read before the start: a stall in between is not "early" */
    cz_timer_start(&tms[1].t, 70, 0, many_cb, (void *)(uintptr_t)1);   /* re-arm while active */
    cz_sleep_ms(90);
    int ok = 0;
    u64 worst = 0;
    for (int i = 0; i < NTIMERS; i++) {
        if (i % 4 == 0) {
            CHECK(tms[i].fired == 0);
            continue;
        }
        CHECK(tms[i].fired == 1);
        CHECK(tms[i].fired_at >= tms[i].due);
        u64 late = tms[i].fired_at - tms[i].due;
        if (late > worst)
            worst = late;
        ok += tms[i].fired == 1;
    }
    CHECK(worst < SLACK_US);
    LOG("timers: %d/%d fired once, worst lateness %llu us", ok, NTIMERS * 3 / 4, (unsigned long long)worst);
}

/* ---- IRQ -> thread wakeup (BCM2835 system timer channel 3) -------------------------- */
#define ST_BASE (CZ_PERIPH_BASE + 0x3000)
#define ST_CS   (ST_BASE + 0x00)
#define ST_CLO  (ST_BASE + 0x04)
#define ST_C3   (ST_BASE + 0x18)
static cz_sem_t irq_sem;
static volatile u64 irq_at;
static void st3_irq(int irq, void *arg)
{
    mmio_write32(ST_CS, 1u << 3);
    irq_at = cz_time_us();
    cz_sem_post(&irq_sem);
}

static void test_irq_wake(void)
{
    cz_sem_init(&irq_sem, 0);
    mmio_write32(ST_CS, 1u << 3);
    cz_irq_register(CZ_IRQ_SYSTIMER3, st3_irq, NULL);
    u32 c0 = cz_irq_count(CZ_IRQ_SYSTIMER3);
    int got = 0;
    u64 worst = 0, sum = 0;
    for (int i = 0; i < 200; i++) {
        u32 delay = 200 + (rnd() % 800);
        mmio_write32(ST_C3, mmio_read32(ST_CLO) + delay);
        if (cz_sem_wait(&irq_sem, 100) == 0) {
            got++;
            u64 lat = cz_time_us() - irq_at;
            sum += lat;
            if (lat > worst)
                worst = lat;
        }
        if (i % 2)
            cz_yield();
    }
    cz_irq_unregister(CZ_IRQ_SYSTIMER3);
    CHECK(got == 200);
    CHECK(cz_irq_count(CZ_IRQ_SYSTIMER3) - c0 == 200);
    LOG("irq wake: %d/200 system timer IRQs woke the waiter, latency avg %llu us, worst %llu us",
        got, (unsigned long long)(got ? sum / got : 0), (unsigned long long)worst);
}

/* ---- heap stress + benchmark ------------------------------------------------------- */
#define SLOTS 512
static struct { u8 *p; size_t n; u8 tag; } slot[SLOTS];

static size_t rnd_size(void)
{
    u32 r = rnd() % 100;
    if (r < 70) return 1 + rnd() % 256;
    if (r < 95) return 256 + rnd() % 8192;
    return 8192 + rnd() % (256 * 1024);
}

static bool verify(int i)
{
    for (size_t k = 0; k < slot[i].n; k += 1 + k / 8)
        if (slot[i].p[k] != slot[i].tag)
            return false;
    return slot[i].p[slot[i].n - 1] == slot[i].tag;
}

static void test_heap(void)
{
    cz_heap_stats_t h0, h1;
    CHECK(cz_heap_check() == 0);
    cz_heap_stats(&h0);
    memset(slot, 0, sizeof(slot));
    int bad = 0, nmalloc = 0, nfree = 0, nrealloc = 0, nalign = 0;
    u64 t0 = cz_time_us();
    for (int op = 0; op < 30000; op++) {
        int i = (int)(rnd() % SLOTS);
        if (!slot[i].p) {
            size_t n = rnd_size();
            u32 kind = rnd() % 10;
            if (kind == 0) {
                size_t al = (size_t)64 << (rnd() % 7);   /* 64..4096 */
                slot[i].p = cz_memalign(al, n);
                if (slot[i].p && ((uintptr_t)slot[i].p & (al - 1)))
                    bad++;
                nalign++;
            } else {
                slot[i].p = cz_malloc(n);
                if (slot[i].p && ((uintptr_t)slot[i].p & 31))
                    bad++;
                nmalloc++;
            }
            if (!slot[i].p) { bad++; continue; }
            slot[i].n = n;
            slot[i].tag = (u8)(rnd() | 1);
            memset(slot[i].p, slot[i].tag, n);
        } else if (rnd() % 4 == 0) {
            if (!verify(i)) bad++;
            size_t n = rnd_size();
            u8 *q = cz_realloc(slot[i].p, n);
            if (!q) { bad++; continue; }
            size_t keep = CZ_MIN(n, slot[i].n);
            for (size_t k = 0; k < keep; k += 97)
                if (q[k] != slot[i].tag) { bad++; break; }
            slot[i].p = q;
            slot[i].n = n;
            memset(q, slot[i].tag, n);
            nrealloc++;
        } else {
            if (!verify(i)) bad++;
            cz_free(slot[i].p);
            slot[i].p = NULL;
            nfree++;
        }
        if (op % 10000 == 9999) {
            CHECK(cz_heap_check() == 0);
            cz_yield();
        }
    }
    for (int i = 0; i < SLOTS; i++) {
        if (slot[i].p) {
            if (!verify(i)) bad++;
            cz_free(slot[i].p);
            slot[i].p = NULL;
        }
    }
    u64 dt = cz_time_us() - t0;
    CHECK(bad == 0);
    CHECK(cz_heap_check() == 0);
    cz_heap_stats(&h1);
    CHECK(h1.used == h0.used);
    LOG("heap stress: %d malloc %d memalign %d realloc %d free, %d errors, %llu ms, peak %zu KiB",
        nmalloc, nalign, nrealloc, nfree, bad, (unsigned long long)(dt / 1000), h1.peak_used / 1024);

    /* at an address: twice the same, never over somebody else's, and all as before in the end */
    const size_t big = 8u << 20;
    u8 *hole = cz_malloc(big), *at = hole ? hole + 4096 : NULL;
    CHECK(hole && !cz_alloc_at((uintptr_t)at, 65536));
    cz_free(hole);
    void *mine = cz_alloc_at((uintptr_t)at, big / 2);
    CHECK(mine == at && cz_heap_check() == 0);
    CHECK(!cz_alloc_at((uintptr_t)at, big / 2) && !cz_alloc_at((uintptr_t)at - 4000, 8192));
    CHECK(!cz_alloc_at((uintptr_t)at + 8, 64) && !cz_alloc_at(0, 64) && !cz_alloc_at(CZ_HEAP_END - 4096, 8192));
    if (mine)
        memset(mine, 0x5a, big / 2);
    void *next = cz_alloc_at((uintptr_t)at + big / 2 + 32, 4096);        /* right behind it, with the header between */
    CHECK(next && cz_heap_check() == 0);
    cz_free(mine);
    CHECK((mine = cz_alloc_at((uintptr_t)at, big / 2)) == at);
    cz_free(next);
    cz_free(mine);
    cz_heap_stats(&h1);
    CHECK(cz_heap_check() == 0 && h1.used == h0.used);

    /* edge cases */
    void *z = cz_malloc(0);
    CHECK(z != NULL);
    cz_free(z);
    cz_free(NULL);
    CHECK(cz_malloc((size_t)1 << 40) == NULL);
    CHECK(cz_calloc((size_t)1 << 40, (size_t)1 << 40) == NULL);
    u8 *c = cz_calloc(100, 10);
    bool zero = c != NULL;
    for (int i = 0; c && i < 1000; i++)
        zero &= c[i] == 0;
    CHECK(zero);
    CHECK(cz_malloc_usable_size(c) >= 1000);
    cz_free(c);
    void *dmas[16];
    for (int i = 0; i < 16; i++) {
        dmas[i] = cz_dma_alloc(100 + i * 300, (size_t)32 << (i % 4));
        CHECK(dmas[i] && ((uintptr_t)dmas[i] & ((32u << (i % 4)) - 1)) == 0);
        CHECK((uintptr_t)dmas[i] >= CZ_DMA_BASE && (uintptr_t)dmas[i] < CZ_DMA_BASE + CZ_DMA_SIZE);
    }
    for (int i = 0; i < 16; i++)
        cz_dma_free(dmas[i]);
    CHECK(cz_heap_check() == 0);
}

/* The previous allocator (first fit on an unsorted free list with boundary
 * tags), kept here only as a benchmark baseline. */
typedef struct lblk { size_t size, prev_size; u32 used; u32 pad; struct lblk *next, *prev; } lblk_t;
static struct { u8 *start, *end; lblk_t head; } lh;
static void l_unlink(lblk_t *b) { b->prev->next = b->next; b->next->prev = b->prev; }
static void l_push(lblk_t *b) { b->next = lh.head.next; b->prev = &lh.head; lh.head.next->prev = b; lh.head.next = b; }
static void l_init(void *mem, size_t len)
{
    lh.start = mem;
    lh.end = (u8 *)mem + len;
    lh.head.next = lh.head.prev = &lh.head;
    lblk_t *b = mem;
    b->size = len;
    b->prev_size = 0;
    b->used = 0;
    l_push(b);
}
static void *l_alloc(size_t n)
{
    size_t need = CZ_ALIGN_UP(n + 32, (size_t)32);
    if (need < 64) need = 64;
    for (lblk_t *b = lh.head.next; b != &lh.head; b = b->next) {
        if (b->size < need)
            continue;
        l_unlink(b);
        if (b->size - need >= 64) {
            lblk_t *r = (lblk_t *)((u8 *)b + need);
            r->size = b->size - need;
            r->prev_size = need;
            r->used = 0;
            lblk_t *nn = (lblk_t *)((u8 *)r + r->size);
            if ((u8 *)nn < lh.end) nn->prev_size = r->size;
            b->size = need;
            l_push(r);
        }
        b->used = 1;
        return (u8 *)b + 32;
    }
    return NULL;
}
static void l_free(void *p)
{
    lblk_t *b = (lblk_t *)((u8 *)p - 32);
    b->used = 0;
    lblk_t *n = (lblk_t *)((u8 *)b + b->size);
    if ((u8 *)n < lh.end && !n->used) {
        l_unlink(n);
        b->size += n->size;
        lblk_t *nn = (lblk_t *)((u8 *)b + b->size);
        if ((u8 *)nn < lh.end) nn->prev_size = b->size;
    }
    if (b->prev_size) {
        lblk_t *pv = (lblk_t *)((u8 *)b - b->prev_size);
        if (!pv->used) {
            pv->size += b->size;
            lblk_t *nn = (lblk_t *)((u8 *)pv + pv->size);
            if ((u8 *)nn < lh.end) nn->prev_size = pv->size;
            return;
        }
    }
    l_push(b);
}

static void *bench_ptr[1024];
#define NFRAG 3000
static void *frag_ptr[NFRAG];
static u64 bench_worst_us;
static u64 bench(bool tlsf, u32 seed, bool fragment, int *fails_out)
{
    bench_worst_us = 0;
    memset(bench_ptr, 0, sizeof(bench_ptr));
    rng_state = seed;
    int nf = 0;
    if (fragment) {
        /* long-lived small objects with holes: thousands of small free
         * fragments that a first-fit search has to walk past */
        for (int i = 0; i < NFRAG; i++)
            frag_ptr[i] = tlsf ? cz_malloc(48 + (i % 3) * 32) : l_alloc(48 + (i % 3) * 32);
        for (int i = 0; i < NFRAG; i += 2) {
            if (tlsf) cz_free(frag_ptr[i]); else l_free(frag_ptr[i]);
            frag_ptr[i] = NULL;
        }
    }
    u64 t0 = cz_time_us();
    for (int op = 0; op < 40000; op++) {
        int i = (int)(rnd() % 1024);
        u64 o0 = cz_time_us();
        if (bench_ptr[i]) {
            if (tlsf) cz_free(bench_ptr[i]); else l_free(bench_ptr[i]);
            bench_ptr[i] = NULL;
        } else {
            size_t n = rnd() % 8 ? 16 + rnd() % 1024 : 1024 + rnd() % 32768;
            bench_ptr[i] = tlsf ? cz_malloc(n) : l_alloc(n);
            nf += !bench_ptr[i];
        }
        u64 od = cz_time_us() - o0;
        if (od > bench_worst_us)
            bench_worst_us = od;
    }
    u64 dt = cz_time_us() - t0;
    for (int i = 0; i < 1024; i++)
        if (bench_ptr[i]) {
            if (tlsf) cz_free(bench_ptr[i]); else l_free(bench_ptr[i]);
        }
    for (int i = 0; fragment && i < NFRAG; i++)
        if (frag_ptr[i]) {
            if (tlsf) cz_free(frag_ptr[i]); else l_free(frag_ptr[i]);
        }
    *fails_out = nf;
    return dt;
}

static u64 irqmask_cost_ns(void)
{
    u64 t0 = cz_time_us();
    for (int i = 0; i < 100000; i++) {
        cz_irqflags_t f = cz_irq_save();
        cz_irq_restore(f);
    }
    return (cz_time_us() - t0) * 1000 / 100000;
}

static void test_heap_bench(void)
{
    size_t arena = 32u << 20;
    void *mem = cz_memalign(64, arena);
    CHECK(mem != NULL);
    if (!mem)
        return;
    int f1 = 0, f2 = 0, f3 = 0, f4 = 0;
    l_init(mem, arena);
    u64 t_tlsf = bench(true, 0xC0FFEE, false, &f1);
    u64 w_tlsf = bench_worst_us;
    cz_yield();
    u64 t_ff = bench(false, 0xC0FFEE, false, &f2);
    u64 w_ff = bench_worst_us;
    cz_yield();
    l_init(mem, 6u << 20);     /* tight arena: little free remainder to bump from */
    u64 t_tlsf_fr = bench(true, 0xBEEF, true, &f3);
    u64 w_tlsf_fr = bench_worst_us;
    cz_yield();
    u64 t_ff_fr = bench(false, 0xBEEF, true, &f4);
    u64 w_ff_fr = bench_worst_us;
    cz_free(mem);
    CHECK(f1 == 0 && f2 == 0 && f3 == 0);
    if (f4)
        LOG("heap bench: old first-fit failed %d allocations in the tight arena", f4);
    CHECK(cz_heap_check() == 0);
    LOG("heap bench, 40000 random ops (avg ns/op incl. timing, worst us): TLSF %llu/%llu, old first-fit %llu/%llu",
        (unsigned long long)(t_tlsf * 1000 / 40000), (unsigned long long)w_tlsf,
        (unsigned long long)(t_ff * 1000 / 40000), (unsigned long long)w_ff);
    LOG("heap bench, tight 6 MiB arena + 1500 holes: TLSF %llu/%llu, old first-fit %llu/%llu (irq mask+restore %llu ns)",
        (unsigned long long)(t_tlsf_fr * 1000 / 40000), (unsigned long long)w_tlsf_fr,
        (unsigned long long)(t_ff_fr * 1000 / 40000), (unsigned long long)w_ff_fr,
        (unsigned long long)irqmask_cost_ns());
}

/* ---- statistics + idle ------------------------------------------------------------- */
static void pingpong(void *arg)
{
    for (int i = 0; i < 50; i++)
        cz_yield();
}

static void test_stats(void)
{
    cz_sched_stats_t a, b;
    cz_sched_stats(&a);
    cz_thread_t *t = cz_thread_create("pingpong", pingpong, NULL, 4096, CZ_PRIO_NORMAL);
    for (int i = 0; i < 50; i++)
        cz_yield();
    cz_thread_join(t);
    cz_sched_stats(&b);
    CHECK(b.ctx_switches - a.ctx_switches >= 50);
    CHECK(cz_irq_count(CZ_IRQ_LOCAL_CNTV) > 0);
    CHECK(b.irqs >= cz_irq_count(CZ_IRQ_LOCAL_CNTV));
    CHECK(b.load_permille <= 1000);
    CHECK(b.idle_us <= b.uptime_us);
    cz_stack_check();
    cz_mem_layout_t ml;
    cz_mem_layout(&ml);
    CHECK(ml.ram_size >= CZ_DMA_BASE + CZ_DMA_SIZE);
    CHECK(ml.heap_start < ml.heap_end && ml.heap_end <= ml.dma_start);
    LOG("layout: RAM %lx heap %lx-%lx heap2 %lx-%lx dma %lx-%lx pv %lx-%lx",
        (unsigned long)ml.ram_size, (unsigned long)ml.heap_start, (unsigned long)ml.heap_end,
        (unsigned long)ml.heap2_start, (unsigned long)ml.heap2_end, (unsigned long)ml.dma_start,
        (unsigned long)ml.dma_end, (unsigned long)ml.pv_start, (unsigned long)ml.pv_end);
}

/* Worker cores: every item runs exactly once, on several cores, also with a
 * second thread asking at the same time; float state is per core. */
#define SMP_N 512
static u8 smp_hits[SMP_N];
static u8 smp_seen[CZ_MAX_CORES];
static float smp_f[SMP_N];
static void smp_item(void *arg, int i, int core)
{
    float x = (float)i;
    for (int k = 0; k < 2000; k++)
        x = x * 0.5f + 1.0f;
    smp_f[i] = x + (float)i;
    __atomic_fetch_add(&smp_hits[i], 1, __ATOMIC_RELAXED);
    smp_seen[core] = 1;
}
/* The heap from all cores at once, and from core 0 besides; then one function on another core. */
static void smp_heap_item(void *arg, int i, int core)
{
    u8 *p[32] = { 0 };
    u32 x = (u32)i * 2654435761u + 1;
    for (int k = 0; k < 400; k++) {
        x = x * 1103515245u + 12345u;
        const int s = (x >> 16) % 32;
        const size_t n = (x >> 21) % 900 + 1;
        if (p[s]) {
            size_t old = p[s][0] | (size_t)p[s][1] << 8;
            for (size_t b = 2; b < old; b += 61)
                if (p[s][b] != (u8)(i + s))
                    __atomic_fetch_add((int *)arg, 1, __ATOMIC_RELAXED);
            cz_free(p[s]);
        }
        p[s] = x & 64 ? cz_malloc(n + 2) : cz_memalign(256, n + 2);
        if (!p[s])
            continue;
        memset(p[s], (u8)(i + s), n + 2);
        p[s][0] = (u8)(n + 2);
        p[s][1] = (u8)((n + 2) >> 8);
    }
    for (int s = 0; s < 32; s++)
        cz_free(p[s]);
}
static void smp_heap_rival(void *arg)
{
    for (int i = 100; i < 140; i++) {
        smp_heap_item(arg, i, 0);
        cz_yield();
    }
}
static void smp_offloaded(void *arg)
{
    *(int *)arg = cz_on_worker() ? 2 : 1;
    if (!cz_on_worker())
        cz_yield();
}
static void smp_heap_round(void)
{
    int bad = 0, away = 0;
    cz_heap_stats_t a, b;
    cz_heap_stats(&a);
    cz_thread_t *t = cz_thread_create("heap rival", smp_heap_rival, &bad, 0, CZ_PRIO_NORMAL);
    cz_parallel_for(64, smp_heap_item, &bad);
    cz_thread_join(t);
    cz_heap_stats(&b);
    CHECK(bad == 0 && cz_heap_check() == 0);
    CHECK(b.used <= a.used + 65536);        /* the log and other threads go on */
    for (int i = 0; i < 100; i++) {
        int core = 0;
        const bool sent = cz_offload(smp_offloaded, &core);
        CHECK(core && sent == (core > 1));
        away += sent;
    }
    LOG("smp: %d of 100 offloaded", away);
    CHECK(away > 0);
}

static void smp_rival_item(void *arg, int i, int core) { __atomic_fetch_add((int *)arg, 1, __ATOMIC_RELAXED); }
static void smp_rival(void *arg)
{
    for (int i = 0; i < 50; i++) {
        cz_parallel_for(20, smp_rival_item, arg);
        cz_sleep_us(200);
    }
}

static void test_smp(void)
{
    int rival = 0;
    cz_thread_t *t = cz_thread_create("rival", smp_rival, &rival, 0, CZ_PRIO_NORMAL);
    for (int round = 0; round < 20; round++) {
        memset(smp_hits, 0, sizeof(smp_hits));
        cz_parallel_for(SMP_N, smp_item, NULL);
        int bad = 0;
        for (int i = 0; i < SMP_N; i++)
            bad += smp_hits[i] != 1 || smp_f[i] != 2.0f + (float)i;
        CHECK(bad == 0);
    }
    cz_thread_join(t);
    CHECK(rival == 1000);
    smp_heap_round();
    cz_smp_stats_t a, b;
    cz_sleep_ms(50);                        /* a worker rung for a job that ended without it may wake up late */
    cz_smp_stats(&a);
    LOG("smp: %d cores online, items %u/%u/%u/%u, %u shared jobs, %u solo", a.online, a.items[0], a.items[1],
        a.items[2], a.items[3], a.jobs, a.solo);
    CHECK(a.online == CZ_MAX_CORES);
    CHECK(smp_seen[0] && smp_seen[1] && smp_seen[2] && smp_seen[3]);
    cz_smp_set_limit(1);                    /* no worker takes part */
    cz_parallel_for(SMP_N, smp_item, NULL);
    cz_sleep_ms(300);
    cz_smp_stats(&b);
    cz_smp_set_limit(CZ_MAX_CORES);
    CHECK(b.jobs == a.jobs);
    for (int c = 1; c < CZ_MAX_CORES; c++)
        CHECK(b.wakes[c] == a.wakes[c]);    /* asleep while there is nothing to do */
}

#ifdef CZ_POOL_RESIDENT
#include <cz/fiber.h>
#include "../arch/arch.h"
#include <cz/resident.h>
/* Cores lent to groups: no group has more than its share, what one holds another cannot have, and a share comes back. */
extern u32 cz__res_trace[], cz__res_ntrace;
extern void *cz_private_heap_init(void *, size_t), *cz_private_resize(void *, void *, size_t), *cz_private_release(void *);
extern bool cz_private_add(void *, void *, size_t);
extern size_t cz_private_used(void *);
static cz_group_t pair = { .quota = 2 }, one = { .quota = 1 };
static int group_park(void *arg) { return cz_res_park(arg, 0) ? 1 : 0; }
static int group_brief(void *arg) { __atomic_fetch_add((int *)arg, 1, __ATOMIC_RELAXED); return 0; }
static void group_end(cz_resident_t *r)
{
    cz_res_status_t s = { 0 };
    const int result = cz_res_join(r, &s);
    CHECK(s.state == CZ_RES_EXITED && s.result == result);
}
static void test_groups(void)
{
    static cz_resident_t r[4];
    CHECK(cz_group_room(&pair) == 2 && cz_group_room(&one) == 1);
    CHECK(cz_res_start_in(&pair, &r[0], group_park, &r[0]) == 0);
    CHECK(cz_res_start_in(&pair, &r[1], group_park, &r[1]) == 0);
    CHECK(cz_group_room(&pair) == 0 && cz_group_room(&one) == 1);
    CHECK(cz_res_start_in(&pair, &r[2], group_park, &r[2]) == -CZ_EBUSY);       /* there is a core, but not for them */
    CHECK(cz_res_start_in(&one, &r[2], group_park, &r[2]) == 0);
    CHECK(cz_group_room(&one) == 0 && cz_res_start(&r[3], group_park, &r[3]) == -CZ_EBUSY);
    for (cz_res_status_t s = { 0 }; s.state != CZ_RES_WAITING; )
        cz_res_wait(&r[1], &s, -1);
    cz_res_signal(&r[1], CZ_RES_WAKE);
    group_end(&r[1]);
    CHECK(cz_group_room(&pair) == 1);
    CHECK(cz_res_start_in(&pair, &r[3], group_park, &r[3]) == 0);
    for (int i = 0; i < 4; i++)
        if (i != 1) {
            cz_res_signal(&r[i], CZ_RES_CANCEL);
            group_end(&r[i]);
        }
    CHECK(pair.used == 0 && one.used == 0);
    int ran = 0, started = 0;
    for (int i = 0; i < 300; i++) {                     /* in any order, also with fewer cores */
        if (i == 200)
            cz_smp_set_limit(2);
        int k = i % 4;
        if (r[k].status.state != CZ_RES_EXITED)
            group_end(&r[k]);
        if (!cz_res_start_in(k == 3 ? NULL : k == 2 ? &one : &pair, &r[k], group_brief, &ran))
            started++;
        else
            r[k].status.state = CZ_RES_EXITED;
    }
    for (int k = 0; k < 4; k++)
        if (r[k].status.state != CZ_RES_EXITED)
            group_end(&r[k]);
    cz_smp_set_limit(CZ_MAX_CORES);
    CHECK(ran == started && started > 100 && pair.used == 0 && one.used == 0);
    /* task, group (1 pair, 2 one, 0 none), core, workers allowed */
    const u32 p = 1 + ((u32)(uintptr_t)&pair >> 2) % 1000003u;
    LOG("groups: group 1 2");
    LOG("groups: group 2 1");
    for (u32 i = 0, t = 0; i < cz__res_ntrace; i++) {
        const u32 v = cz__res_trace[i], g = (v & 0x7fffffff) >> 8;
        if (v >> 31)
            LOG("groups: start %u %u %u %u", t++, g == p ? 1 : g ? 2 : 0, (v >> 4) & 15, v & 15);
        else
            LOG("groups: exit %u", v);
        if (i % 16 == 0)
            cz_sleep_ms(1);
    }
}

/* Starts that wait for a core (the design: formal/side/Wait.lean). */
#include "smp_lend.h"
extern void cz__res_cancel_proc(cz_proc_t *), cz__res_drain_proc(cz_proc_t *);
static cz_group_t guests = { .quota = 3 }, works = { .quota = 2, .queue = true },
                  must = { .quota = 1, .queue = true, .urgent = true };
typedef enum { JOB_BRIEF, JOB_PARK, JOB_GUEST } job_kind_t;     /* GUEST: goes when its core is wanted */
typedef struct {
    cz_resident_t r;
    job_kind_t kind;
    u32 turn;                                                   /* it ran, as the how manieth */
    int rc;                                                     /* of the start */
} job_t;
static u32 job_turns;
static int job_run(void *arg)
{
    job_t *j = arg;
    __atomic_store_n(&j->turn, __atomic_add_fetch(&job_turns, 1, __ATOMIC_RELAXED), __ATOMIC_RELEASE);
    if (j->kind == JOB_PARK)
        return group_park(&j->r);
    while (j->kind == JOB_GUEST && cz_res_checkpoint(&j->r, false) && !cz_res_wanted(&j->r))
        for (int i = 0; i < 1000; i++)
            __asm__ volatile("nop");
    return 0;
}
static bool job_start(cz_group_t *g, job_t *j, job_kind_t kind, u32 grace)
{
    *j = (job_t){ .kind = kind };
    g->grace_ms = grace;
    j->rc = cz_res_start_in(g, &j->r, job_run, j);
    return j->rc == 0;
}
static bool job_ran(job_t *j) { return __atomic_load_n(&j->turn, __ATOMIC_ACQUIRE) != 0; }
static cz_res_state_t job_state(job_t *j)
{
    cz_res_status_t s = { 0 };
    cz_res_wait(&j->r, &s, 0);
    return s.state;
}
static void job_end(job_t *j)
{
    if (j->rc || !j->r.run)
        return;                                                 /* it was never started */
    cz_res_signal(&j->r, CZ_RES_CANCEL);
    group_end(&j->r);
}
static void hold_all(job_t h[3], job_kind_t kind)
{
    for (int i = 0; i < 3; i++) {
        CHECK(job_start(&guests, &h[i], kind, 0));
        WAIT_UNTIL(job_ran(&h[i]), 500);
    }
}

static void test_queue(void)
{
    static job_t h[3], a, b, c;
    /* a start waits, and the worker that comes free takes it although core 0 never lets go */
    hold_all(h, JOB_PARK);
    CHECK(job_start(&works, &a, JOB_BRIEF, 1000));
    CHECK(job_state(&a) == CZ_RES_QUEUED && !job_ran(&a));
    cz_res_signal(&h[1].r, CZ_RES_CANCEL);
    for (u64 end = cz_time_us() + 500000; !job_ran(&a) && cz_time_us() < end; )
        ;
    CHECK(job_ran(&a));
    job_end(&h[1]);
    job_end(&a);
    /* the earlier deadline first, whoever came first */
    CHECK(job_start(&guests, &h[1], JOB_PARK, 0));
    CHECK(job_start(&works, &a, JOB_BRIEF, 5000));
    CHECK(job_start(&works, &b, JOB_BRIEF, 1000));
    job_end(&h[1]);
    WAIT_UNTIL(job_ran(&a) && job_ran(&b), 500);
    CHECK(b.turn && a.turn > b.turn);
    job_end(&a);
    job_end(&b);
    /* and it is the deadline that counts, not how patient somebody is */
    CHECK(job_start(&guests, &h[1], JOB_PARK, 0));
    CHECK(job_start(&works, &a, JOB_BRIEF, 700));
    cz_sleep_ms(300);
    CHECK(job_start(&works, &b, JOB_BRIEF, 600));
    job_end(&h[1]);
    WAIT_UNTIL(job_ran(&a) && job_ran(&b), 500);
    CHECK(a.turn && b.turn > a.turn);
    job_end(&a);
    job_end(&b);
    /* cancelled while it waits: it ends and never runs */
    CHECK(job_start(&guests, &h[1], JOB_PARK, 0));
    CHECK(job_start(&works, &a, JOB_BRIEF, 0));
    CHECK(cz_res_signal(&a.r, CZ_RES_CANCEL) == 0);
    WAIT_UNTIL(job_state(&a) == CZ_RES_EXITED, 500);
    CHECK(job_state(&a) == CZ_RES_EXITED && a.r.status.result == -CZ_ECANCELED);
    /* so does everything of a program that ends */
    CHECK(job_start(&works, &b, JOB_BRIEF, 0));
    cz__res_cancel_proc(cz_proc_self());
    cz__res_drain_proc(cz_proc_self());
    WAIT_UNTIL(job_state(&b) == CZ_RES_EXITED, 500);
    CHECK(job_state(&b) == CZ_RES_EXITED && !job_ran(&a) && !job_ran(&b));
    CHECK(cz_group_room(&works) == 2 && cz_group_room(&guests) == 3);
    /* a guest leaves when the deadline has passed, one of them, and not before */
    hold_all(h, JOB_GUEST);
    CHECK(job_start(&must, &a, JOB_PARK, 300));
    CHECK(!cz_res_wanted(NULL) && !job_ran(&a));
    WAIT_UNTIL(job_ran(&a), 2000);
    CHECK(job_ran(&a));
    CHECK((job_state(&h[0]) == CZ_RES_EXITED) + (job_state(&h[1]) == CZ_RES_EXITED) + (job_state(&h[2]) == CZ_RES_EXITED) == 1);
    /* nobody has to leave for one that its own group keeps waiting */
    CHECK(job_start(&must, &b, JOB_BRIEF, 0));
    cz_sleep_ms(50);
    CHECK(job_state(&b) == CZ_RES_QUEUED && !cz_res_wanted(NULL));
    job_end(&a);
    WAIT_UNTIL(job_ran(&b), 500);
    CHECK(job_ran(&b));
    job_end(&b);
    for (int i = 0; i < 3; i++)
        job_end(&h[i]);
    /* no worker allowed: what is urgent has one when its deadline has passed, the others when there is one again */
    cz_smp_set_limit(1);
    CHECK(job_start(&works, &a, JOB_BRIEF, 0));
    CHECK(job_start(&must, &b, JOB_BRIEF, 200));
    CHECK(!job_start(&guests, &c, JOB_BRIEF, 0));
    CHECK(!job_ran(&b));
    WAIT_UNTIL(job_ran(&b), 2000);
    CHECK(job_ran(&b));
    CHECK(job_state(&a) == CZ_RES_QUEUED && !job_ran(&a));
    cz_smp_set_limit(CZ_MAX_CORES);
    WAIT_UNTIL(job_ran(&a), 500);
    CHECK(job_ran(&a));
    job_end(&a);
    job_end(&b);
    /* in any order, for the model */
    static job_t j[8];
    int refused = 0;
    u32 seed = 1;
    for (int i = 0; i < 400; i++) {
        seed = seed * 1103515245u + 12345u;
        const u32 x = seed >> 16;
        job_t *q = &j[x % 8];
        cz_group_t *g = x % 8 < 3 ? &guests : x % 8 < 6 ? &works : &must;
        if (i % 25 == 24)
            cz_smp_set_limit(1 + (int)(x >> 3) % CZ_MAX_CORES);
        else if (q->r.run && !q->rc && job_state(q) != CZ_RES_EXITED)
            job_end(q);
        else if (!job_start(g, q, g == &guests ? JOB_GUEST : x & 64 ? JOB_PARK : JOB_BRIEF, (x >> 7) % 6))
            refused += g != &guests;
        if (x & 256)
            cz_sleep_ms(1 + (int)(x >> 9) % 3);
    }
    cz_smp_set_limit(CZ_MAX_CORES);
    for (int i = 0; i < 8; i++)
        job_end(&j[i]);
    CHECK(refused == 0 && guests.used == 0 && works.used == 0 && must.used == 0);
    for (u32 i = 0; i < cz__res_nsteps; i++) {
        const cz_res_step_t *s = &cz__res_steps[i];
        const unsigned long long t = s->t;
        if (s->what == 's')
            LOG("queue: submit %u %u %u %llu", s->task, s->a, s->b, t);
        else if (s->what == 'b')
            LOG("queue: start %u %u %llu", s->task, s->a, t);
        else if (s->what == 'w')
            LOG("queue: want %u %llu", s->task, t);
        else if (s->what == 'c')
            LOG("queue: cancel %u %llu", s->task, t);
        else
            LOG("queue: %s %u %llu", s->what == 'e' ? "exit" : "limit", s->a, t);
        if (i % 16 == 0)
            cz_sleep_ms(1);
    }
}

/* A fiber that walks from core to core: its registers, its stack and its floats come along. */
typedef struct { cz_fiber_t f; int cores, at; double x; bool good; } walk_t;
static void walk_down(walk_t *w, int depth, double x)
{
    volatile u32 mark = 0x1234u + (u32)depth;
    register double y = x * 1.5;
    if (depth) {
        walk_down(w, depth - 1, x + 1);
    } else {
        for (int i = 0; i < 400; i++) {
            w->at = (int)(cz_read_mpidr() & 3);
            w->cores |= 1 << w->at;
            cz_fiber_pause(&w->f);
            y += 0.25;
        }
    }
    w->good &= mark == 0x1234u + (u32)depth && y == x * 1.5 + (depth ? 0 : 100);
}
static void walk(void *arg)
{
    walk_t *w = arg;
    walk_down(w, 20, 1);
}
static int walk_on(void *arg)
{
    cz_fiber_run(arg);
    return 0;
}
/* Mixes all registers and the flags for n rounds: whoever loses a bit of them on the way gets another number. */
u64 mix(u64 n);
extern const u8 mix_end[];
__asm__(".text\n.align 4\nmix:\n"
        "stp x29, x30, [sp, #-160]!\nstp x19, x20, [sp, #16]\nstp x21, x22, [sp, #32]\nstp x23, x24, [sp, #48]\n"
        "stp x25, x26, [sp, #64]\nstp x27, x28, [sp, #80]\nstp d8, d9, [sp, #96]\nstp d10, d11, [sp, #112]\n"
        "stp d12, d13, [sp, #128]\nstp d14, d15, [sp, #144]\n"
        "mov x29, x0\nmov x0, #12345\ndup v31.2d, x0\n"
        ".irp r,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,30\nadd x\\r, x0, #\\r\n.endr\n"
        ".irp r,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30\ndup v\\r\\().2d, x\\r\n.endr\n"
        "cmp x0, #0\n1:\n"
        ".irp r,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,30\n"
        "adcs x\\r, x\\r, x0\nadcs x0, x0, x\\r\n.endr\n"
        ".irp r,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30\n"
        "add v\\r\\().2d, v\\r\\().2d, v31.2d\neor v31.16b, v31.16b, v\\r\\().16b\n.endr\n"
        "sub x29, x29, #1\ncbnz x29, 1b\n"
        "umov x1, v31.d[0]\numov x2, v31.d[1]\neor x0, x0, x1\neor x0, x0, x2, ror #17\n"
        "ldp x19, x20, [sp, #16]\nldp x21, x22, [sp, #32]\nldp x23, x24, [sp, #48]\nldp x25, x26, [sp, #64]\n"
        "ldp x27, x28, [sp, #80]\nldp d8, d9, [sp, #96]\nldp d10, d11, [sp, #112]\nldp d12, d13, [sp, #128]\n"
        "ldp d14, d15, [sp, #144]\nldp x29, x30, [sp], #160\nret\nmix_end:\n");
static void beat(void *arg)
{
    volatile u32 *n = arg;
    while (*n != ~0u) {
        cz_sleep_ms(5);
        if (*n != ~0u)
            (*n)++;
    }
}
static struct { cz_fiber_t f; u64 rounds, sum; int bends, cores, lost; volatile bool stop; } deaf;
static void deaf_run(void *arg) { (void)arg; deaf.sum = mix(deaf.rounds); }
static bool deaf_wanted(cz_fiber_t *f) { return cz_read_mpidr() & 3 ? deaf.stop : cz_should_yield(); }
static void deaf_bend(cz_fiber_t *f)
{
    deaf.lost += f != &deaf.f;
    deaf.bends++;
    deaf.cores |= 1 << (cz_read_mpidr() & 3);
    if (cz_read_mpidr() & 3)
        cz_fiber_pause(&deaf.f);
    else
        cz_yield();
}

/* 0.3 s, most of it where it may not be stopped. */
static void deaf_mostly(void *arg)
{
    (void)arg;
    u32 n = 0;
    for (const u64 end = cz_time_us() + 300000; cz_time_us() < end; n++) {
        cz_delay_us(100 + n * 37 % 100);        /* not in step with the timer */
        const u64 on = cz_time_us() + 50;
        while (cz_time_us() < on)
            deaf.sum += mix(50);
    }
}

/* A fiber that never asks leaves a worker soon when it should, lets the other threads of core 0 run, and computes the same. */
static void test_fiber_watch(void)
{
    static cz_resident_t r;
    void *stack = cz_memalign(16, 32768);
    u64 t = ~0ull, once = 0;
    for (int i = 0; i < 8; i++) {           /* the fastest: a busy computer under QEMU must not make the work too short */
        const u64 from = cz_time_us();
        once = mix(20000);
        t = CZ_MIN(t, cz_time_us() - from);
    }
    CHECK(once == mix(20000) && once != mix(19999));
    deaf.rounds = 20000 * (400000 / CZ_MAX(t, 1) + 1);          /* 0.4 s */
    const u64 want = mix(deaf.rounds);
    cz_fiber_init(&deaf.f, stack, 32768, deaf_run, NULL);
    CHECK(cz_fiber_watch(&deaf.f, (const void *)mix, mix_end, deaf_wanted, deaf_bend));
    int visits = 0, passes = 0;
    u64 longest = 0;
    volatile u32 beats = 0;
    for (; !deaf.f.done && passes < 200; passes++) {
        deaf.stop = false;
        if (passes < 12 && !cz_res_start(&r, walk_on, &deaf.f)) {
            cz_sleep_ms(3 + passes);
            t = cz_time_us();
            deaf.stop = true;
            group_end(&r);
            longest = CZ_MAX(longest, cz_time_us() - t);
            visits++;
        } else {                         /* at home, beside a thread that wants to run every 5 ms */
            cz_thread_t *th = cz_thread_create("beat", beat, (void *)&beats, 4096, CZ_PRIO_HIGH);
            t = cz_time_us();
            cz_fiber_run(&deaf.f);
            CHECK(beats >= (cz_time_us() - t) / 10000);       /* how much was left depends on the computer */
            beats = ~0u;
            cz_thread_join(th);
        }
    }
    beats = 0;
    const bool done = deaf.f.done;
    cz_fiber_unwatch(&deaf.f);
    cz_thread_t *th = cz_thread_create("beat", beat, (void *)&beats, 4096, CZ_PRIO_HIGH);
    cz_sleep_ms(1);
    const u64 sum = deaf.sum;
    cz_fiber_init(&deaf.f, stack, 32768, deaf_mostly, NULL);
    static cz_fiber_t other[CZ_FIBERS_WATCHED];         /* as many as may be, and this is the last of them */
    for (int i = 0; i < CZ_FIBERS_WATCHED; i++) {
        other[i] = (cz_fiber_t){ .stack = (u8 *)other, .size = 1 };
        CHECK(cz_fiber_watch(i < CZ_FIBERS_WATCHED - 1 ? &other[i] : &deaf.f, (const void *)mix, mix_end, deaf_wanted, deaf_bend));
    }
    CHECK(!cz_fiber_watch(&other[CZ_FIBERS_WATCHED - 1], (const void *)mix, mix_end, deaf_wanted, deaf_bend));
    cz_fiber_run(&deaf.f);
    const u32 heard = beats;
    beats = ~0u;
    cz_thread_join(th);
    deaf.sum = sum;
    LOG("deaf fiber: %u beats of 60 while it can be stopped a quarter of the time", heard);
    CHECK(heard >= 10);              /* 26 and more in QEMU; 0 without the second try */
    for (int i = 0; i < CZ_FIBERS_WATCHED - 1; i++)
        cz_fiber_unwatch(&other[i]);
    cz_fiber_unwatch(&deaf.f);
    LOG("deaf fiber: %d visits, %d bends on cores %x, left after %llu us at most", visits, deaf.bends, deaf.cores, (unsigned long long)longest);
    CHECK(done && !deaf.lost && deaf.sum == want && visits == 12 && deaf.bends > 20 && (deaf.cores & 1) && deaf.cores != 1);
    CHECK(longest < 100000);
    cz_free(stack);
}

/* A thread whose computation travels: calls are done on core 0 in their order, work goes to other cores, and what is short stays. */
#include <cz/away.h>
static struct { cz_away_t a; int calls, wrong, elsewhere; u64 sum; } trip;
static void trip_call(void *arg)
{
    trip.wrong += cz_on_worker() || *(int *)arg != trip.calls;
    if (++trip.calls % 8 == 0)
        cz_sleep_ms(1);
}
static int trip_run(void *arg)
{
    const int us = *(int *)arg;
    for (int i = 0; i < 200; i++) {
        const u64 end = cz_time_us() + (u64)us;
        while (cz_time_us() < end) {
            trip.sum += mix(50);
            cz_away_look(&trip.a);
        }
        trip.elsewhere += cz_on_worker();
        int n = i;
        cz_away_call(&trip.a, trip_call, &n);
        trip.wrong += trip.calls != i + 1;
    }
    return 7;
}
static void test_away(void)
{
    static cz_group_t two = { .quota = 2 };
    u8 *stack = cz_malloc(32768);
    CHECK(stack);
    for (int round = 0; stack && round < 3; round++) {          /* short; long; long, but it may not leave */
        int us = round ? 2000 : 10;
        memset(&trip, 0, sizeof trip);
        trip.a = (cz_away_t){ .group = &two, .from = (const void *)mix, .to = mix_end, .here = round == 2 };
        CHECK(cz_away_run(&trip.a, stack, 32768, trip_run, &us) == 7);
        LOG("away: %d us each: %d of 200 on a worker, %u trips, %u times at home", us, trip.elsewhere, (unsigned)trip.a.trips, (unsigned)trip.a.home);
        CHECK(trip.calls == 200 && trip.wrong == 0 && two.used == 0);
        CHECK(round == 1 ? trip.elsewhere > 100 : round == 2 ? !trip.elsewhere : trip.elsewhere < 100);
    }
    cz_free(stack);
}

static void test_fiber(void)
{
    static walk_t w = { .good = true };
    static cz_resident_t r, park;
    void *stack = cz_memalign(16, 16384);
    cz_fiber_init(&w.f, stack, 16384, walk, &w);
    int steps = 0;
    for (; !w.f.done && steps < 1000; steps++) {
        const bool other = steps % 5 == 1 && !cz_res_start(&park, group_park, &park);       /* takes the first core */
        if (steps % 3 && !cz_res_start(&r, walk_on, &w.f))
            group_end(&r);
        else
            cz_fiber_run(&w.f);
        if (other) {
            cz_res_signal(&park, CZ_RES_CANCEL);
            group_end(&park);
        }
    }
    LOG("fiber: %d steps on cores %x", steps, w.cores);
    CHECK(w.f.done && w.good && steps == 401 && (w.cores & 1) && __builtin_popcount((u32)w.cores) >= 3);
    cz_free(stack);
}

/* A heap that grows by blocks and gives the empty ones back. */
static void test_private_heap(void)
{
    enum { N = 65536 };
    void *a = cz_malloc(N), *b = cz_malloc(N), *c = cz_malloc(N), *h = cz_private_heap_init(a, N), *p[3];
    CHECK((p[0] = cz_private_resize(h, NULL, 40000)) && !cz_private_resize(h, NULL, 40000));
    CHECK(cz_private_add(h, b, N) && cz_private_add(h, c, N));
    CHECK((p[1] = cz_private_resize(h, NULL, 40000)) && (p[2] = cz_private_resize(h, NULL, 40000)));
    CHECK(!cz_private_release(h));
    cz_private_resize(h, p[1], 0);
    void *back = cz_private_release(h);
    CHECK((back == b || back == c) && !cz_private_release(h));
    CHECK(!cz_private_resize(h, NULL, 40000));          /* really gone */
    cz_private_resize(h, p[2], 0);
    CHECK(cz_private_release(h) == (back == b ? c : b));
    cz_private_resize(h, p[0], 0);
    CHECK(cz_private_used(h) == 0 && !cz_private_release(h));       /* the first one stays */
    cz_free(a), cz_free(b), cz_free(c);
}
#endif

/* Battery: measure what happens while this thread sleeps 1 s.  With nothing
 * else scheduled the CPU must stay in WFI with a single timer wakeup (plus
 * the 10 ms PV poll in the emulator and whatever other modules schedule). */
static void test_idle(void)
{
    cz_sched_stats_t a, b;
    cz_sleep_ms(20);
    cz_sched_stats(&a);
    cz_sleep_ms(1000);
    cz_sched_stats(&b);
    u64 span = b.uptime_us - a.uptime_us;
    u64 idle = b.idle_us - a.idle_us;
    u32 permille = (u32)(idle * 1000 / span);
    LOG("idle test: %u.%u%% idle over %llu ms, %llu timer wakeups, %llu irqs, %llu ctx switches, load %u.%u%%",
        permille / 10, permille % 10, (unsigned long long)(span / 1000),
        (unsigned long long)(b.timer_irqs - a.timer_irqs), (unsigned long long)(b.irqs - a.irqs),
        (unsigned long long)(b.ctx_switches - a.ctx_switches), b.load_permille / 10, b.load_permille % 10);
    CHECK(permille >= 950);
    if (cz_platform() == CZ_PLATFORM_QEMU) {
        /* no PV poll: only our own wakeup (other modules may add a few) */
        LOG("idle test (no PV): %s", b.timer_irqs - a.timer_irqs <= 3 ? "tickless OK" : "periodic wakeups present");
    }
}

#ifdef CZ_SELFTEST_CONSOLE
static void console_echo(void *arg)
{
    char line[128];
    size_t n = 0;
    for (;;) {
        char buf[32];
        int r = cz_console_read(buf, sizeof(buf), -1);
        for (int i = 0; i < r; i++) {
            if (buf[i] == '\r' || buf[i] == '\n') {
                line[n] = 0;
                if (n)
                    LOG("console rx: '%s'", line);
                n = 0;
            } else if (n < sizeof(line) - 1) {
                line[n++] = buf[i];
            }
        }
    }
}

static void console_burst(void)
{
    /* 400 lines (22 KB > 16 KiB TX ring) from a thread: must arrive complete
     * and in order; the writer blocks while the TX interrupt drains. */
    extern u32 cz__console_tx_blocked_waits(void);
    char l[64];
    u32 irq0 = cz_irq_count(CZ_IRQ_UART0);
    u32 w0 = cz__console_tx_blocked_waits();
    u64 t0 = cz_time_us();
    for (int i = 0; i < 200; i++) {
        int n = snprintf(l, sizeof(l), "burst %03d 0123456789abcdefghijklmnopqrstuvwxyz\n", i);
        cz_console_write(l, (size_t)n);
    }
    /* then 200 lines (~20 KB with CRLF) in ONE call: fills the 16 KiB ring,
     * the writer must block until the TX interrupt makes room */
    static char big[200 * 100];
    size_t len = 0;
    for (int i = 200; i < 400; i++)
        len += (size_t)snprintf(big + len, sizeof(big) - len,
                                "burst %03d 0123456789abcdefghijklmnopqrstuvwxyz%048d\n", i, i);
    cz_console_write(big, len);
    cz_console_flush(2000);
    cz_sched_stats_t st;
    cz_sched_stats(&st);
    LOG("console burst done in %llu us (uart0 irqs %u, writer blocked %u times, tx dropped %u)",
        (unsigned long long)(cz_time_us() - t0), cz_irq_count(CZ_IRQ_UART0) - irq0,
        cz__console_tx_blocked_waits() - w0, st.console_tx_dropped);
}
#endif

#ifdef CZ_SELFTEST_CANARY
static int __attribute__((noinline)) eat_stack(int depth)
{
    volatile u8 buf[256];
    memset((void *)buf, depth, sizeof(buf));
    cz_yield();          /* the canary is checked whenever we are switched out */
    return buf[depth % 256] + (depth < 1000 ? eat_stack(depth + 1) : 0);
}
static void canary_thread(void *arg)
{
    LOG("canary: overflowing a 4 KiB stack...");
    eat_stack(0);
    LOG("canary: NOT DETECTED");
}
#endif

static void print_sched(void)
{
    char line[160];
    for (u32 i = 0; cz__sched_text(&i, line, sizeof(line)); )
        LOG("steps: %s", line);
}

static void selftest_thread(void *arg)
{
    test_basic();
    test_precision();
    test_threads();
    test_mutex();
    test_prio_inherit();
    test_proc();
    test_port();
    test_sem();
    test_timers();
    test_irq_wake();
    test_heap();
    test_heap_bench();
    test_stats();
    test_smp();
#ifdef CZ_POOL_RESIDENT
    test_private_heap();
    test_groups();
    test_queue();
    test_fiber();
    test_fiber_watch();
    test_away();
#endif
    test_idle();

    cz_thread_info_t ti[24];
    int n = cz_thread_list(ti, 24);
    for (int i = 0; i < n; i++)
        LOG("thread %-10s state=%d cpu=%lluus stack %zu/%zu", ti[i].name, ti[i].state,
            (unsigned long long)ti[i].cpu_us, ti[i].stack_used_max, ti[i].stack_size);
    print_sched();
    LOG("%s (%d failures)", fails ? "SELFTEST FAILED" : "SELFTEST PASSED", fails);

#ifdef CZ_SELFTEST_CONSOLE
    cz_thread_create("conecho", console_echo, NULL, 8192, CZ_PRIO_NORMAL);
    console_burst();
#endif
#ifdef CZ_SELFTEST_CANARY
    cz_thread_create("canary", canary_thread, NULL, 4096, CZ_PRIO_NORMAL);
#endif
#ifdef CZ_SELFTEST_PANIC
    cz_sleep_ms(100);
    cz_panic("selftest: deliberate panic to test the panic screen (%d failures)", fails);
#endif

    /* display + input smoke test (PV or real hardware) */
    static u16 fb[320 * 170];
    for (int y = 0; y < 170; y++)
        for (int x = 0; x < 320; x++)
            fb[y * 320 + x] = (u16)(((x * 31 / 319) << 11) | ((y * 63 / 169) << 5) | (((x + y) / 16) & 1 ? 31 : 0));
    LOG("display flush: %d", cz_display_flush(fb, NULL));
    for (;;) {
        cz_key_event_t ev;
        if (cz_input_get(&ev, -1) == 1)
            LOG("key code=%u action=%u mods=%x ch=%u", ev.code, ev.action, ev.mods, (unsigned)ev.ch);
    }
}

static int selftest_init(void)
{
    cz_thread_create("selftest", selftest_thread, NULL, 0, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(selftest_init, CZ_INIT_APP);
#endif
