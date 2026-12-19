/* TI BQ27220 fuel gauge (I2C1 @0x55) -> cz_battery backend (hardware).
 *
 * Standard commands (16-bit little endian, see bq27xxx_battery.c "bq27220_regs"):
 *   0x06 Temperature (0.1 K)  0x08 Voltage (mV)  0x0A BatteryStatus (flags)
 *   0x0C Current (mA, signed) 0x10 RemainingCapacity (mAh)
 *   0x12 FullChargeCapacity   0x14 AverageCurrent (mA)  0x16 TimeToEmpty (min)
 *   0x18 TimeToFull (min)     0x2A CycleCount  0x2C RelativeStateOfCharge (%)
 *   0x2E StateOfHealth (%)    0x3C DesignCapacity (mAh)
 * BatteryStatus: DSG bit0, SYSDWN bit1, BATTPRES bit3, FC bit9, OTD bit10,
 * OTC bit11, FD bit15.  Status as in the vendor driver: FC = full, else the
 * sign of Current() (charging > 0, discharging < 0).
 *
 * Configuration: the BQ27220 keeps its data memory in RAM.  After a gauge
 * power-on reset it runs on ROM defaults (DesignCapacity 3000 mAh, generic
 * CEDV profile) and SoC / time-to-empty are wrong for the 1750 mAh pack.
 * M5Stack's Linux driver therefore programs it at probe whenever
 * DesignCapacity() != 1750 (and resets it when FCC/RC read 0xFFFF);
 * bq27220_cfg.c is a port of that sequence with the same values.  It runs
 * once per boot in a background thread ("bqcfg", ~5 s when needed, a single
 * 2-byte read otherwise); battery reads are answered from the cache
 * meanwhile.  `battery config [force]` re-runs it.
 * Readings are cached for 2 s: the status bar polls cz_battery_get() and
 * every refresh costs ~10 short I2C transfers. */
#include "board_priv.h"
#include <cz/hal.h>
#include <cz/board_power.h>
#include <string.h>
#include "bq27220_cfg.h"

#define BQ_ADDR          0x55
#define BQ_TEMP          0x06
#define BQ_VOLT          0x08
#define BQ_FLAGS         0x0A
#define BQ_CURRENT       0x0C
#define BQ_RM            0x10
#define BQ_FCC           0x12
#define BQ_AI            0x14
#define BQ_TTE           0x16
#define BQ_TTF           0x18
#define BQ_CYCT          0x2A
#define BQ_SOC           0x2C
#define BQ_SOH           0x2E
#define BQ_DCAP          0x3C

#define F_DSG      (1u << 0)
#define F_SYSDWN   (1u << 1)
#define F_BATTPRES (1u << 3)
#define F_FC       (1u << 9)
#define F_FD       (1u << 15)

#define DESIGN_MAH 1750
#define CACHE_MS   2000

static cz_mutex_t bq_lock = CZ_MUTEX_INIT(bq_lock);
static cz_battery_info_t cache;
static u64 cache_ms;
static bool cache_ok;
static bool gauge_present;
static volatile bool cfg_busy;            /* data memory programming in progress */
static volatile int cfg_state = CZ_BAT_CFG_NOT_RUN;

static int rd16(u8 reg, u16 *v)
{
    u8 b[2];
    int r = board_i2c_rd(BQ_ADDR, reg, b, 2);
    if (!r)
        *v = b[0] | (u16)b[1] << 8;
    return r;
}

static int refresh(void)
{
    u16 volt, flags, cur, soc, rm, fcc, ai, tte, ttf, temp, cyc, soh, dcap;
    int r = rd16(BQ_VOLT, &volt);
    if (!r) r = rd16(BQ_FLAGS, &flags);
    if (!r) r = rd16(BQ_CURRENT, &cur);
    if (!r) r = rd16(BQ_SOC, &soc);
    if (r)
        return r;
    /* secondary values: tolerate individual failures */
    if (rd16(BQ_RM, &rm)) rm = 0xFFFF;
    if (rd16(BQ_FCC, &fcc)) fcc = 0xFFFF;
    if (rd16(BQ_AI, &ai)) ai = 0x8000;
    if (rd16(BQ_TTE, &tte)) tte = 0xFFFF;
    if (rd16(BQ_TTF, &ttf)) ttf = 0xFFFF;
    if (rd16(BQ_TEMP, &temp)) temp = 0;
    if (rd16(BQ_CYCT, &cyc)) cyc = 0xFFFF;
    if (rd16(BQ_SOH, &soh)) soh = 0xFFFF;
    if (rd16(BQ_DCAP, &dcap)) dcap = 0xFFFF;

    cz_battery_info_t *i = &cache;
    memset(i, 0, sizeof(*i));
    i->source = "bq27220";
    i->flags = flags;
    i->valid = (flags & F_BATTPRES) != 0 || volt > 2000;
    i->percent = soc <= 100 ? soc : -1;
    i->millivolts = volt;
    i->current_ma = (i16)cur;
    i->avg_current_ma = ai == 0x8000 ? CZ_BAT_UNKNOWN : (i16)ai;
    i->time_to_empty_min = tte == 0xFFFF ? -1 : tte;
    i->time_to_full_min = ttf == 0xFFFF ? -1 : ttf;
    i->temp_dc = temp ? (int)temp - 2731 : CZ_BAT_UNKNOWN;
    i->remaining_mah = rm == 0xFFFF ? -1 : rm;
    i->full_mah = fcc == 0xFFFF ? -1 : fcc;
    i->design_mah = dcap == 0xFFFF ? -1 : dcap;
    i->cycle_count = cyc == 0xFFFF ? -1 : cyc;
    i->health_pct = soh <= 100 ? soh : -1;
    i->full = (flags & F_FC) != 0;
    i->charging = i->current_ma > 5 && !i->full;
    /* The gauge has no "USB present" bit: on battery the system always draws
     * >50 mA, so a battery that is not discharging means external power. */
    i->external_power = i->current_ma > -10;
    i->shutdown_requested = (flags & (F_SYSDWN | F_FD)) != 0 && !i->external_power;
    return 0;
}

