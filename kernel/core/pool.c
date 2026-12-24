/* Worker pool (include/cz/pool.h): jobs, the queue of ready units and who runs
 * them.  Hardware access is in smp.c.
 *
 * Everything here is protected by one lock.  It is held for well under a
 * microsecond per unit, and units take milliseconds, so one lock is enough
 * for four cores.  Taking and releasing it is also what makes a unit's writes
 * visible to its successors and to the caller.
 *
 * Nothing is lost while cores sleep:
 *   - a worker goes to sleep only after it found no work, and marks itself
 *     idle under the same lock; whoever adds work afterwards notifies it;
 *   - a caller goes to sleep only when all ready units are taken, and sets
 *     `waiting` under the lock; the worker that makes a unit ready or finishes
 *     the last one notifies it.  So a job always has somebody to run it. */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/resident.h>
#include "smp_priv.h"

typedef struct {
    cz_list_t node;
    const cz_pool_spec_t *spec;
    int  prio;
    int  max_workers;
    int  workers;           /* workers inside a unit of this job           */
    int  running, done;     /* units                                       */
    int  head, tail;        /* ready units: fifo[head..tail), or the unit
                               numbers themselves without dependencies     */
    int *fifo;
    int *pending;           /* unfinished dependencies of each unit        */
    int  slow, slowest;     /* units over CZ_POOL_UNIT_US, the longest one */
    u64  max_us;
    bool stop, waiting;
    bool quiet;             /* the caller runs no units                    */
} job_t;

#define QUIET_PRIO 1000     /* puts quiet jobs behind every thread priority */

static cz_list_t jobs = CZ_LIST_INIT(jobs);     /* highest priority first */
static u32 idle_mask;
static cz_pool_stats_t stats;

static int ready(const job_t *j) { return j->stop ? 0 : j->tail - j->head; }
/* Nothing runs and nothing can start any more. */
static bool finished(const job_t *j) { return j->running == 0 && ready(j) == 0; }

/* Is there something to do for the caller? */
static bool caller_ready(const job_t *j) { return finished(j) || (!j->quiet && ready(j)); }

static void job_insert(job_t *j)                /* behind its equals */
{
    cz_list_t *pos;
    cz_list_for_each(pos, &jobs)
        if (CZ_CONTAINER_OF(pos, job_t, node)->prio < j->prio)
            break;
    cz_list_add_tail(pos, &j->node);
}

static int take(job_t *j)
{
    j->running++;
    int i = j->head++;
    return j->fifo ? j->fifo[i] : i;
}

/* Wake idle workers for j's ready units, except `own` that the calling core
 * is about to take itself.  `slots`: how many more workers j may use. */
static void kick(const job_t *j, int own, int slots)
{
    int want = CZ_MIN(ready(j) - own, slots);
    for (int c = 1; c < CZ_POOL_CORES && want > 0; c++) {
        if (!(idle_mask & (1u << c)))
            continue;
        idle_mask &= ~(1u << c);
        stats.wakes[c]++;
        cz_smp_notify(c);
        want--;
    }
}

static void finish(job_t *j, int i, int core, u64 us)
{
    stats.units[core]++;
    stats.busy_us[core] += us;
    stats.max_us = CZ_MAX(stats.max_us, us);
    if (us > CZ_POOL_UNIT_US) {
        stats.slow++;
        j->slow++;
        if (us > j->max_us) {
            j->max_us = us;
            j->slowest = i;
        }
    }
    j->running--;
    j->done++;
    if (j->fifo) {
        int s[CZ_POOL_SUCCS_MAX], n = j->spec->succs(j->spec->ctx, i, s);
        for (int k = 0; k < n; k++)
            if (--j->pending[s[k]] == 0)
                j->fifo[j->tail++] = s[k];
        /* a worker goes on with this job, so it still needs its own slot */
        kick(j, 1, j->max_workers - j->workers - (core != 0));
    }
    if (j->waiting && caller_ready(j)) {
        j->waiting = false;
        cz_smp_notify(0);
    }
}

static job_t *pick(void)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &jobs) {
        job_t *j = CZ_CONTAINER_OF(pos, job_t, node);
        if (ready(j) > 0 && j->workers < j->max_workers) {
            cz_list_del(&j->node);
            job_insert(j);
            return j;
        }
    }
    return NULL;
}

#ifdef CZ_POOL_RESIDENT
/* Use the regular ready queue, but never let core 0 run the resident.
 * After dispatch it owns a worker until it returns, including while idle. */
#include <cz/proc.h>
#include "sched_priv.h"

typedef struct {
    job_t job;
    cz_resident_t *r;
    cz_proc_t *owner;
} slot_t;
static slot_t slots[CZ_POOL_CORES - 2];

