/* Host test for drivers/board/bq27220_cfg.c against a simulated BQ27220:
 * Control()/MAC commands, SEC states and unseal/full-access keys,
 * CONFIG UPDATE, data memory access through 0x3E/0x40/0x60/0x61 with the
 * MACDataSum checksum, and single-transaction I2C faults at every point of
 * the sequence.  Run: tests/host/power/run.sh                               */
#include <stdio.h>
#include <string.h>
#include "bq27220_cfg.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); checks++; \
    if (_a != _b) { fails++; printf("FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#define DM_BASE 0x9000
#define DM_SIZE 0x400

typedef struct {
    int sec;                        /* 1 full access, 2 unsealed, 3 sealed */
    int cfgupdate;
    uint16_t prev_cmd;
    uint16_t key1, key2;            /* accepted unseal keys */
    uint8_t dm[DM_SIZE];
    uint16_t sel;
    uint8_t mac[32], staged[32];
    int maclen, staged_len;
    uint16_t fcc_std, rc_std;
    int battpres;                   /* BatteryStatus BATTPRES (set by BAT_INSERT when BIE = 0) */
    /* statistics / misuse detection */
    int commits, bad_checksum, dm_write_not_allowed, bat_insert, resets, seal_in_cfg;
    int exit_without_enter, cmds;
    /* fault injection: fail transaction number fail_at (1-based), 0 = never */
    int tx, fail_at;
    unsigned slept_ms;
} sim_t;

static uint16_t dm16(const sim_t *s, uint16_t a) { return (uint16_t)(s->dm[a - DM_BASE] << 8 | s->dm[a - DM_BASE + 1]); }
static void set_dm16(sim_t *s, uint16_t a, uint16_t v) { s->dm[a - DM_BASE] = (uint8_t)(v >> 8); s->dm[a - DM_BASE + 1] = (uint8_t)v; }

static void sim_init(sim_t *s)
{
    memset(s, 0, sizeof(*s));
    s->sec = 3;
    s->key1 = 0x0414;
    s->key2 = 0x3672;
    for (int i = 0; i < DM_SIZE; i++)
        s->dm[i] = (uint8_t)(i * 7 + 3);           /* arbitrary ROM contents */
    set_dm16(s, BQC_DM_DESIGN_CAP, 3000);          /* ROM defaults */
    set_dm16(s, BQC_DM_FCC, 3000);
    set_dm16(s, BQC_DM_OP_CONFIG_A, 0x8024);       /* TEMPS, BI_PUP_EN set, BIE clear */
    s->fcc_std = 3000;
    s->rc_std = 1500;
}

static int fault(sim_t *s) { return ++s->tx == s->fail_at; }

static int sim_wr(void *ctx, const uint8_t *b, size_t len)
{
    sim_t *s = ctx;
    if (fault(s))
        return -5;
    if (b[0] == 0x00 && len == 3) {
        uint16_t c = (uint16_t)(b[1] | b[2] << 8);
        s->cmds++;
        if (s->sec == 3 && s->prev_cmd == s->key1 && c == s->key2)
            s->sec = 2;
        else if (s->sec == 2 && s->prev_cmd == 0xFFFF && c == 0xFFFF)
            s->sec = 1;
        else if (c == 0x0030) {
            if (s->cfgupdate)
                s->seal_in_cfg++;
            s->sec = 3;
        } else if (c == 0x0090 && s->sec <= 2) {
            s->cfgupdate = 1;
        } else if (c == 0x0091) {
            if (!s->cfgupdate)
                s->exit_without_enter++;
            s->cfgupdate = 0;
            s->fcc_std = dm16(s, BQC_DM_FCC);
        } else if (c == 0x000D) {
            s->bat_insert++;
            if (!(dm16(s, BQC_DM_OP_CONFIG_A) & 0x0080))
                s->battpres = 1;
        } else if (c == 0x0041 && s->sec <= 2) {
            s->resets++;
            s->fcc_std = 3000;
            s->rc_std = 0;
        }
        s->prev_cmd = c;
        return 0;
    }
    if (b[0] == 0x3E && len == 3) {
        s->sel = (uint16_t)(b[1] | b[2] << 8);
        if (s->sel < DM_BASE || s->sel + 32 > DM_BASE + DM_SIZE) {
            s->maclen = 0;
            return 0;
        }
        memcpy(s->mac, &s->dm[s->sel - DM_BASE], 32);
        s->maclen = 36;
        s->staged_len = 0;
        return 0;
    }
    if (b[0] == 0x40 && len >= 2 && len <= 33) {
        memcpy(s->staged, b + 1, len - 1);
        s->staged_len = (int)len - 1;
        return 0;
    }
    if (b[0] == 0x60 && len == 3) {
        int n = b[2] - 4;
        if (n != s->staged_len || n <= 0) {
            s->bad_checksum++;
            return 0;
        }
        unsigned sum = (s->sel & 0xFF) + (s->sel >> 8);
        for (int i = 0; i < n; i++)
            sum += s->staged[i];
        if ((uint8_t)~sum != b[1]) {
            s->bad_checksum++;
            return 0;
        }
        if (!s->cfgupdate || s->sec != 1) {
            s->dm_write_not_allowed++;
            return 0;
        }
        memcpy(&s->dm[s->sel - DM_BASE], s->staged, (size_t)n);
        s->commits++;
        s->staged_len = 0;
        return 0;
    }
    return 0;
}

static int sim_rd(void *ctx, uint8_t reg, uint8_t *b, size_t len)
{
    sim_t *s = ctx;
    if (fault(s))
        return -5;
    uint16_t v = 0;
    memset(b, 0, len);
    switch (reg) {
    case 0x3A: v = (uint16_t)(s->sec << 1 | (s->cfgupdate ? 1u << 10 : 0)); break;
    case 0x3B: b[0] = s->cfgupdate ? 0x04 : 0x00; return 0;
    case 0x61: b[0] = (uint8_t)s->maclen; return 0;
    case 0x40: memcpy(b, s->mac, len < 32 ? len : 32); return 0;
    case 0x3C: v = dm16(s, BQC_DM_DESIGN_CAP); break;
    case 0x0A: v = (uint16_t)(s->battpres ? 0x0008 : 0); break;
    case 0x12: v = s->fcc_std; break;
    case 0x10: v = s->rc_std; break;
    default: break;
    }
    b[0] = (uint8_t)v;
    if (len > 1)
        b[1] = (uint8_t)(v >> 8);
    return 0;
}

static void sim_sleep(void *ctx, unsigned ms) { ((sim_t *)ctx)->slept_ms += ms; }

static bqc_bus_t bus_for(sim_t *s)
{
    bqc_bus_t b = { .wr = sim_wr, .rd = sim_rd, .sleep_ms = sim_sleep, .log = NULL, .ctx = s };
    return b;
}

/* the values M5Stack's driver programs (bq27xxx_battery.c, CardputerZero v5) */
static const struct { uint16_t addr, val; } expect16[] = {
    { BQC_DM_DESIGN_CAP, 1750 }, { BQC_DM_NEAR_FULL, 175 }, { BQC_DM_DESIGN_VOLTAGE, 3700 },
    { BQC_DM_FIXED_EDV0, 3000 }, { BQC_DM_FCC, 1350 }, { 0x929B, 0x093B }, { 0x92A7, 3526 },
    { 0x92A9, 36 }, { 0x92AB, 1224 }, { 0x92AD, 2624 }, { 0x92AF, 2420 }, { 0x92BD, 4120 },
    { 0x92BF, 3951 }, { 0x92C1, 3841 }, { 0x92C3, 3741 }, { 0x92C5, 3653 }, { 0x92C7, 3594 },
    { 0x92C9, 3554 }, { 0x92CB, 3516 }, { 0x92CD, 3466 }, { 0x92CF, 3391 }, { 0x92D1, 3010 },
    { 0x9272, 3700 }, { 0x9274, 100 }, { 0x9276, 8000 }, { 0x9251, 700 }, { 0x9217, 10 },
    { BQC_DM_OP_CONFIG_A, 0x0004 },
};
static const struct { uint16_t addr; uint8_t val; } expect8[] = {
    { 0x92B1, 11 }, { 0x92B2, 0 }, { 0x91DE, 5 }, { 0x9271, 0x09 }, { 0x927B, 2 }, { 0x927C, 60 },
    { 0x9221, 0 },
};

static int all_values_ok(const sim_t *s)
{
    for (size_t i = 0; i < sizeof(expect16) / sizeof(expect16[0]); i++)
        if (dm16(s, expect16[i].addr) != expect16[i].val)
            return 0;
    for (size_t i = 0; i < sizeof(expect8) / sizeof(expect8[0]); i++)
        if (s->dm[expect8[i].addr - DM_BASE] != expect8[i].val)
            return 0;
    return 1;
}

static void test_checksum(void)
{
    /* Design Capacity 1750 (0x06D6) at 0x929F, 2-byte block:
     * 0x9F + 0x92 + 0x06 + 0xD6 = 0x20D -> ~0x0D = 0xF2 */
    const uint8_t d[2] = { 0x06, 0xD6 };
    CHECK_EQ(bqc_dm_checksum(0x929F, d, 2), 0xF2);
    uint8_t z[32] = { 0 };
    CHECK_EQ(bqc_dm_checksum(0x0000, z, 32), 0xFF);
}

static void test_fresh_gauge(void)
{
    sim_t s;
    sim_init(&s);
    bqc_bus_t b = bus_for(&s);
    CHECK_EQ(bqc_clear_stuck(&b), 0);
    int r = bqc_configure(&b, &bqc_cardputer_zero_v5, false);
    CHECK_EQ(r, 1);
    CHECK(all_values_ok(&s));
    CHECK_EQ(s.sec, 3);
    CHECK_EQ(s.cfgupdate, 0);
    CHECK_EQ(s.bad_checksum, 0);
    CHECK_EQ(s.dm_write_not_allowed, 0);
    CHECK_EQ(s.seal_in_cfg, 0);
    CHECK_EQ(s.exit_without_enter, 0);
    CHECK_EQ(s.bat_insert, 1);                 /* BIEnable was 0 */
    CHECK_EQ(s.battpres, 1);
    CHECK_EQ(s.fcc_std, 1350);
    CHECK(s.slept_ms >= 2000);                 /* ENTER_CFG_UPDATE delay */
    /* unrelated bytes around the parameters are preserved (block rewrite) */
    CHECK_EQ(s.dm[0x9300 - DM_BASE], (uint8_t)(0x300 * 7 + 3));

    /* second boot: DesignCapacity matches -> nothing at all */
    int cmds = s.cmds, commits = s.commits;
    CHECK_EQ(bqc_configure(&b, &bqc_cardputer_zero_v5, false), 0);
    CHECK_EQ(s.cmds, cmds);
    CHECK_EQ(s.commits, commits);

    /* force: full sequence, but every value already matches -> no DM write */
    CHECK_EQ(bqc_configure(&b, &bqc_cardputer_zero_v5, true), 1);
    CHECK_EQ(s.commits, commits);
    CHECK_EQ(s.sec, 3);
    CHECK_EQ(s.cfgupdate, 0);
}

static void test_learned_fcc_kept(void)
{
    sim_t s;
    sim_init(&s);
    set_dm16(&s, BQC_DM_FCC, 1200);            /* plausible learned value <= 1350 */
    bqc_bus_t b = bus_for(&s);
    CHECK_EQ(bqc_configure(&b, &bqc_cardputer_zero_v5, false), 1);
    CHECK_EQ(dm16(&s, BQC_DM_FCC), 1200);
    CHECK_EQ(dm16(&s, BQC_DM_DESIGN_CAP), 1750);
}

static void test_bie_set_and_trm_keys(void)
{
    sim_t s;
    sim_init(&s);
    s.key1 = s.key2 = 0x8000;                  /* TRM ROM default keys */
    set_dm16(&s, BQC_DM_OP_CONFIG_A, 0x00A0);  /* BIE set, BI_PUP_EN set */
    bqc_bus_t b = bus_for(&s);
    CHECK_EQ(bqc_configure(&b, &bqc_cardputer_zero_v5, false), 1);
    CHECK_EQ(dm16(&s, BQC_DM_OP_CONFIG_A), 0x0080);
    CHECK_EQ(s.bat_insert, 0);
    CHECK_EQ(s.sec, 3);
}

static void test_wrong_keys(void)
{
    sim_t s;
    sim_init(&s);
    s.key1 = 0x1111;
    s.key2 = 0x2222;
    bqc_bus_t b = bus_for(&s);
    CHECK_EQ(bqc_configure(&b, &bqc_cardputer_zero_v5, false), BQC_EPERM);
    CHECK_EQ(s.commits, 0);
    CHECK_EQ(s.cfgupdate, 0);
    CHECK_EQ(s.sec, 3);
}

/* configured gauge whose BAT_INSERT was lost: only BAT_INSERT is sent */
static void test_lost_bat_insert(void)
{
    sim_t s;
    sim_init(&s);
    bqc_bus_t b = bus_for(&s);
    CHECK_EQ(bqc_configure(&b, &bqc_cardputer_zero_v5, false), 1);
    s.battpres = 0;
    int commits = s.commits;
    CHECK_EQ(bqc_configure(&b, &bqc_cardputer_zero_v5, false), 0);
    CHECK_EQ(s.battpres, 1);
    CHECK_EQ(s.bat_insert, 2);
    CHECK_EQ(s.commits, commits);
    CHECK_EQ(s.sec, 3);
    CHECK_EQ(s.cfgupdate, 0);
}

static void test_stuck_fcc(void)
{
    sim_t s;
    sim_init(&s);
    s.fcc_std = 0xFFFF;
    s.rc_std = 0xFFFF;
    bqc_bus_t b = bus_for(&s);
    CHECK_EQ(bqc_clear_stuck(&b), 1);
    CHECK_EQ(s.resets, 1);
    CHECK_EQ(s.sec, 3);
    CHECK(s.fcc_std <= 32767);
}

/* A single failed I2C transaction anywhere: never left in CONFIG UPDATE,
 * never a corrupted/partial value, success only with everything written. */
static void test_single_faults(void)
{
    sim_t ref;
    sim_init(&ref);
    bqc_bus_t rb = bus_for(&ref);
    bqc_configure(&rb, &bqc_cardputer_zero_v5, false);
    int total = ref.tx;
    CHECK(total > 100);
    int bad = 0, ok_runs = 0;
    for (int n = 1; n <= total + 1; n++) {
        sim_t s;
        sim_init(&s);
        s.fail_at = n;
        bqc_bus_t b = bus_for(&s);
        int r = bqc_configure(&b, &bqc_cardputer_zero_v5, false);
        int bad0 = bad;
        if (s.cfgupdate || s.bad_checksum || s.dm_write_not_allowed || s.seal_in_cfg ||
            s.exit_without_enter)
            bad++;
        if (r == 1 && (!all_values_ok(&s) || s.sec != 3))
            bad++;
        if (r != 1 && dm16(&s, BQC_DM_DESIGN_CAP) == 1750 && !all_values_ok(&s))
            bad++;                              /* marker set but profile incomplete */
        if (bad != bad0)
            printf("  fault at tx %d/%d: r=%d cfg=%d sum=%d na=%d sealcfg=%d exitnoenter=%d sec=%d ok=%d\n",
                   n, total, r, s.cfgupdate, s.bad_checksum, s.dm_write_not_allowed, s.seal_in_cfg,
                   s.exit_without_enter, s.sec, all_values_ok(&s));
        if (r == 1)
            ok_runs++;
        /* the next boot completes the job */
        s.fail_at = 0;
        r = bqc_configure(&b, &bqc_cardputer_zero_v5, false);
        if (r < 0 || !all_values_ok(&s) || s.cfgupdate || !s.battpres || s.sec != 3) {
            printf("  fault at tx %d: next boot r=%d ok=%d battpres=%d sec=%d\n", n, r, all_values_ok(&s),
                   s.battpres, s.sec);
            bad++;
        }
    }
    CHECK_EQ(bad, 0);
    CHECK(ok_runs >= 1);
}

int main(void)
{
    test_checksum();
    test_fresh_gauge();
    test_learned_fcc_kept();
    test_bie_set_and_trm_keys();
    test_wrong_keys();
    test_lost_bat_insert();
    test_stuck_fcc();
    test_single_faults();
    printf("bq27220 config: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