static int get_cached(cz_battery_info_t *out)
{
    cz_mutex_lock(&bq_lock);
    u64 now = cz_time_ms();
    int r = 0;
    if (cfg_busy) {
        /* the gauge is in CONFIG UPDATE (not gauging): serve the cache */
        r = cache_ok ? 0 : -CZ_EBUSY;
    } else if (!cache_ok || now - cache_ms >= CACHE_MS) {
        r = refresh();
        cache_ok = r == 0;
        cache_ms = now;
    }
    if (cache_ok && out)
        *out = cache;
    cz_mutex_unlock(&bq_lock);
    return cache_ok ? 0 : (r ? r : -CZ_EIO);
}

static int bq_info(cz_battery_info_t *out) { return get_cached(out); }

static int bq_get(cz_battery_t *b)
{
    cz_battery_info_t i;
    int r = get_cached(&i);
    if (r) {
        b->percent = -1;
        b->millivolts = -1;
        b->charging = false;
        b->external_power = false;
        return r;
    }
    b->percent = i.percent;
    b->millivolts = i.millivolts;
    b->charging = i.charging;
    b->external_power = i.external_power;
    return 0;
}

static const cz_battery_ops_t bq_ops = { .get = bq_get };

/* ---- data memory configuration (bq27220_cfg.c) ----------------------------- */
static int bus_wr(void *ctx, const u8 *buf, size_t len) { (void)ctx; return board_i2c_wr(BQ_ADDR, buf, len); }
static int bus_rd(void *ctx, u8 reg, u8 *buf, size_t len) { (void)ctx; return board_i2c_rd(BQ_ADDR, reg, buf, len); }
static void bus_sleep(void *ctx, unsigned ms) { (void)ctx; cz_sleep_ms(ms); }
static void bus_log(void *ctx, const char *msg) { (void)ctx; CZ_LOGI("battery", "%s", msg); }
static const bqc_bus_t bq_bus = { .wr = bus_wr, .rd = bus_rd, .sleep_ms = bus_sleep, .log = bus_log };
static cz_mutex_t cfg_lock = CZ_MUTEX_INIT(cfg_lock);

int cz_battery_gauge_configure(bool force)
{
    if (cz_platform() != CZ_PLATFORM_HW || !gauge_present)
        return -CZ_ENODEV;
    cz_mutex_lock(&cfg_lock);
    cz_mutex_lock(&bq_lock);            /* wait for an in-flight refresh */
    cfg_busy = true;
    cfg_state = CZ_BAT_CFG_RUNNING;
    cz_mutex_unlock(&bq_lock);
    int r = bqc_clear_stuck(&bq_bus);
    if (r >= 0)
        r = bqc_configure(&bq_bus, &bqc_cardputer_zero_v5, force);
    cz_mutex_lock(&bq_lock);
    cfg_busy = false;
    cache_ms = 0;                       /* force a fresh reading */
    cache_ok = false;
    cfg_state = r < 0 ? r : r == 0 ? CZ_BAT_CFG_OK : CZ_BAT_CFG_PROGRAMMED;
    cz_mutex_unlock(&bq_lock);
    cz_mutex_unlock(&cfg_lock);
    if (r < 0)
        CZ_LOGW("battery", "bq27220 configuration failed: %d (SoC may be inaccurate)", r);
    get_cached(NULL);
    return r;
}

int cz_battery_gauge_config_state(void) { return cfg_state; }

static void cfg_thread(void *arg)
{
    (void)arg;
    cz_battery_gauge_configure(false);
}

static int board3_gauge_init(void)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        return 0;
    cz_battery_info_t i;
    int r = get_cached(&i);
    if (r) {
        CZ_LOGW("battery", "bq27220 @0x%02x not responding (%d)", BQ_ADDR, r);
        return -CZ_ENODEV;
    }
    gauge_present = true;
    cz_battery_register_backend(&bq_ops);
    cz_battery_register_info(bq_info);
    CZ_LOGI("battery", "bq27220: %d%% %d mV %d mA flags %04x, FCC %d/%d mAh, %d cycles",
            i.percent, i.millivolts, i.current_ma, i.flags, i.full_mah, i.design_mah, i.cycle_count);
    bool stuck = i.full_mah < 0 || i.full_mah > 32767 ||     /* FCC / RC read 0xFFFF */
                 i.remaining_mah < 0 || i.remaining_mah > 32767;
    if ((i.design_mah > 0 && i.design_mah != DESIGN_MAH) || stuck) {
        CZ_LOGW("battery", "gauge design capacity %d mAh (pack is %d mAh)%s: programming it",
                i.design_mah, DESIGN_MAH, stuck ? ", FCC/RC invalid" : "");
        if (!cz_thread_create("bqcfg", cfg_thread, NULL, 0, CZ_PRIO_NORMAL))
            cz_battery_gauge_configure(false);
    } else {
        cfg_state = CZ_BAT_CFG_OK;
    }
    return 0;
}
CZ_INIT(board3_gauge_init, CZ_INIT_BOARD);