/* Charge a transition once. Live snapshots add only the unfinished interval
 * to a copy. A parked worker holds its stack but consumes no compute time. */
static void account(const cz_resident_t *r, u64 now, cz_pool_stats_t *pool, cz_res_status_t *s)
{
    int c = r->status.core;
    u64 dt = now - r->since;
    switch (r->status.state) {
    case CZ_RES_QUEUED:
        if (pool) pool->res_queue_us += dt;
        if (s) s->queued_us += dt;
        break;
    case CZ_RES_RUNNING:
        if (pool) {
            pool->busy_us[c] += dt;
            pool->res_run_us[c] += dt;
        }
        if (s) s->run_us += dt;
        break;
    case CZ_RES_WAITING:
        if (pool) pool->res_wait_us[c] += dt;
        if (s) s->wait_us += dt;
        break;
    case CZ_RES_PAUSED:
        if (pool) pool->res_pause_us[c] += dt;
        if (s) s->paused_us += dt;
        break;
    case CZ_RES_EXITED: break;
    }
}

static void publish(cz_resident_t *r, cz_res_state_t state)
{
    u64 now = cz_time_us();
    account(r, now, &stats, &r->status);
    r->since = now;
    r->status.state = state;
    r->status.sequence++;
    cz_smp_notify(0);
}

int cz_res_start(cz_resident_t *r, int (*run)(void *), void *arg)
{
    if (!r || !run) return -CZ_EINVAL;
    u32 workers = cz_smp_start() & ~1u;
    if (cz_proc_stopping()) return -CZ_ECANCELED;
    int available = -1; /* reserve one online worker */
    for (; workers; workers &= workers - 1) available++;
    if (available < 1) return -CZ_ENODEV;
    u64 f = cz_smp_lock();
    slot_t *slot = NULL;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(slots); i++) {
        if (slots[i].r == r) {
            cz_smp_unlock(f);
            return -CZ_EBUSY;
        }
        if (slots[i].r) available--;
        else slot = &slots[i];
    }
    if (!slot || available < 1) {
        cz_smp_unlock(f);
        return -CZ_EBUSY;
    }
    *r = (cz_resident_t){.run=run, .arg=arg, .since=cz_time_us(),
                         .status={.state=CZ_RES_QUEUED, .sequence=1}};
    slot->r = r;
    slot->owner = cz_proc_self();
    slot->job = (job_t){.max_workers=1, .tail=1, .prio=cz_thread_get_prio(cz_thread_self())};
    stats.jobs++;
    job_insert(&slot->job);
    kick(&slot->job, 0, 1);
    cz_smp_unlock(f);
    return 0;
}

static void complete(slot_t *slot, int result)
{
    slot->r->status.result = result;
    publish(slot->r, CZ_RES_EXITED);
    slot->r = NULL;
    slot->owner = NULL;
    stats.jobs--;
}

static void cancel(slot_t *slot)
{
    cz_resident_t *r = slot->r;
    r->cancel = true;
    if (r->status.core) cz_smp_notify(r->status.core);
    else {
        cz_list_del(&slot->job.node);
        complete(slot, -CZ_ECANCELED);
    }
}

void cz__pool_cancel_proc(cz_proc_t *p)
{
    u64 f = cz_smp_lock();
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(slots); i++)
        if (slots[i].r && slots[i].owner == p) cancel(&slots[i]);
    cz_smp_unlock(f);
}

static bool drained(void *owner)
{
    u64 f = cz_smp_lock();
    bool done = true;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(slots); i++)
        if (slots[i].owner == owner) done = false;
    cz_smp_unlock(f);
    return done;
}

void cz__pool_drain_proc(cz_proc_t *p)
{
    cz_smp_wait(drained, p, -1);
}

int cz_res_signal(cz_resident_t *r, cz_res_cmd_t cmd)
{
    u64 f = cz_smp_lock();
    int rc = -CZ_EINVAL;
    for (unsigned i = 0; r && i < CZ_ARRAY_SIZE(slots); i++) {
        if (slots[i].r != r || r->cancel) continue;
        rc = 0;
        switch (cmd) {
        case CZ_RES_CANCEL: cancel(&slots[i]); break;
        case CZ_RES_PAUSE: r->pause = true; break;
        case CZ_RES_RESUME: r->pause = false; break;
        case CZ_RES_WAKE:
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
            r->status.wake_requests++;
#endif
            r->waiting = false;
            break;
        default: rc = -CZ_EINVAL; break;
        }
        if (!rc && cmd != CZ_RES_CANCEL && r->status.core) cz_smp_notify(r->status.core);
        break;
    }
    cz_smp_unlock(f);
    return rc;
}

