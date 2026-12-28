/* Host unit tests for the power manager core (state machine + governor with
 * a fake clock) and the RX8130 calendar helpers.  Run: tests/host/power/run.sh */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "pm_core.h"
#include "rtc_util.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); checks++; \
    if (_a != _b) { fails++; printf("FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

/* ======================= state machine ====================================== */
static void test_supply(void)
{
    pmc_sm_t sm;
    pmc_sm_init(&sm, 0, 20000, pmc_sleep_ms(60, 10800, true));
    CHECK_EQ(pmc_sm_update(&sm, 20000), PMC_DIM);
    CHECK_EQ(pmc_sm_update(&sm, 60000), PMC_DIM);
    CHECK_EQ(pmc_sm_next_ms(&sm, 60000), 10740000);
    CHECK_EQ(pmc_sm_update(&sm, 10799999), PMC_DIM);
    CHECK_EQ(pmc_sm_update(&sm, 10800000), PMC_SLEEP);
    pmc_sm_activity(&sm, 11000000);
    sm.sleep_ms = pmc_sleep_ms(60, 10800, false);
    CHECK_EQ(pmc_sm_update(&sm, 11059999), PMC_DIM);
    CHECK_EQ(pmc_sm_update(&sm, 11060000), PMC_SLEEP);
    CHECK_EQ(pmc_sleep_ms(0, 10800, true), 0);
    CHECK_EQ(pmc_sleep_ms(14400, 10800, true), 14400000);
    CHECK_EQ(pmc_sleep_ms(60, 0, true), 60000);
}

static void test_sm_basic(void)
{
    pmc_sm_t sm;
    pmc_sm_init(&sm, 1000, 20000, 60000);
    CHECK_EQ(sm.state, PMC_ACTIVE);
    CHECK_EQ(pmc_sm_next_ms(&sm, 1000), 20000);
    CHECK_EQ(pmc_sm_update(&sm, 20999), PMC_ACTIVE);
    CHECK_EQ(pmc_sm_next_ms(&sm, 20999), 1);
    CHECK_EQ(pmc_sm_update(&sm, 21000), PMC_DIM);
    CHECK_EQ(pmc_sm_next_ms(&sm, 21000), 40000);       /* sleep at 61000 */
    CHECK_EQ(pmc_sm_update(&sm, 60999), PMC_DIM);
    CHECK_EQ(pmc_sm_update(&sm, 61000), PMC_SLEEP);
    CHECK_EQ(pmc_sm_next_ms(&sm, 61000), -1);
    CHECK_EQ(sm.transitions, 2);
    /* a key wakes from sleep and must be consumed */
    CHECK(pmc_sm_activity(&sm, 70000) == true);
    CHECK_EQ(sm.state, PMC_ACTIVE);
    CHECK_EQ(pmc_sm_next_ms(&sm, 70000), 20000);
    /* so must the keys before the picture is up; they do not extend that time */
    { pmc_sm_t s2 = sm;
      CHECK(pmc_sm_activity(&s2, 70000 + PMC_BLIND_MS - 1) == true);
      CHECK(pmc_sm_activity(&s2, 70000 + PMC_BLIND_MS) == false);
      /* waiting: a key in DIM lights the display only */
      s2.wait = 1;
      CHECK_EQ(pmc_sm_update(&s2, 70000 + PMC_BLIND_MS + 20000), PMC_DIM);
      CHECK(pmc_sm_activity(&s2, 91000) == true);
      CHECK_EQ(s2.state, PMC_ACTIVE);
      CHECK(pmc_sm_activity(&s2, 91001) == false); }
    /* dim -> key restores, not consumed */
    CHECK_EQ(pmc_sm_update(&sm, 90000), PMC_DIM);
    CHECK(pmc_sm_activity(&sm, 90500) == false);
    CHECK_EQ(sm.state, PMC_ACTIVE);
    /* activity in ACTIVE postpones the timeout */
    CHECK(pmc_sm_activity(&sm, 100000) == false);
    CHECK_EQ(pmc_sm_update(&sm, 110500), PMC_ACTIVE);
    CHECK_EQ(pmc_sm_update(&sm, 120000), PMC_DIM);
}

static void test_sm_late_timer_and_edges(void)
{
    pmc_sm_t sm;
    /* timer fires late (CPU busy / missed): go straight to SLEEP */
    pmc_sm_init(&sm, 0, 20000, 60000);
    CHECK_EQ(pmc_sm_update(&sm, 75000), PMC_SLEEP);
    /* dim disabled */
    pmc_sm_init(&sm, 0, 0, 60000);
    CHECK_EQ(pmc_sm_next_ms(&sm, 0), 60000);
    CHECK_EQ(pmc_sm_update(&sm, 30000), PMC_ACTIVE);
    CHECK_EQ(pmc_sm_update(&sm, 60000), PMC_SLEEP);
    /* sleep disabled: dim only, never sleeps */
    pmc_sm_init(&sm, 0, 20000, 0);
    CHECK_EQ(pmc_sm_update(&sm, 20000), PMC_DIM);
    CHECK_EQ(pmc_sm_next_ms(&sm, 20000), -1);
    CHECK_EQ(pmc_sm_update(&sm, 10000000), PMC_DIM);
    /* both disabled */
    pmc_sm_init(&sm, 0, 0, 0);
    CHECK_EQ(pmc_sm_next_ms(&sm, 0), -1);
    CHECK_EQ(pmc_sm_update(&sm, 99999999), PMC_ACTIVE);
    /* dim >= sleep: dim skipped */
    pmc_sm_init(&sm, 0, 60000, 30000);
    CHECK_EQ(pmc_sm_next_ms(&sm, 0), 30000);
    CHECK_EQ(pmc_sm_update(&sm, 29999), PMC_ACTIVE);
    CHECK_EQ(pmc_sm_update(&sm, 30000), PMC_SLEEP);
    /* time going backwards (activity timestamp in the future) is harmless */
    pmc_sm_init(&sm, 5000, 1000, 2000);
    CHECK_EQ(pmc_sm_update(&sm, 4000), PMC_ACTIVE);
    CHECK_EQ(pmc_sm_next_ms(&sm, 4000), 1000);
}

static void test_sm_touch_toggle_timeouts(void)
{
    pmc_sm_t sm;
    pmc_sm_init(&sm, 0, 20000, 60000);
    pmc_sm_sleep(&sm, 100);
    /* key release/repeat while asleep does not wake */
    pmc_sm_touch(&sm, 200);
    CHECK_EQ(sm.state, PMC_SLEEP);
    /* power button toggles */
    CHECK_EQ(pmc_sm_toggle(&sm, 300), PMC_ACTIVE);
    CHECK_EQ(pmc_sm_toggle(&sm, 400), PMC_SLEEP);
    CHECK_EQ(pmc_sm_toggle(&sm, 500), PMC_ACTIVE);
    CHECK_EQ(sm.last_activity_ms, 500);
    /* touch postpones timeouts in DIM without brightening */
    CHECK_EQ(pmc_sm_update(&sm, 20500), PMC_DIM);
    pmc_sm_touch(&sm, 30000);
    CHECK_EQ(sm.state, PMC_DIM);
    CHECK_EQ(pmc_sm_update(&sm, 60500), PMC_DIM);
    CHECK_EQ(pmc_sm_update(&sm, 90000), PMC_SLEEP);
    /* new timeouts restart the inactivity period and leave DIM */
    pmc_sm_wake(&sm, 100000);
    CHECK_EQ(pmc_sm_update(&sm, 120000), PMC_DIM);
    pmc_sm_set_timeouts(&sm, 121000, 1000, 2000);
    CHECK_EQ(sm.state, PMC_ACTIVE);
    CHECK_EQ(pmc_sm_next_ms(&sm, 121000), 1000);
    CHECK_EQ(pmc_sm_update(&sm, 122000), PMC_DIM);
    CHECK_EQ(pmc_sm_update(&sm, 123000), PMC_SLEEP);
    /* set_timeouts while asleep keeps sleeping */
    pmc_sm_set_timeouts(&sm, 124000, 20000, 60000);
    CHECK_EQ(sm.state, PMC_SLEEP);
}

static void test_sm_holds(void)
{
    pmc_sm_t sm;
    pmc_sm_init(&sm, 0, 1000, 2000);
    pmc_sm_hold_display(&sm, 0, +1);
    CHECK_EQ(pmc_sm_next_ms(&sm, 0), -1);
    CHECK_EQ(pmc_sm_update(&sm, 100000), PMC_ACTIVE);
    pmc_sm_hold_display(&sm, 0, +1);                   /* nested */
    pmc_sm_hold_display(&sm, 100000, -1);
    CHECK_EQ(pmc_sm_update(&sm, 200000), PMC_ACTIVE);
    pmc_sm_hold_display(&sm, 200000, -1);              /* last release restarts the period */
    CHECK_EQ(sm.hold_display, 0);
    CHECK_EQ(pmc_sm_update(&sm, 200999), PMC_ACTIVE);
    CHECK_EQ(pmc_sm_update(&sm, 201000), PMC_DIM);
    /* hold acquired while dimmed brightens */
    pmc_sm_hold_display(&sm, 201500, +1);
    CHECK_EQ(sm.state, PMC_ACTIVE);
    pmc_sm_hold_display(&sm, 201600, -1);
    pmc_sm_hold_display(&sm, 201600, -1);              /* unbalanced release clamps at 0 */
    CHECK_EQ(sm.hold_display, 0);
    /* explicit sleep overrides a hold; a hold does not wake */
    pmc_sm_hold_display(&sm, 202000, +1);
    pmc_sm_sleep(&sm, 202000);
    CHECK_EQ(sm.state, PMC_SLEEP);
    pmc_sm_hold_display(&sm, 202100, +1);
    CHECK_EQ(sm.state, PMC_SLEEP);
}

static void test_dim_level(void)
{
    CHECK_EQ(pmc_dim_level(60), 20);
    CHECK_EQ(pmc_dim_level(100), 20);
    CHECK_EQ(pmc_dim_level(30), 15);
    CHECK_EQ(pmc_dim_level(1), 1);
    CHECK_EQ(pmc_dim_level(0), 0);
}

/* ======================= governor =========================================== */
/* Fake machine: time advances in 1 ms steps; while "busy" no idle time accrues. */
typedef struct { uint64_t now_us, idle_us; } fake_cpu_t;
static void run(fake_cpu_t *c, uint32_t ms, int busy_permille)
{
    for (uint32_t i = 0; i < ms; i++) {
        c->now_us += 1000;
        c->idle_us += 1000 - (uint64_t)busy_permille;   /* busy_permille us of every ms */
    }
}

static void test_gov_ondemand(void)
{
    pmc_gov_t g;
    fake_cpu_t c = { 1000000, 0 };
    pmc_gov_init(&g, PMC_POL_ONDEMAND, 600, 1000, c.now_us, c.idle_us);
    CHECK_EQ(pmc_gov_target(&g, c.now_us), 1000);     /* boot: busy, start at max */
    /* idle -> min */
    run(&c, 250, 0);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 600);
    CHECK_EQ(g.load_permille, 0);
    CHECK_EQ(g.period_ms, PMC_GOV_PERIOD_MS);
    /* 100 % busy -> max after one sample */
    run(&c, 250, 1000);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 1000);
    CHECK_EQ(g.load_permille, 1000);
    /* 50 % load (hysteresis band) keeps the current clock */
    run(&c, 250, 500);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 1000);
    CHECK_EQ(g.load_permille, 500);
    /* 20 % -> min, then 50 % stays at min */
    run(&c, 250, 200);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 600);
    run(&c, 250, 500);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 600);
    /* exactly 70 % is not > 70 % */
    run(&c, 250, 700);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 600);
    run(&c, 250, 710);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 1000);
    /* sampling twice at the same instant is a no-op */
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 1000);
    CHECK(pmc_gov_needs_sampling(&g, c.now_us));
}

