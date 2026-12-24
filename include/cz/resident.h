/* Optional long-lived worker. One owner on core 0, one pinned pool worker.
 * Keep the handle and all buffers alive through CZ_RES_EXITED. A timeout
 * never releases ownership. No kernel APIs on the worker (see pool.h). */
#pragma once
#include <cz/types.h>

#ifdef CZ_POOL_RESIDENT
typedef enum {
    CZ_RES_QUEUED, CZ_RES_RUNNING, CZ_RES_PAUSED, CZ_RES_WAITING, CZ_RES_EXITED
} cz_res_state_t;
typedef enum {
    CZ_RES_PAUSE, CZ_RES_RESUME, CZ_RES_CANCEL, CZ_RES_WAKE
} cz_res_cmd_t;

typedef struct {
    cz_res_state_t state;
    u32 sequence, reports, irqs;
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
    u32 wake_requests;
#endif
    int core, result;
    u64 deadline_us;
    u64 queued_us, run_us, wait_us, paused_us;
} cz_res_status_t;

typedef struct cz_resident {
    /* Private. Use cz_res_wait to obtain a snapshot. */
    cz_res_status_t status;
    int (*run)(void *);
    void *arg;
    u64 since;
    u32 observed;
    bool pause, cancel, waiting;
} cz_resident_t;

/* Owner only. One worker remains reserved for compute. Process stop sends
 * CANCEL automatically, but the owner must still join through EXITED. Wait for a sequence change (initial snapshot with sequence 0).
 * ms = -1 for indefinite wait. */
int cz_res_start(cz_resident_t *r, int (*run)(void *), void *arg);
void cz_res_wait(cz_resident_t *r, cz_res_status_t *status, int ms);
int cz_res_signal(cz_resident_t *r, cz_res_cmd_t cmd);

/* Worker only. Publish progress or request a wake from the owner.
 * A zero deadline requests service without a timer. Owner signals WAKE.
 * Both are cooperative pause points and return false on cancellation. */
bool cz_res_checkpoint(cz_resident_t *r, bool publish);
bool cz_res_park(cz_resident_t *r, u64 deadline_us);
#if defined(CZ_RIG_AUTO) || defined(CZ_OXIDE_WORKERS)
/* Worker only. Local absolute monotonic deadline, no owner notification. */
bool cz_res_sleep_until(cz_resident_t *r, u64 deadline_us);
#endif
#endif
