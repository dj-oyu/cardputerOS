/* Portable power-manager logic: display state machine (ACTIVE/DIM/SLEEP) and
 * CPU frequency governor.  No kernel dependencies (only stdint/stdbool) so it
 * is unit tested on the host with a fake clock (tests/host/power).
 * All times are passed in by the caller; nothing here reads a clock.       */
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* ---- display / user-activity state machine --------------------------------- */
enum { PMC_ACTIVE = 0, PMC_DIM = 1, PMC_SLEEP = 2 };   /* == CZ_PM_* */

typedef struct {
    int      state;
    uint64_t last_activity_ms;  /* inactivity timeouts are measured from here   */
    uint32_t dim_ms, sleep_ms;  /* 0 = never                                    */
    int      hold_display;      /* >0: no timeout transitions                   */
    int      wait;              /* >0: a key in DIM only lights the display     */
    uint64_t blind_until_ms;    /* just woken: nobody has seen the picture yet  */
    uint32_t transitions;       /* number of state changes (stats)              */
    uint64_t state_since_ms;    /* when the current state was entered           */
} pmc_sm_t;

/* External power can extend a finite timeout, never shorten it. */
uint32_t pmc_sleep_ms(uint32_t normal_s, uint32_t external_min_s, bool external);
void pmc_sm_init(pmc_sm_t *sm, uint64_t now_ms, uint32_t dim_ms, uint32_t sleep_ms);
/* New timeouts; the inactivity period restarts at now_ms. */
void pmc_sm_set_timeouts(pmc_sm_t *sm, uint64_t now_ms, uint32_t dim_ms, uint32_t sleep_ms);
/* A key press / explicit activity: back to ACTIVE.  Returns true when the
 * key must be consumed: it lit the display, or came before the picture. */
#define PMC_BLIND_MS 400
bool pmc_sm_activity(pmc_sm_t *sm, uint64_t now_ms);
/* Activity that only postpones the timeouts (key release/repeat) without
 * waking a sleeping display. */
void pmc_sm_touch(pmc_sm_t *sm, uint64_t now_ms);
/* Apply elapsed timeouts.  Returns the (possibly new) state. */
int  pmc_sm_update(pmc_sm_t *sm, uint64_t now_ms);
/* Milliseconds until the next timeout transition, or -1 if none is pending. */
int64_t pmc_sm_next_ms(const pmc_sm_t *sm, uint64_t now_ms);
void pmc_sm_sleep(pmc_sm_t *sm, uint64_t now_ms);   /* force SLEEP (button / command) */
void pmc_sm_wake(pmc_sm_t *sm, uint64_t now_ms);    /* force ACTIVE */
/* Power button: ACTIVE/DIM -> SLEEP, SLEEP -> ACTIVE. Returns the new state. */
int  pmc_sm_toggle(pmc_sm_t *sm, uint64_t now_ms);
/* Display hold reference count (+1 / -1).  Acquiring a hold while dimmed
 * returns to ACTIVE; releasing the last hold restarts the inactivity period. */
void pmc_sm_hold_display(pmc_sm_t *sm, uint64_t now_ms, int delta);
/* Backlight level used while dimmed, given the user's level (0..100). */
int  pmc_dim_level(int user_level);
const char *pmc_state_name(int state);

/* ---- CPU frequency governor ------------------------------------------------- */
enum { PMC_POL_POWERSAVE = 0, PMC_POL_ONDEMAND = 1, PMC_POL_PERFORMANCE = 2 };

#define PMC_GOV_PERIOD_MS        250u   /* ondemand sampling period              */
#define PMC_GOV_START_MS         50u    /* first sample of pmc_gov_start()       */
#define PMC_GOV_QUIET_PERIOD_MS  1000u  /* at min clock and (almost) idle        */
#define PMC_GOV_RELAX_PERIOD_MS  4000u  /* same, while the display sleeps        */
#define PMC_GOV_QUIET_SAMPLES    8      /* quiet samples before backing off      */
#define PMC_GOV_QUIET_LOAD       50     /* permille                              */
#define PMC_GOV_UP_LOAD          700    /* > 70 % busy -> max                    */
#define PMC_GOV_DOWN_LOAD        300    /* < 30 % busy -> min                    */

typedef struct {
    int      policy;
    uint32_t min_mhz, max_mhz;
    uint32_t cur_mhz;            /* last target returned                          */
    uint64_t last_us, last_idle_us;
    uint64_t raw_idle_us, gpu_us, net_idle_us;      /* pmc_gov_idle() */
    uint64_t boost_until_us;
    uint32_t period_ms;          /* period until the next sample (ondemand)       */
    int      load_permille;      /* busy ratio of the last sample                 */
    int      quiet_samples;
    uint32_t samples, changes;
} pmc_gov_t;

void pmc_gov_init(pmc_gov_t *g, int policy, uint32_t min_mhz, uint32_t max_mhz,
                  uint64_t now_us, uint64_t idle_us);
/* Take a load sample (idle_us = total idle time counter).  relaxed = the
 * display sleeps and nobody holds the CPU (longer sampling periods allowed).
 * Returns the wanted clock in MHz; g->period_ms is the delay to the next sample. */
uint32_t pmc_gov_sample(pmc_gov_t *g, uint64_t now_us, uint64_t idle_us, bool relaxed);
/* The idle counter for pmc_gov_sample(): waiting for the V3D is work, not idling.  Its clock
 * goes up together with the CPU's (the firmware's turbo), so without this a program that
 * keeps only the V3D busy stays at the low clocks.  gpu_us = total time of its passes. */
uint64_t pmc_gov_idle(pmc_gov_t *g, uint64_t idle_us, uint64_t gpu_us);
/* Work begins after a rest: the next sample, due after PMC_GOV_START_MS, counts from here. */
void pmc_gov_start(pmc_gov_t *g, uint64_t now_us, uint64_t idle_us, uint64_t gpu_us);
/* Wanted clock without taking a sample (after a policy change / boost). */
uint32_t pmc_gov_target(pmc_gov_t *g, uint64_t now_us);
/* Raise the clock to max for ms (ignored by the powersave policy). */
void pmc_gov_boost(pmc_gov_t *g, uint64_t now_us, uint32_t ms);
void pmc_gov_set_policy(pmc_gov_t *g, int policy);
/* User activity: go back to fast sampling. */
void pmc_gov_kick(pmc_gov_t *g);
/* Does this policy need periodic samples at all? */
bool pmc_gov_needs_sampling(const pmc_gov_t *g, uint64_t now_us);
const char *pmc_policy_name(int policy);
int  pmc_policy_parse(const char *s);   /* name or digit -> policy, -1 if unknown */