/* time spent waiting for the V3D is load */
static void test_gov_gpu(void)
{
    pmc_gov_t g;
    fake_cpu_t c = { 1000000, 5000 };
    uint64_t gpu = 0;
    pmc_gov_init(&g, PMC_POL_ONDEMAND, 600, 1000, c.now_us, c.idle_us);
#define SAMPLE() pmc_gov_sample(&g, c.now_us, pmc_gov_idle(&g, c.idle_us, gpu), false)
    run(&c, 250, 0);
    CHECK_EQ(SAMPLE(), 600);                    /* nothing runs */
    run(&c, 250, 20); gpu += 240000;            /* the CPU only waits for frames */
    CHECK_EQ(SAMPLE(), 1000);
    CHECK_EQ(g.load_permille, 980);
    run(&c, 250, 100); gpu += 25000;            /* a light picture: 20 % in all */
    CHECK_EQ(SAMPLE(), 600);
    CHECK_EQ(g.load_permille, 200);
    run(&c, 250, 900); gpu += 240000;           /* both at once: no more than all of it */
    CHECK_EQ(SAMPLE(), 1000);
    CHECK_EQ(g.load_permille, 1000);
    run(&c, 4000, 0);                           /* work after a rest counts from its start */
    pmc_gov_start(&g, c.now_us, c.idle_us, gpu);
    run(&c, 50, 0); gpu += 45000;
    CHECK_EQ(SAMPLE(), 1000);
    CHECK_EQ(g.load_permille, 900);
    run(&c, 250, 0);                            /* and that is not carried over */
    CHECK_EQ(SAMPLE(), 600);
    CHECK_EQ(g.load_permille, 0);
#undef SAMPLE
}

