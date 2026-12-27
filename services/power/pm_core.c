/* Portable power-manager logic (see pm_core.h).  Host unit tested. */
#include "pm_core.h"

/* ============================ state machine ================================= */

static void sm_set(pmc_sm_t *sm, int s, uint64_t now_ms)
{
    if (sm->state != s) {
        sm->state = s;
        sm->transitions++;
        sm->state_since_ms = now_ms;
    }
}

static bool dim_applies(const pmc_sm_t *sm)
{
    return sm->dim_ms && (sm->sleep_ms == 0 || sm->dim_ms < sm->sleep_ms);
}

static uint64_t idle_for(const pmc_sm_t *sm, uint64_t now_ms)
{
    return now_ms > sm->last_activity_ms ? now_ms - sm->last_activity_ms : 0;
}

uint32_t pmc_sleep_ms(uint32_t normal_s, uint32_t external_min_s, bool external)
{
    if (external && normal_s && normal_s < external_min_s)
        return external_min_s * 1000u;
    return normal_s * 1000u;
}

void pmc_sm_init(pmc_sm_t *sm, uint64_t now_ms, uint32_t dim_ms, uint32_t sleep_ms)
{
    sm->state = PMC_ACTIVE;
    sm->last_activity_ms = now_ms;
    sm->dim_ms = dim_ms;
    sm->sleep_ms = sleep_ms;
    sm->hold_display = 0;
    sm->wait = 0;
    sm->blind_until_ms = 0;
    sm->transitions = 0;
    sm->state_since_ms = now_ms;
}

void pmc_sm_set_timeouts(pmc_sm_t *sm, uint64_t now_ms, uint32_t dim_ms, uint32_t sleep_ms)
{
    sm->dim_ms = dim_ms;
    sm->sleep_ms = sleep_ms;
    sm->last_activity_ms = now_ms;
    if (sm->state == PMC_DIM)
        sm_set(sm, PMC_ACTIVE, now_ms);
}

bool pmc_sm_activity(pmc_sm_t *sm, uint64_t now_ms)
{
    bool consume = sm->state == PMC_SLEEP || (sm->state == PMC_DIM && sm->wait > 0) || now_ms < sm->blind_until_ms;
    if (sm->state == PMC_SLEEP)
        sm->blind_until_ms = now_ms + PMC_BLIND_MS;
    if (now_ms > sm->last_activity_ms)
        sm->last_activity_ms = now_ms;
    sm_set(sm, PMC_ACTIVE, now_ms);
    return consume;
}

void pmc_sm_touch(pmc_sm_t *sm, uint64_t now_ms)
{
    if (now_ms > sm->last_activity_ms)
        sm->last_activity_ms = now_ms;
}

int pmc_sm_update(pmc_sm_t *sm, uint64_t now_ms)
{
    if (sm->hold_display > 0 || sm->state == PMC_SLEEP)
        return sm->state;
    uint64_t idle = idle_for(sm, now_ms);
    if (sm->sleep_ms && idle >= sm->sleep_ms)
        sm_set(sm, PMC_SLEEP, now_ms);
    else if (sm->state == PMC_ACTIVE && dim_applies(sm) && idle >= sm->dim_ms)
        sm_set(sm, PMC_DIM, now_ms);
    return sm->state;
}

int64_t pmc_sm_next_ms(const pmc_sm_t *sm, uint64_t now_ms)
{
    if (sm->hold_display > 0 || sm->state == PMC_SLEEP)
        return -1;
    uint64_t idle = idle_for(sm, now_ms);
    int64_t best = -1;
    if (sm->state == PMC_ACTIVE && dim_applies(sm))
        best = sm->dim_ms > idle ? (int64_t)(sm->dim_ms - idle) : 0;
    if (sm->sleep_ms) {
        int64_t d = sm->sleep_ms > idle ? (int64_t)(sm->sleep_ms - idle) : 0;
        if (best < 0 || d < best)
            best = d;
    }
    return best;
}

