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
typedef enum { CZ_RES_STARTING, CZ_RES_RUNNING, CZ_RES_WAITING, CZ_RES_EXITED } cz_res_state_t;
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
 * that others find one too.  Static or alive as long as its residents; core 0 changes quota. */
typedef struct {
    int quota;
    int used;                            /* private */
} cz_group_t;

typedef struct cz_resident {
    /* Private.  Use cz_res_wait() to get a snapshot. */
    cz_res_status_t status;
    int (*run)(void *);
    void *arg;
    bool cancel, waiting;
    cz_group_t *group;
} cz_resident_t;

/* Owner, on core 0.  0, -CZ_EBUSY (all slots in use, or the core limit of the
 * power manager leaves no worker), -CZ_ENODEV or -CZ_ECANCELED.  A signal that
 * stops the calling process cancels it; the process ends after EXITED. */
int  cz_res_start(cz_resident_t *r, int (*run)(void *), void *arg);
/* The same for one of a group: -CZ_EBUSY also when the group has all it may have. */
int  cz_res_start_in(cz_group_t *g, cz_resident_t *r, int (*run)(void *), void *arg);
/* Core 0: how many more could start now. */
int  cz_group_room(const cz_group_t *g);
/* Any core: time that the workers have spent in residents, all together. */
u64  cz_res_busy_us(void);
/* Wait until status->sequence is out of date (0: never), ms = -1: for ever. */
void cz_res_wait(cz_resident_t *r, cz_res_status_t *status, int ms);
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
/* Any core: is this a worker? */
bool cz_res_on_worker(void);
#endif