static void test_gov_backoff(void)
{
    pmc_gov_t g;
    fake_cpu_t c = { 0, 0 };
    pmc_gov_init(&g, PMC_POL_ONDEMAND, 600, 1000, c.now_us, c.idle_us);
    int samples = 0;
    while (g.period_ms == PMC_GOV_PERIOD_MS && samples < 100) {
        run(&c, g.period_ms, 10);
        pmc_gov_sample(&g, c.now_us, c.idle_us, false);
        samples++;
    }
    CHECK_EQ(g.cur_mhz, 600);
    CHECK_EQ(samples, PMC_GOV_QUIET_SAMPLES);          /* the sample reaching min is quiet too */
    CHECK_EQ(g.period_ms, PMC_GOV_QUIET_PERIOD_MS);
    /* display asleep, no CPU hold: even longer */
    run(&c, g.period_ms, 10);
    pmc_gov_sample(&g, c.now_us, c.idle_us, true);
    CHECK_EQ(g.period_ms, PMC_GOV_RELAX_PERIOD_MS);
    /* sustained load over a long window is still detected */
    run(&c, g.period_ms, 900);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, true), 1000);
    CHECK_EQ(g.period_ms, PMC_GOV_PERIOD_MS);
    /* kick (user activity) returns to fast sampling */
    for (int i = 0; i < 20; i++) {
        run(&c, g.period_ms, 0);
        pmc_gov_sample(&g, c.now_us, c.idle_us, false);
    }
    CHECK_EQ(g.period_ms, PMC_GOV_QUIET_PERIOD_MS);
    pmc_gov_kick(&g);
    CHECK_EQ(g.period_ms, PMC_GOV_PERIOD_MS);
}

