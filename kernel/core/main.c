/* Kernel entry (C). */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/pv.h>
#include <string.h>
#include "../arch/arch.h"

const char cz_version_string[] = "CardputerOS 0.2.2 (" __DATE__ " " __TIME__ ")";

extern const cz_initcall_t __initcall_start[], __initcall_end[];

static const char *platform_name(void)
{
    switch (cz_platform()) {
    case CZ_PLATFORM_HW: return "Cardputer Zero (hardware)";
    case CZ_PLATFORM_EMU: return "QEMU raspi3ap + CardputerZero emulator bridge";
    case CZ_PLATFORM_QEMU: return "QEMU raspi3ap (headless)";
    default: return "unknown";
    }
}

static void run_initcalls(void)
{
    for (u32 level = CZ_INIT_EARLY; level <= CZ_INIT_APP; level++) {
        for (const cz_initcall_t *c = __initcall_start; c < __initcall_end; c++) {
            if (c->level != level)
                continue;
            u64 t0 = cz_time_us();
            int r = c->fn();
            u64 dt = cz_time_us() - t0;
            if (r < 0)
                CZ_LOGW("init", "%s failed: %d", c->name, r);
            else
                CZ_LOGD("init", "%s ok (%llu us)", c->name, (unsigned long long)dt);
        }
    }
}

/* _start leaves this to us: with the caches off every store goes to RAM by
 * itself.  Nothing may use .bss before this ran (cz_mmu_init() does not: its
 * tables are in .pagetables).  The zeros are written back and the lines
 * dropped, so RAM and caches are as after a clear with the caches off:
 * drivers that only invalidate a buffer after DMA find no dirty line in it. */
static void clear_bss(void)
{
    extern u8 __bss_start[], __bss_end[];
    size_t n = (size_t)(__bss_end - __bss_start);
    memset(__bss_start, 0, n);
    cz_dcache_clean_invalidate(__bss_start, n);
}

static unsigned ticks_us(u64 from, u64 to)
{
    return (unsigned)((to - from) * 1000000u / cz_read_cntfrq());
}

/* t_start: the counter at _start (boot.S) */
void cz_kernel_main(u64 dtb, u64 t_start)
{
    extern u8 __bss_start[], __bss_end[];
    cz_mmu_init();
    u64 t_mmu = cz_read_cntvct();
    clear_bss();
    u64 t_bss = cz_read_cntvct();
    cz_platform_detect();       /* board revision, ARM RAM size (mailbox) */
    cz_mmu_apply_layout();
    u64 t_plat = cz_read_cntvct();
    cz_time_init();             /* CNTFRQ (firmware armstub: 19.2 MHz); cz_delay_us() works from here */
    cz_console_init();          /* polled until cz_console_irq_init() */
    cz_log_init();
    cz_printk("\n\n%s\nplatform: %s\n", cz_version_string, platform_name());
    u64 t_con = cz_read_cntvct();
    cz_dtb_scan(dtb);           /* before the heap may overwrite the DTB */
    cz_heap_init();
    cz_irq_init();
    cz_sched_init();
    cz_timer_hw_init();         /* CNTV interrupt for the tickless scheduler */
    cz_console_irq_init();      /* UART RX/TX interrupts */
    __asm__ volatile("msr daifclr, #2");
    cz_guard_init();            /* FIQ timer: threads that never yield */
    cz_timers_init();
    if (cz_pv_present())
        cz_pv_early_init();
    cz_dtb_feed_entropy();
    /* debug level: in dmesg and boot.log, not on the (slow) UART */
    CZ_LOGD("kernel", "early boot: _start at %u us, mmu %u, bss %u (%u KiB), platform %u, console %u, core %u us",
            ticks_us(0, t_start), ticks_us(t_start, t_mmu), ticks_us(t_mmu, t_bss),
            (unsigned)((__bss_end - __bss_start) >> 10), ticks_us(t_bss, t_plat), ticks_us(t_plat, t_con),
            ticks_us(t_con, cz_read_cntvct()));
    {
        cz_mem_layout_t ml;
        cz_mem_layout(&ml);
        CZ_LOGI("kernel", "RAM %u MiB, heap %u MiB, DMA pool %u MiB%s",
                (unsigned)(ml.ram_size >> 20),
                (unsigned)(((ml.heap_end - ml.heap_start) + (ml.heap2_end - ml.heap2_start)) >> 20),
                (unsigned)((ml.dma_end - ml.dma_start) >> 20), ml.pv_start ? ", PV window" : "");
    }

    run_initcalls();
    CZ_LOGI("kernel", "boot complete in %llu ms", (unsigned long long)cz_time_ms());

    /* The init thread is done; everything else runs in threads created by
     * the init calls.  Exiting lets the scheduler idle (WFI) when nothing runs. */
    cz_thread_exit();
}

/* Weak hooks other modules may override. */
CZ_WEAK void cz_pv_early_init(void) {}
CZ_WEAK void cz__panic_hook(const char *msg)
{
    if (cz_pv_present()) {
        volatile struct czpv_header *h = (volatile struct czpv_header *)(uintptr_t)CZPV_PHYS_BASE;
        h->guest_state = CZPV_STATE_PANIC;
    }
}