typedef struct { cz_resident_t *r; u32 sequence; } watch_t;
static bool changed(void *arg)
{
    watch_t *w = arg;
    u64 f = cz_smp_lock();
    bool ready = w->r->status.sequence != w->sequence || w->r->status.state == CZ_RES_EXITED;
    cz_smp_unlock(f);
    return ready;
}

void cz_res_wait(cz_resident_t *r, cz_res_status_t *status, int ms)
{
    watch_t w = {r, status->sequence};
    cz_smp_wait(changed, &w, ms);
    u64 f = cz_smp_lock();
    *status = r->status;
    account(r, cz_time_us(), NULL, status);
    cz_smp_unlock(f);
}

static bool checkpoint(cz_resident_t *r, bool report, bool park, u64 deadline)
{
    /* Mask before checking the condition. If a signal arrives between
     * unlock and WFI, the pending mailbox still wakes the masked core. */
    cz_smp_ipi_enable(false);
    u64 f = cz_smp_lock();
    if (report) r->status.reports++;
    if (park) {
        r->waiting = true;
        r->status.deadline_us = deadline;
    }
    while (!r->cancel) {
        cz_res_state_t next = r->pause ? CZ_RES_PAUSED :
                              r->waiting ? CZ_RES_WAITING : CZ_RES_RUNNING;
        if (report || r->status.state != next) publish(r, next);
        if (next == CZ_RES_RUNNING) break;
        report = false;
        cz_smp_unlock(f);
        cz_smp_idle(r->status.core);
        f = cz_smp_lock();
    }
    bool ok = !r->cancel;
    r->observed = cz_smp_ipi_count(r->status.core);
    cz_smp_unlock(f);
    cz_smp_ipi_enable(true);
    return ok;
}

bool cz_res_checkpoint(cz_resident_t *r, bool report)
{
    /* Ordinary safe points only read the local interrupt counter. The
     * locked path rechecks the durable command even for coalesced IRQs. */
    if (!report && r->observed == cz_smp_ipi_count(r->status.core)) return true;
    return checkpoint(r, report, false, 0);
}

bool cz_res_park(cz_resident_t *r, u64 until)
{
    return checkpoint(r, false, true, until);
}

#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
bool cz_res_sleep_until(cz_resident_t *r, u64 deadline)
{
    if (deadline>=~0ULL-1) return false;
    while (cz_time_us()<deadline) {
        cz_smp_ipi_enable(false);
        u64 f=cz_smp_lock();
        if (r->cancel || r->pause) {
            cz_smp_unlock(f);
            if (!checkpoint(r,false,false,0)) return false;
            continue;
        }
        // Account local sleep without publishing a status/IRQ every tick.
        u64 now=cz_time_us();
        account(r,now,&stats,&r->status);
        r->since=now;
        r->status.state=CZ_RES_WAITING;
        cz_smp_unlock(f);
        cz_smp_timed_idle(r->status.core,deadline);
        f=cz_smp_lock();
        now=cz_time_us();
        account(r,now,&stats,&r->status);
        r->since=now;
        r->status.state=CZ_RES_RUNNING;
        cz_smp_unlock(f);
        cz_smp_ipi_enable(true);
    }
    return cz_res_checkpoint(r,false);
}
#endif
#endif

void cz_pool_worker(int core)
{
    job_t *last = NULL;                 /* finished a unit of it in this lock hold */
    u64 f = cz_smp_lock();
    for (;;) {
        job_t *j = pick();
        if (last && j && j != last)     /* it went elsewhere: the slot is free after all */
            kick(last, 0, last->max_workers - last->workers);
        last = NULL;
        if (!j) {
            idle_mask |= 1u << core;
            cz_smp_unlock(f);
            cz_smp_idle(core);
            f = cz_smp_lock();
            idle_mask &= ~(1u << core);
            continue;
        }
#ifdef CZ_POOL_RESIDENT
        if (!j->spec) {
            slot_t *slot = CZ_CONTAINER_OF(j, slot_t, job);
            cz_list_del(&j->node);
            cz_resident_t *r = slot->r;
            r->status.core = core;
            u32 start = cz_smp_ipi_count(core);
            cz_smp_unlock(f);
            int result = checkpoint(r, false, false, 0) ? r->run(r->arg) : -CZ_ECANCELED;
            cz_smp_ipi_enable(false);
            cz_smp_check_stack(core);
            f = cz_smp_lock();
            r->status.irqs = cz_smp_ipi_count(core) - start;
            complete(slot, result);
            continue;
        }
#endif
        int i = take(j);
        j->workers++;
        const cz_pool_spec_t *spec = j->spec;
        cz_smp_unlock(f);
        u64 t0 = cz_time_us();
        spec->unit(spec->ctx, i);
        u64 us = cz_time_us() - t0;
        cz_smp_check_stack(core);
        f = cz_smp_lock();
        j->workers--;
        finish(j, i, core, us);         /* j may be gone after the unlock */
        last = j;
    }
}