static void test_gov_boost_and_policies(void)
{
    pmc_gov_t g;
    fake_cpu_t c = { 0, 0 };
    pmc_gov_init(&g, PMC_POL_ONDEMAND, 600, 1000, c.now_us, c.idle_us);
    run(&c, 250, 0);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 600);
    pmc_gov_boost(&g, c.now_us, 400);
    CHECK_EQ(pmc_gov_target(&g, c.now_us), 1000);
    run(&c, 250, 0);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 1000);   /* still boosted, idle */
    run(&c, 250, 0);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 600);    /* boost over */
    /* a shorter boost does not cut a longer one */
    pmc_gov_boost(&g, c.now_us, 1000);
    pmc_gov_boost(&g, c.now_us, 10);
    run(&c, 500, 0);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 1000);

    pmc_gov_set_policy(&g, PMC_POL_POWERSAVE);
    CHECK_EQ(pmc_gov_target(&g, c.now_us), 600);
    pmc_gov_boost(&g, c.now_us + 2000000, 5000);        /* ignored in powersave */
    run(&c, 2500, 1000);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 600);
    CHECK(!pmc_gov_needs_sampling(&g, c.now_us));

    pmc_gov_set_policy(&g, PMC_POL_PERFORMANCE);
    CHECK_EQ(pmc_gov_target(&g, c.now_us), 1000);
    run(&c, 1000, 0);
    CHECK_EQ(pmc_gov_sample(&g, c.now_us, c.idle_us, false), 1000);
    CHECK(!pmc_gov_needs_sampling(&g, c.now_us));

    pmc_gov_set_policy(&g, 7);                           /* invalid: unchanged */
    CHECK_EQ(g.policy, PMC_POL_PERFORMANCE);

    /* min == max (firmware with force_turbo): nothing to govern */
    pmc_gov_init(&g, PMC_POL_ONDEMAND, 1000, 1000, 0, 0);
    CHECK(!pmc_gov_needs_sampling(&g, 0));
    /* swapped limits are fixed up */
    pmc_gov_init(&g, PMC_POL_POWERSAVE, 1000, 600, 0, 0);
    CHECK_EQ(g.min_mhz, 600);
    CHECK_EQ(pmc_gov_target(&g, 0), 600);

    CHECK_EQ(pmc_policy_parse("powersave"), PMC_POL_POWERSAVE);
    CHECK_EQ(pmc_policy_parse("perf"), PMC_POL_PERFORMANCE);
    CHECK_EQ(pmc_policy_parse("ondemand"), PMC_POL_ONDEMAND);
    CHECK_EQ(pmc_policy_parse("1"), PMC_POL_ONDEMAND);
    CHECK_EQ(pmc_policy_parse("turbo"), -1);
    CHECK_EQ(pmc_policy_parse("p"), -1);
}

