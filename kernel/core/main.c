/* Kernel entry (C). */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/pv.h>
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

void cz_kernel_main(u64 dtb)
{
    cz_mmu_init();
    cz_platform_detect();       /* board revision, ARM RAM size (mailbox) */
    cz_mmu_apply_layout();
    cz_time_init();             /* CNTFRQ (firmware armstub: 19.2 MHz); cz_delay_us() works from here */
    cz_console_init();          /* polled until cz_console_irq_init() */
    cz_log_init();
    cz_printk("\n\n%s\nplatform: %s\n", cz_version_string, platform_name());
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