static bool wait_cond(void *arg)
{
    job_t *j = arg;
    u64 f = cz_smp_lock();
    bool go = caller_ready(j);
    j->waiting = !go;
    cz_smp_unlock(f);
    return go;
}

/* Allocate and fill the ready queue.  0 or -CZ_E*. */
static int job_setup_deps(job_t *j)
{
    const cz_pool_spec_t *s = j->spec;
    j->fifo = cz_malloc((size_t)s->n * 2 * sizeof(int));
    if (!j->fifo)
        return -CZ_ENOMEM;
    j->pending = j->fifo + s->n;
    j->tail = 0;
    for (int i = 0; i < s->n; i++) {
        j->pending[i] = s->ndeps(s->ctx, i);
        if (j->pending[i] == 0)
            j->fifo[j->tail++] = i;
    }
    return 0;
}

/* Core 0, unlocked.  A job may run many times a second: one line per 10 s. */
static void warn_slow(const job_t *j)
{
    static u64 next;
    u64 now = cz_time_us();
    if (!j->slow || now < next)
        return;
    next = now + 10000000u;
    CZ_LOGW("pool", "%d of %d units over %d ms, longest %llu us (unit %d of %p, thread '%s')", j->slow, j->spec->n,
            CZ_POOL_UNIT_US / 1000, (unsigned long long)j->max_us, j->slowest, (void *)(uintptr_t)j->spec->unit,
            cz_thread_name(cz_thread_self()));
}

int cz_pool_run(const cz_pool_spec_t *spec)
{
    if (!spec || !spec->unit || spec->n < 0 || spec->cores < 0 || !spec->ndeps != !spec->succs)
        return -CZ_EINVAL;
    int cores = spec->cores ? CZ_MIN(spec->cores, CZ_POOL_CORES) : CZ_POOL_CORES;
    job_t j = { .spec = spec, .tail = spec->n, .max_workers = cores - 1,
                .prio = cz_thread_get_prio(cz_thread_self()) };
    if (spec->ndeps) {
        int r = job_setup_deps(&j);
        if (r < 0)
            return r;
    }
    if (spec->quiet && cz_smp_start() > 1) {
        j.quiet = true;
        j.max_workers = spec->cores ? CZ_MIN(spec->cores, CZ_POOL_CORES - 1) : CZ_POOL_CORES - 1;
        j.prio -= QUIET_PRIO;
    } else if (cores > 1) {
        cz_smp_start();
    }

    u64 f = cz_smp_lock();
    stats.jobs++;
    job_insert(&j);
    kick(&j, !j.quiet, j.max_workers);
    for (;;) {
        if (!j.quiet && ready(&j)) {
            int i = take(&j);
            cz_smp_unlock(f);
            u64 t0 = cz_time_us();
            spec->unit(spec->ctx, i);
            u64 us = cz_time_us() - t0;
            f = cz_smp_lock();
            finish(&j, i, 0, us);
            cz_smp_unlock(f);
            bool stop = spec->cancelled && spec->cancelled(spec->cancel_arg);
            /* Publish cancellation before another thread can take core 0.
             * Otherwise workers may drain the queue while we are away. */
            if (!stop)
                cz_yield();
            f = cz_smp_lock();
            j.stop |= stop;
        } else if (finished(&j)) {
            break;
        } else {
            cz_smp_unlock(f);
            cz_smp_wait(wait_cond, &j, j.quiet && spec->cancelled ? CZ_POOL_QUIET_POLL_MS : -1);
            bool stop = j.quiet && spec->cancelled && spec->cancelled(spec->cancel_arg);
            f = cz_smp_lock();
            j.stop |= stop;
        }
    }
    cz_list_del(&j.node);
    stats.jobs--;
    cz_smp_unlock(f);
    cz_free(j.fifo);
    warn_slow(&j);
    if (j.done == spec->n)
        return 0;
    return j.stop ? -CZ_ECANCELED : -CZ_EINVAL;      /* units left that wait for each other */
}

void cz_pool_stats(cz_pool_stats_t *out)
{
    u64 f = cz_smp_lock();
    *out = stats;
#ifdef CZ_POOL_RESIDENT
    u64 now = cz_time_us();
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(slots); i++)
        if (slots[i].r) account(slots[i].r, now, out, NULL);
#endif
    cz_smp_unlock(f);
    out->online = cz_smp_online();
}