/* End-to-end: periodic sampling driven by g.period_ms, a busy burst in the
 * middle of a long idle stretch.  Reports reaction latency and energy proxy. */
static void test_gov_simulation(void)
{
    pmc_gov_t g;
    fake_cpu_t c = { 0, 0 };
    pmc_gov_init(&g, PMC_POL_ONDEMAND, 600, 1000, 0, 0);
    uint64_t t_ms = 0, next = g.period_ms, mhz_ms_sum = 0;
    int64_t up_at = -1, down_at = -1;
    uint32_t wakeups = 0;
    for (t_ms = 0; t_ms < 60000; t_ms++) {
        int busy = (t_ms >= 30000 && t_ms < 35000) ? 1000 : 20;   /* 5 s burst */
        run(&c, 1, busy);
        mhz_ms_sum += g.cur_mhz;
        if (t_ms + 1 == next) {
            uint32_t before = g.cur_mhz;
            pmc_gov_sample(&g, c.now_us, c.idle_us, false);
            wakeups++;
            if (before != 1000 && g.cur_mhz == 1000 && t_ms >= 30000 && up_at < 0)
                up_at = (int64_t)t_ms - 30000;
            if (before == 1000 && g.cur_mhz == 600 && t_ms >= 35000 && down_at < 0)
                down_at = (int64_t)t_ms - 35000;
            next = t_ms + 1 + g.period_ms;
        }
    }
    printf("  governor sim: burst detected after %lld ms, back to min %lld ms after it ended, "
           "%u samples in 60 s, avg %llu MHz\n", (long long)up_at, (long long)down_at, wakeups,
           (unsigned long long)(mhz_ms_sum / 60000));
    CHECK(up_at >= 0 && up_at <= (int64_t)PMC_GOV_QUIET_PERIOD_MS);
    CHECK(down_at >= 0 && down_at <= 2 * (int64_t)PMC_GOV_PERIOD_MS);
    CHECK(wakeups < 120);              /* far fewer than 4 Hz * 60 s thanks to back-off */
    CHECK(mhz_ms_sum / 60000 < 700);
}