void pmc_sm_sleep(pmc_sm_t *sm, uint64_t now_ms)
{
    sm_set(sm, PMC_SLEEP, now_ms);
}

void pmc_sm_wake(pmc_sm_t *sm, uint64_t now_ms)
{
    pmc_sm_activity(sm, now_ms);
}

int pmc_sm_toggle(pmc_sm_t *sm, uint64_t now_ms)
{
    if (sm->state == PMC_SLEEP)
        pmc_sm_activity(sm, now_ms);
    else
        pmc_sm_sleep(sm, now_ms);
    return sm->state;
}

void pmc_sm_hold_display(pmc_sm_t *sm, uint64_t now_ms, int delta)
{
    int before = sm->hold_display;
    sm->hold_display += delta;
    if (sm->hold_display < 0)
        sm->hold_display = 0;
    if (before == 0 && sm->hold_display > 0 && sm->state == PMC_DIM) {
        sm->last_activity_ms = now_ms;
        sm_set(sm, PMC_ACTIVE, now_ms);
    }
    if (before > 0 && sm->hold_display == 0 && now_ms > sm->last_activity_ms)
        sm->last_activity_ms = now_ms;
}

int pmc_dim_level(int user_level)
{
    if (user_level <= 0)
        return 0;
    int d = user_level / 2;
    if (d > 20)
        d = 20;
    if (d < 1)
        d = 1;
    return d;
}

const char *pmc_state_name(int state)
{
    switch (state) {
    case PMC_ACTIVE: return "active";
    case PMC_DIM: return "dim";
    case PMC_SLEEP: return "sleep";
    default: return "?";
    }
}

/* ============================ governor ===================================== */

static bool boosting(const pmc_gov_t *g, uint64_t now_us)
{
    return now_us < g->boost_until_us;
}

static uint32_t gov_decide(pmc_gov_t *g, uint64_t now_us)
{
    switch (g->policy) {
    case PMC_POL_POWERSAVE:
        return g->min_mhz;
    case PMC_POL_PERFORMANCE:
        return g->max_mhz;
    default:
        if (boosting(g, now_us))
            return g->max_mhz;
        if (g->load_permille > PMC_GOV_UP_LOAD)
            return g->max_mhz;
        if (g->load_permille < PMC_GOV_DOWN_LOAD)
            return g->min_mhz;
        return g->cur_mhz ? g->cur_mhz : g->max_mhz;
    }
}

static void gov_set_cur(pmc_gov_t *g, uint32_t mhz)
{
    if (mhz != g->cur_mhz) {
        g->cur_mhz = mhz;
        g->changes++;
    }
}

void pmc_gov_init(pmc_gov_t *g, int policy, uint32_t min_mhz, uint32_t max_mhz,
                  uint64_t now_us, uint64_t idle_us)
{
    if (min_mhz > max_mhz) {
        uint32_t t = min_mhz;
        min_mhz = max_mhz;
        max_mhz = t;
    }
    g->policy = (policy >= PMC_POL_POWERSAVE && policy <= PMC_POL_PERFORMANCE) ? policy : PMC_POL_ONDEMAND;
    g->min_mhz = min_mhz;
    g->max_mhz = max_mhz;
    g->last_us = now_us;
    g->last_idle_us = idle_us;
    g->raw_idle_us = g->net_idle_us = idle_us;
    g->gpu_us = 0;
    g->boost_until_us = 0;
    g->period_ms = PMC_GOV_PERIOD_MS;
    g->load_permille = 1000;        /* boot is busy: ondemand starts at max */
    g->quiet_samples = 0;
    g->samples = 0;
    g->changes = 0;
    g->cur_mhz = 0;
    g->cur_mhz = gov_decide(g, now_us);
}

uint64_t pmc_gov_idle(pmc_gov_t *g, uint64_t idle_us, uint64_t gpu_us)
{
    const uint64_t di = idle_us > g->raw_idle_us ? idle_us - g->raw_idle_us : 0;
    const uint64_t dg = gpu_us > g->gpu_us ? gpu_us - g->gpu_us : 0;
    g->raw_idle_us = idle_us;
    g->gpu_us = gpu_us;
    g->net_idle_us += di > dg ? di - dg : 0;
    return g->net_idle_us;
}

