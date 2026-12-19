/* Hardware RNG (bcm2835-rng, 0x3F104000) and PM watchdog (0x3F100000). */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <string.h>
#include "soc_priv.h"

/* ---- RNG ------------------------------------------------------------------ */
#define RNG_BASE    SOC_PERIPH(0x104000)
#define RNG_CTRL    (RNG_BASE + 0x00)
#define RNG_STATUS  (RNG_BASE + 0x04)
#define RNG_DATA    (RNG_BASE + 0x08)
#define RNG_RBGEN   1u
#define RNG_WARMUP  0x40000u    /* discard the first 256K bits after enable */

static bool rng_on;

static void rng_enable(void)
{
    if (rng_on)
        return;
    if (!(soc_rd(RNG_CTRL) & RNG_RBGEN)) {
        soc_wr(RNG_STATUS, RNG_WARMUP);
        soc_wr(RNG_CTRL, RNG_RBGEN);
    }
    rng_on = true;
}

/* Never sleeps or waits: returns what the FIFO holds right now (short read,
 * possibly 0 bytes during the warm-up after power on).  [IRQ-safe] */
int cz_hwrng_read(void *buf, size_t len)
{
    if (!buf && len)
        return -CZ_EINVAL;
    rng_enable();
    u8 *p = buf;
    size_t done = 0;
    while (done < len) {
        u32 avail = soc_rd(RNG_STATUS) >> 24;
        if (!avail)
            break;
        while (avail-- && done < len) {
            u32 w = soc_rd(RNG_DATA);
            size_t n = len - done < 4 ? len - done : 4;
            memcpy(p + done, &w, n);
            done += n;
        }
    }
    return (int)done;
}

int cz_hwrng_read_full(void *buf, size_t len, int timeout_ms)
{
    if (!buf && len)
        return -CZ_EINVAL;
    u8 *p = buf;
    size_t done = 0;
    u64 dl = timeout_ms < 0 ? ~0ULL : cz_time_us() + (u64)timeout_ms * 1000u;
    bool can_sleep = !cz_in_irq() && cz_thread_self();
    while (done < len) {
        int n = cz_hwrng_read(p + done, len - done);
        if (n > 0) {
            done += (size_t)n;
            continue;
        }
        if (cz_time_us() >= dl)
            return -CZ_ETIMEDOUT;
        if (can_sleep)
            cz_sleep_us(100);
        else
            cz_delay_us(5);
    }
    return (int)done;
}

/* Start the generator early so its warm-up is over when the CSPRNG seeds. */
static int rng_init(void)
{
    rng_enable();
    return 0;
}
CZ_INIT(rng_init, CZ_INIT_BUS);

/* ---- PM watchdog ------------------------------------------------------------ */
#define PM_BASE        SOC_PERIPH(0x100000)
#define PM_RSTC        (PM_BASE + 0x1C)
#define PM_RSTS        (PM_BASE + 0x20)
#define PM_WDOG        (PM_BASE + 0x24)
#define PM_PASSWORD    0x5A000000u
#define PM_RSTC_WRCFG_CLR        0xFFFFFFCFu
#define PM_RSTC_WRCFG_FULL_RESET 0x00000020u
#define PM_RSTC_RESET            0x00000102u
#define PM_RSTS_PARTITION_CLR    0xFFFFFAAAu
#define PM_WDOG_TICKS_PER_MS     65u          /* 65536 Hz (16 us ticks) */
#define PM_WDOG_MAX              0xFFFFFu

static CZ_NORETURN void soc_restart(u32 partition)
{
    cz_irq_save();                           /* never restored */
    u32 v = soc_rd(PM_RSTS) & PM_RSTS_PARTITION_CLR & 0x00FFFFFFu;
    soc_wr(PM_RSTS, PM_PASSWORD | v | soc_rsts_partition(partition));
    soc_wr(PM_WDOG, PM_PASSWORD | 10);       /* ~150 us */
    v = soc_rd(PM_RSTC) & PM_RSTC_WRCFG_CLR & 0x00FFFFFFu;
    soc_wr(PM_RSTC, PM_PASSWORD | v | PM_RSTC_WRCFG_FULL_RESET);
    for (;;)
        __asm__ volatile("wfi");
}

void cz_watchdog_reboot(void)
{
    CZ_LOGI("soc", "watchdog reboot");
    soc_restart(0);
}

void cz_watchdog_poweroff(void)
{
    /* partition 63 = "halt": the firmware stays off (low power) after the
     * reset until the power button / power cycle (Linux bcm2835_wdt). */
    CZ_LOGI("soc", "watchdog power off (halt partition)");
    soc_restart(63);
}

static u32 wdog_last;

int cz_watchdog_start(u32 timeout_ms)
{
    u32 ticks = timeout_ms * PM_WDOG_TICKS_PER_MS + timeout_ms * 536u / 1000u;
    if (!timeout_ms || ticks > PM_WDOG_MAX)
        return -CZ_EINVAL;
    cz_irqflags_t f = cz_irq_save();
    soc_wr(PM_WDOG, PM_PASSWORD | (ticks & PM_WDOG_MAX));
    u32 v = soc_rd(PM_RSTC) & PM_RSTC_WRCFG_CLR & 0x00FFFFFFu;
    soc_wr(PM_RSTC, PM_PASSWORD | v | PM_RSTC_WRCFG_FULL_RESET);
    wdog_last = ticks;
    cz_irq_restore(f);
    return 0;
}

void cz_watchdog_kick(void)
{
    if (wdog_last)
        soc_wr(PM_WDOG, PM_PASSWORD | wdog_last);
}

void cz_watchdog_stop(void)
{
    soc_wr(PM_RSTC, PM_PASSWORD | PM_RSTC_RESET);
    wdog_last = 0;
}
