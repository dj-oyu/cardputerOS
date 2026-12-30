/* Private arch definitions shared by kernel/arch, kernel/core, kernel/mm
 * and drivers/pv.  Not a public API. */
#pragma once
#include <cz/types.h>

struct cz_regs {
    u64 x[31];
    u64 sp_el0;
    u64 elr;
    u64 spsr;
    u64 esr;
    u64 far;
};

struct cz_ctx {
    u64 x19_x30[12];
    u64 sp;
    u64 d8_d15[8];
};

void cz_arch_switch(struct cz_ctx *from, struct cz_ctx *to);
void cz_arch_thread_start(void);
void cz_mmu_init(void);
const u64 *cz_mmu_kernel_l1(void);           /* entries 0 and 1 go into every user space (uspace.c) */
/* Apply the RAM layout found by cz_platform_detect(): on hardware map the RAM
 * above the DMA pool cacheable (extra heap); unmap 0x20000000-0x3F000000
 * (no RAM there) so wild pointers fault. */
void cz_mmu_apply_layout(void);
/* Start the parked cores 1-3 at entry: writes the firmware's spin table (page 0). */
void cz_mmu_release_cores(uintptr_t table, u64 entry);
void cz_irq_dispatch(void);
void cz_fiq_dispatch(struct cz_regs *r);
void cz_exception_fatal(struct cz_regs *r, int kind);

/* kernel/core internal */
void cz_console_init(void);
void cz_console_irq_init(void);      /* after cz_irq_init + scheduler */
void cz_console_panic_mode(void);    /* switch to polled output, flush ring */
void cz_console_pv_init(void);       /* mirror console to the PV console rings */
void cz_console_pv_poll(void);       /* PV h2g console bytes -> RX ring */
void cz_time_init(void);             /* counter frequency (before anything uses time) */
void cz_timer_hw_init(void);         /* CNTV IRQ registration */
void cz_timer_hw_set_deadline(u64 deadline_us);   /* ~0 = none; IRQs masked */
void cz_sched_init(void);
void cz_sched_timer_expired(void);   /* IRQs masked */
void cz_sched_timer_irq(void);       /* CNTV IRQ: count + expire */
void cz_heap_init(void);
void cz_irq_init(void);
void cz_platform_detect(void);
void cz_timers_init(void);
void cz_log_init(void);
void cz_pv_early_init(void);
int  cz_early_mbox_call(u32 *buf);
u32  cz_irq_spurious(void);
void cz_console_stats(u32 *rx_overruns, u32 *tx_dropped);
/* firmware DTB: copy /chosen rng-seed/kaslr-seed (before the heap exists),
 * feed them to the CSPRNG later (kernel/core/dtb.c) */
void cz_dtb_scan(u64 dtb);
void cz_dtb_feed_entropy(void);
/* RAM size reported by the firmware (0 if the mailbox failed). */
uintptr_t cz_arm_ram_size(void);
/* Guard against code that never yields (kernel/core/guard.c, sched.c) */
extern volatile u32 cz__progress;             /* cz_yield() and scheduler entries */
void cz_guard_init(void);
void cz__guard_arm(u32 ms);                   /* the next check in ms (IRQs masked) */
void cz__guard_off(void);                     /* the CPU goes idle */
void cz__guard_fiq(struct cz_regs *r);
bool cz__thread_is_hog(void);                 /* the current thread is an app that does not yield */
void cz__thread_far(bool on);                  /* a worker computes for the current thread, which waits (away.c) */
void cz_dump_regs(const struct cz_regs *r);   /* exceptions.c */
/* Worker cores (kernel/core/smp.c).  smp_panic and smp_fault return on core 0
 * and never on a worker, where core 0 panics instead. */
void cz__smp_panic(const char *fmt, __builtin_va_list ap);
void cz__smp_fault(const struct cz_regs *r, const char *what);
void cz__smp_stop(void);
void cz__core0_only(const char *what);        /* panics on a worker core */
/* The only lock that workers may take: for a few instructions, and IRQs are masked meanwhile.  Core 0 does not wait for a
 * core that has stopped with a fault. */
cz_irqflags_t cz__irq_save_worker(void);     /* cz_irq_save() for code that knows about the other cores */
cz_irqflags_t cz__spin_lock(u32 *word);
void cz__spin_unlock(u32 *word, cz_irqflags_t f);
/* panic screen (kernel/core/panic.c) */
void cz__panic_screen(const char *msg, const char *thread);
int  cz__display_panic_flush(const u16 *fb);   /* kernel/hal */
/* Boot stacks (linker): 4 x 64 KiB.  Layout from __stack_bottom:
 *   +0x00000..+0x1E000  worker cores 1-3 (smp_layout.h)
 *   +0x20000..+0x30000  boot ("init") thread stack (SP_EL0)
 *   +0x30000..+0x40000  exception stack (SP_EL1)                         */
#define CZ_BOOT_STACK_OFF   0x20000u
#define CZ_EXC_STACK_OFF    0x30000u
#define CZ_BOOT_STACK_SIZE  0x10000u

static inline u64 cz_read_mpidr(void) {
    u64 v;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(v));
    return v;
}
static inline u64 cz_read_cntvct(void) {
    u64 v;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
    return v;
}
static inline u64 cz_read_cntfrq(void) {
    u64 v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}
static inline u64 cz_read_daif(void) {
    u64 v;
    __asm__ volatile("mrs %0, daif" : "=r"(v));
    return v;
}
/* saturating "now + delta" */
static inline u64 cz_deadline_add(u64 now, u64 delta) {
    u64 d = now + delta;
    return d < now ? ~0ULL - 1 : d;
}
