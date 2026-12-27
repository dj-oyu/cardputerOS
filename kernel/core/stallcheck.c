/* Stall check: a debug aid for hangs that leave nothing behind, built only
 * with -D CZ_STALLCHECK (it fires a FIQ every second, also while idle).
 *
 * The non-secure physical timer (CNTP, the kernel uses CNTV) raises a FIQ
 * every second (BCM2836 local controller, LOCAL_TIMER_CTL0 bit 5).  In these
 * builds cz_irq_save() masks IRQs only, so the FIQ also arrives inside
 * critical sections and between the handlers of an IRQ storm; it cannot
 * arrive inside an IRQ handler (exception entry masks FIQs).
 *
 * Progress = the scheduler was entered (cz__sched_entries) or the CPU idled
 * (cz_idle_time_us).  Without either for STALL_S seconds the FIQ handler
 * writes what was running to a record in .noinit (PC, LR, frame-pointer
 * backtrace, SPSR, thread, the IRQs of the last second), cleans it to RAM
 * and resets the SoC with the PM watchdog.  The record survives the reset
 * (.noinit is neither loaded nor cleared); the next boot logs it as
 * "stall:" lines and clears it.  On hardware the FIQ also re-arms the PM
 * watchdog (15 s), so a hang inside an IRQ handler resets the device too,
 * without a record.  Read the addresses with tools/symbolize.py.       */
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../arch/arch.h"

#ifdef CZ_STALLCHECK

#define STALL_S        4
#define ARM_DELAY_MS   10000              /* boot first */
#define LOCAL_TIMER_CTL0 (CZ_LOCAL_BASE + 0x40)
#define CTL_CNTPNS_FIQ (1u << 5)

#define PM_BASE        (CZ_PERIPH_BASE + 0x100000)
#define PM_RSTC        (PM_BASE + 0x1C)
#define PM_WDOG        (PM_BASE + 0x24)
#define PM_PASSWORD    0x5A000000u
#define PM_RSTC_WRCFG_CLR        0xFFFFFFCFu
#define PM_RSTC_WRCFG_FULL_RESET 0x00000020u
#define WDOG_TICKS     (15u * 65536u)     /* 15 s at 65536 Hz */

#define REC_MAGIC      0x4C4C5453u        /* "STLL" */
#define NBT            12
#define NTOP           6

typedef struct {
    u32  magic, size;
    char build[17];
    char thread[23];
    u64  uptime_ms;
    u32  stalled_s;
    u32  irq_total;                     /* IRQs in the last second  */
    u64  elr, spsr, lr, fp, sp;
    u64  bt[NBT];
    u16  top_irq[NTOP];
    u32  top_n[NTOP];
    u64  switches;
    char extra[200];                    /* drivers' state (cz__stall_dump_*) */
    u32  sum;
} rec_t;

static rec_t rec __attribute__((section(".noinit"), aligned(64)));

extern volatile u64 cz__sched_entries;
/* optional driver state for the record (FIQ context: read registers, no locks) */
extern int cz__stall_dump_i2c(char *buf, size_t n) __attribute__((weak));
extern const char cz_build_id_marker[] __attribute__((weak));

static u64 period;
static u64 last_entries, last_idle;
static u32 same;
static u32 prev[CZ_IRQ_MAX];
static bool armed;
static cz_timer_t arm_timer;