/* ======================= RTC helpers ========================================== */
static void test_rtc(void)
{
    rtcu_tm_t tm;
    rtcu_unix_to_tm(0, &tm);
    CHECK(tm.year == 1970 && tm.mon == 1 && tm.day == 1 && tm.wday == 4);
    CHECK_EQ(rtcu_days_from_civil(2000, 1, 1) * 86400, 946684800);
    rtcu_unix_to_tm(1709210096, &tm);                   /* 2024-02-29 12:34:56 Thu */
    CHECK(tm.year == 2024 && tm.mon == 2 && tm.day == 29);
    CHECK(tm.hour == 12 && tm.min == 34 && tm.sec == 56 && tm.wday == 4);
    CHECK_EQ(rtcu_tm_to_unix(&tm), 1709210096);

    uint8_t r[7];
    rtcu_rx8130_encode(1709210096, r);
    const uint8_t exp[7] = { 0x56, 0x34, 0x12, 0x10, 0x29, 0x02, 0x24 };
    CHECK(memcmp(r, exp, 7) == 0);
    int64_t t = 0;
    CHECK_EQ(rtcu_rx8130_decode(r, &t), 0);
    CHECK_EQ(t, 1709210096);

    /* round trip over 2000..2099, one sample every ~7.3 days + odd seconds */
    int bad = 0;
    for (int64_t v = 946684800; v < 4102444800LL; v += 633599) {
        rtcu_rx8130_encode(v, r);
        if (rtcu_rx8130_decode(r, &t) != 0 || t != v)
            bad++;
    }
    CHECK_EQ(bad, 0);
    /* control bits in the upper nibbles are masked */
    uint8_t r2[7] = { 0x80 | 0x05, 0x80 | 0x04, 0xC0 | 0x03, 0x01, 0xC0 | 0x02, 0xE0 | 0x01, 0x00 };
    CHECK_EQ(rtcu_rx8130_decode(r2, &t), 0);
    CHECK_EQ(t, 946684800 + 86400 + 3 * 3600 + 4 * 60 + 5);
    /* invalid BCD / dates rejected (power-on garbage) */
    uint8_t bad1[7] = { 0x5A, 0, 0, 1, 1, 1, 0x26 };
    CHECK(rtcu_rx8130_decode(bad1, &t) != 0);
    uint8_t bad2[7] = { 0, 0, 0, 1, 0x30, 0x02, 0x25 };   /* Feb 30 */
    CHECK(rtcu_rx8130_decode(bad2, &t) != 0);
    uint8_t bad3[7] = { 0, 0, 0x24, 1, 1, 1, 0x25 };      /* hour 24 */
    CHECK(rtcu_rx8130_decode(bad3, &t) != 0);
    uint8_t leap[7] = { 0, 0, 0, 1, 0x29, 0x02, 0x00 };   /* 2000-02-29 is valid */
    CHECK_EQ(rtcu_rx8130_decode(leap, &t), 0);
    uint8_t noleap[7] = { 0, 0, 0, 1, 0x29, 0x02, 0x01 };
    CHECK(rtcu_rx8130_decode(noleap, &t) != 0);
}

int main(void)
{
    test_supply();
    test_sm_basic();
    test_sm_late_timer_and_edges();
    test_sm_touch_toggle_timeouts();
    test_sm_holds();
    test_dim_level();
    test_gov_ondemand();
    test_gov_gpu();
    test_gov_backoff();
    test_gov_boost_and_policies();
    test_gov_simulation();
    test_rtc();
    printf("power host tests: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
