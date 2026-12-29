/* Optional: lend one worker core (cz/smp.h) to a computation that runs for
 * seconds and cannot be cut into items, a compiler for example.  Until it ends,
 * cz_parallel_for() shares its items among the other cores. One resident per
 * worker in multi-worker builds, one total otherwise.
 * The rules for items hold here too: no kernel call on the worker, except the
 * functions marked "worker" below.
 * Keep the handle and all buffers alive until CZ_RES_EXITED; a timeout of
 * cz_res_wait() never releases them. */
#pragma once
#include <cz/types.h>

#ifdef CZ_POOL_RESIDENT
typedef enum { CZ_RES_STARTING, CZ_RES_RUNNING, CZ_RES_WAITING, CZ_RES_EXITED, CZ_RES_QUEUED } cz_res_state_t;
typedef enum { CZ_RES_CANCEL, CZ_RES_WAKE } cz_res_cmd_t;

typedef struct {
    cz_res_state_t state;
    u32 sequence, reports;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB)
    u32 wake_requests;
    u64 run_us, wait_us;
#endif
    int core, result;
    u64 deadline_us;
} cz_res_status_t;

/* Residents that belong together, a program's for example.  All of a group have at most `quota` workers at a time, so
 * that others find one too.  Static or alive as long as its residents; core 0 changes quota.
 * queue: a start that finds no core does not fail, it waits (CZ_RES_QUEUED); the earliest deadline, the time of the start
 * plus grace_ms, comes first.  urgent: past its deadline it may have a core although the power manager allows none. */
typedef struct {
    int quota;
    bool queue, urgent;
    u32 grace_ms;
    int used;                            /* private */
} cz_group_t;

typedef struct cz_resident {
    /* Private.  Use cz_res_wait() to get a snapshot. */
    cz_res_status_t status;
    int (*run)(void *);
    void *arg;
    bool cancel, waiting;
    cz_group_t *group;
    struct cz_resident *next;            /* in the queue */
    struct cz_proc *owner;
    u64 due, looked;                     /* looked: it got the core, or last called cz_res_wanted() */
    bool leaving;                        /* cz_res_wanted() said so */
    bool looks;
#ifdef CZ_SELFTEST
    u32 task;
#endif
} cz_resident_t;

/* Owner, on core 0.  0, -CZ_EBUSY (all slots in use, or the core limit of the
 * power manager leaves no worker; not in a group with a queue), -CZ_ENODEV or -CZ_ECANCELED.  A signal that
 * stops the calling process cancels it; the process ends after EXITED. */
int  cz_res_start(cz_resident_t *r, int (*run)(void *), void *arg);
/* The same for one of a group: -CZ_EBUSY also when the group has all it may have.  With a queue it waits instead; CANCEL
 * ends that too, with the result -CZ_ECANCELED and without a run. */
int  cz_res_start_in(cz_group_t *g, cz_resident_t *r, int (*run)(void *), void *arg);
/* Core 0: how many more could start now. */
int  cz_group_room(const cz_group_t *g);
/* Core 0: until there is room, or stop(arg), which is asked again when a worker says something and after cz_group_wake(). */
void cz_group_wait(const cz_group_t *g, bool (*stop)(void *), void *arg);
void cz_group_wake(void);
/* Any core: time that the workers have spent in residents, all together. */
u64  cz_res_busy_us(void);
/* Wait until status->sequence is out of date (0: never), ms = -1: for ever.  Woken when it waits, reports, goes on after a
 * WAKE or ends, but not when it begins. */
void cz_res_wait(cz_resident_t *r, cz_res_status_t *status, int ms);
/* Until it has ended; its result.  last: how it was in the end, or NULL. */
int  cz_res_join(cz_resident_t *r, cz_res_status_t *last);
int  cz_res_signal(cz_resident_t *r, cz_res_cmd_t cmd);

/* Worker.  Both return false once it is cancelled.  checkpoint is cheap;
 * report wakes the owner.  park sleeps until the owner signals WAKE: for a
 * request (deadline 0) or because deadline_us has passed. */
bool cz_res_checkpoint(cz_resident_t *r, bool report);
bool cz_res_park(cz_resident_t *r, u64 deadline_us);
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB)
/* Worker only. Local absolute monotonic deadline, no owner notification. */
bool cz_res_sleep_until(cz_resident_t *r, u64 deadline_us);
#endif
/* Worker: is somebody past the deadline who would have a core if r left its own?  True to only one for each who waits:
 * r has to return now.  NULL, any core: only looks. */
bool cz_res_wanted(cz_resident_t *r);
/* Any core: is this a worker? */
bool cz_res_on_worker(void);
#endif