static u32 rec_sum(const rec_t *r)
{
    const u8 *p = (const u8 *)r;
    u32 h = 2166136261u;
    for (size_t i = 0; i < offsetof(rec_t, sum); i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static void cntp_arm(void)
{
    __asm__ volatile("msr cntp_tval_el0, %0\n msr cntp_ctl_el0, %1\n isb" :: "r"(period), "r"(1ull));
}

static void wdog_kick(void)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        return;
    mmio_write32(PM_WDOG, PM_PASSWORD | WDOG_TICKS);
    u32 v = mmio_read32(PM_RSTC) & PM_RSTC_WRCFG_CLR & 0x00FFFFFFu;
    mmio_write32(PM_RSTC, PM_PASSWORD | v | PM_RSTC_WRCFG_FULL_RESET);
}

static void snapshot(void)
{
    for (int i = 0; i < CZ_IRQ_MAX; i++)
        prev[i] = cz_irq_count(i);
}

static CZ_NORETURN void record_and_reset(const struct cz_regs *r)
{
    memset(&rec, 0, sizeof(rec));
    rec.magic = REC_MAGIC;
    rec.size = sizeof(rec);
    const char *b = cz_build_id_marker ? cz_build_id_marker + 10 : "";
    strlcpy(rec.build, b, sizeof(rec.build));
    cz_thread_t *t = cz_thread_self();
    strlcpy(rec.thread, t ? cz_thread_name(t) : "?", sizeof(rec.thread));
    rec.uptime_ms = cz_time_ms();
    rec.stalled_s = same;
    rec.elr = r->elr;
    rec.spsr = r->spsr;
    rec.lr = r->x[30];
    rec.fp = r->x[29];
    rec.sp = r->sp_el0;
    const u64 *fp = (const u64 *)r->x[29];
    for (int i = 0; i < NBT && ((u64)fp & 7) == 0 && (u64)fp >= 0x1000 && (u64)fp < 0x1FFFFFF0ULL; i++) {
        rec.bt[i] = fp[1];
        fp = (const u64 *)fp[0];
    }
    for (int i = 0; i < CZ_IRQ_MAX; i++) {
        u32 d = cz_irq_count(i) - prev[i];
        rec.irq_total += d;
        for (int k = 0; k < NTOP; k++) {
            if (d > rec.top_n[k]) {
                memmove(&rec.top_n[k + 1], &rec.top_n[k], (NTOP - 1 - k) * sizeof(rec.top_n[0]));
                memmove(&rec.top_irq[k + 1], &rec.top_irq[k], (NTOP - 1 - k) * sizeof(rec.top_irq[0]));
                rec.top_n[k] = d;
                rec.top_irq[k] = (u16)i;
                break;
            }
        }
    }
    rec.switches = cz_ctx_switches();
    if (cz__stall_dump_i2c)
        cz__stall_dump_i2c(rec.extra, sizeof(rec.extra));
    rec.sum = rec_sum(&rec);
    cz_dcache_clean(&rec, sizeof(rec));
    __asm__ volatile("dsb sy" ::: "memory");
    if (cz_platform() == CZ_PLATFORM_HW) {
        mmio_write32(PM_WDOG, PM_PASSWORD | 10);        /* ~150 us */
        u32 v = mmio_read32(PM_RSTC) & PM_RSTC_WRCFG_CLR & 0x00FFFFFFu;
        mmio_write32(PM_RSTC, PM_PASSWORD | v | PM_RSTC_WRCFG_FULL_RESET);
        for (;;)
            __asm__ volatile("wfi");
    }
    cz_panic("stall: no scheduling for %u s in thread '%s' at PC=%llx LR=%llx", same, rec.thread,
             (unsigned long long)rec.elr, (unsigned long long)rec.lr);
}

void cz__stallcheck_fiq(struct cz_regs *r)
{
    u64 ctl;
    __asm__ volatile("mrs %0, cntp_ctl_el0" : "=r"(ctl));
    if (!(ctl & 4))                         /* ISTATUS: not ours */
        return;
    cntp_arm();
    u64 e = cz__sched_entries, idle = cz_idle_time_us();
    if (e != last_entries || idle != last_idle) {
        last_entries = e;
        last_idle = idle;
        same = 0;
        snapshot();
        wdog_kick();
        return;
    }
    if (++same < STALL_S) {
        snapshot();                         /* the record shows the last second */
        wdog_kick();
        return;
    }
    record_and_reset(r);
}

static void arm(cz_timer_t *t, void *arg)
{
    (void)t;
    (void)arg;
    u64 frq;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    period = frq;
    last_entries = cz__sched_entries;
    last_idle = cz_idle_time_us();
    snapshot();
    wdog_kick();
    cntp_arm();
    mmio_set32(LOCAL_TIMER_CTL0, CTL_CNTPNS_FIQ);
    armed = true;
}

bool cz_stallcheck_armed(void) { return armed; }

static int stallcheck_init(void)
{
    if (rec.magic == REC_MAGIC && rec.size == sizeof(rec) && rec.sum == rec_sum(&rec)) {
        rec.build[sizeof(rec.build) - 1] = 0;
        rec.thread[sizeof(rec.thread) - 1] = 0;
        CZ_LOGE("stall", "previous boot (build %s) hung at %llu.%03llu s: no scheduling for %u s in thread '%s'",
                rec.build, (unsigned long long)(rec.uptime_ms / 1000), (unsigned long long)(rec.uptime_ms % 1000),
                rec.stalled_s, rec.thread);
        CZ_LOGE("stall", "PC=%llx LR=%llx FP=%llx SP=%llx SPSR=%llx (IRQs %s)", (unsigned long long)rec.elr,
                (unsigned long long)rec.lr, (unsigned long long)rec.fp, (unsigned long long)rec.sp,
                (unsigned long long)rec.spsr, (rec.spsr & (1u << 7)) ? "masked" : "on");
        char line[256];
        int n = snprintf(line, sizeof(line), "backtrace:");
        for (int i = 0; i < NBT && rec.bt[i] && n < (int)sizeof(line) - 20; i++)
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %llx", (unsigned long long)rec.bt[i]);
        CZ_LOGE("stall", "%s", line);
        n = snprintf(line, sizeof(line), "IRQs in the last second: %u", rec.irq_total);
        for (int k = 0; k < NTOP && rec.top_n[k] && n < (int)sizeof(line) - 20; k++)
            n += snprintf(line + n, sizeof(line) - (size_t)n, "%s irq %u x%u", k ? "," : ":", rec.top_irq[k],
                          rec.top_n[k]);
        CZ_LOGE("stall", "%s; %llu context switches", line, (unsigned long long)rec.switches);
        rec.extra[sizeof(rec.extra) - 1] = 0;
        if (rec.extra[0])
            CZ_LOGE("stall", "%s", rec.extra);
    }
    memset(&rec, 0, sizeof(rec));
    cz_dcache_clean(&rec, sizeof(rec));
    /* FIQs on, from a thread: DAIF is CPU state that cooperative switches keep
     * and every eret restores (done in the timer IRQ, eret would mask it again) */
    __asm__ volatile("msr daifclr, #1" ::: "memory");
    cz_timer_start(&arm_timer, ARM_DELAY_MS, 0, arm, NULL);
    CZ_LOGI("stall", "stall check: FIQ every second from %u s, reset after %u s without scheduling",
            ARM_DELAY_MS / 1000, STALL_S);
    return 0;
}
CZ_INIT(stallcheck_init, CZ_INIT_CORE);

#else
typedef int cz__stallcheck_off;   /* not an empty translation unit */
#endif /* CZ_STALLCHECK */