void pmc_gov_start(pmc_gov_t *g, uint64_t now_us, uint64_t idle_us, uint64_t gpu_us)
{
    g->last_idle_us = pmc_gov_idle(g, idle_us, gpu_us);
    g->last_us = now_us;
    pmc_gov_kick(g);
}

uint32_t pmc_gov_sample(pmc_gov_t *g, uint64_t now_us, uint64_t idle_us, bool relaxed)
{
    uint64_t dt = now_us > g->last_us ? now_us - g->last_us : 0;
    if (dt == 0)
        return g->cur_mhz;
    uint64_t di = idle_us > g->last_idle_us ? idle_us - g->last_idle_us : 0;
    if (di > dt)
        di = dt;
    g->load_permille = (int)(1000 - (di * 1000) / dt);
    g->last_us = now_us;
    g->last_idle_us = idle_us;
    g->samples++;

    gov_set_cur(g, gov_decide(g, now_us));

    if (g->cur_mhz == g->min_mhz && g->load_permille < PMC_GOV_QUIET_LOAD && !boosting(g, now_us)) {
        if (g->quiet_samples < 1000000)
            g->quiet_samples++;
    } else {
        g->quiet_samples = 0;
    }
    if (g->quiet_samples >= PMC_GOV_QUIET_SAMPLES)
        g->period_ms = relaxed ? PMC_GOV_RELAX_PERIOD_MS : PMC_GOV_QUIET_PERIOD_MS;
    else
        g->period_ms = PMC_GOV_PERIOD_MS;
    return g->cur_mhz;
}

uint32_t pmc_gov_target(pmc_gov_t *g, uint64_t now_us)
{
    gov_set_cur(g, gov_decide(g, now_us));
    return g->cur_mhz;
}

void pmc_gov_boost(pmc_gov_t *g, uint64_t now_us, uint32_t ms)
{
    if (g->policy == PMC_POL_POWERSAVE)
        return;
    uint64_t until = now_us + (uint64_t)ms * 1000u;
    if (until > g->boost_until_us)
        g->boost_until_us = until;
    g->quiet_samples = 0;
    g->period_ms = PMC_GOV_PERIOD_MS;
}

void pmc_gov_set_policy(pmc_gov_t *g, int policy)
{
    if (policy < PMC_POL_POWERSAVE || policy > PMC_POL_PERFORMANCE)
        return;
    g->policy = policy;
    g->quiet_samples = 0;
    g->period_ms = PMC_GOV_PERIOD_MS;
}

void pmc_gov_kick(pmc_gov_t *g)
{
    g->quiet_samples = 0;
    g->period_ms = PMC_GOV_PERIOD_MS;
}

bool pmc_gov_needs_sampling(const pmc_gov_t *g, uint64_t now_us)
{
    (void)now_us;
    return g->policy == PMC_POL_ONDEMAND && g->min_mhz != g->max_mhz;
}

const char *pmc_policy_name(int policy)
{
    switch (policy) {
    case PMC_POL_POWERSAVE: return "powersave";
    case PMC_POL_ONDEMAND: return "ondemand";
    case PMC_POL_PERFORMANCE: return "performance";
    default: return "?";
    }
}

static bool prefix_eq(const char *s, const char *word, int minlen)
{
    int n = 0;
    while (s[n] && word[n] && s[n] == word[n])
        n++;
    return s[n] == 0 && n >= minlen;
}

int pmc_policy_parse(const char *s)
{
    if (!s || !*s)
        return -1;
    if (s[0] >= '0' && s[0] <= '2' && s[1] == 0)
        return s[0] - '0';
    if (prefix_eq(s, "powersave", 4))
        return PMC_POL_POWERSAVE;
    if (prefix_eq(s, "ondemand", 2))
        return PMC_POL_ONDEMAND;
    if (prefix_eq(s, "performance", 4))
        return PMC_POL_PERFORMANCE;
    return -1;
}
