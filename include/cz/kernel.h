/* CardputerOS kernel API.
 *
 * Execution model (IMPORTANT for every module):
 *   - The kernel and all threads run on core 0.  Cores 1-3 only compute: cz/smp.h
 *     (items, one function), cz/away.h (long ones), and ELF apps between two system calls.
 *   - Threads are COOPERATIVE: a thread runs until it blocks (sleep, wait,
 *     mutex, I/O) or calls cz_yield().  Long computations (decoders, crypto)
 *     must call cz_yield() every few milliseconds.
 *   - Because there is no preemption, thread code needs no locks against other
 *     threads except across blocking calls (use cz_mutex_t for that).
 *   - IRQ handlers run with interrupts masked, must be short, and may only
 *     call the functions marked [IRQ-safe] below (typically cz_waitq_wake*,
 *     cz_sem_post, ring buffer pushes).
 *   - The idle thread executes WFI; with no runnable thread the CPU sleeps
 *     until the next timer deadline or interrupt (tickless).
 */
#pragma once
#include <cz/types.h>

/* ======================= init calls ====================================== */
/* Levels run in order during boot, all from the boot thread (threads, timers,
 * heap and IRQs are already up when level CZ_INIT_CORE starts).            */
enum {
    CZ_INIT_EARLY   = 0,  /* arch / platform detection (before heap!)    */
    CZ_INIT_CORE    = 1,  /* core kernel services                       */
    CZ_INIT_BUS     = 2,  /* mailbox, gpio, i2c, spi, dma               */
    CZ_INIT_BOARD   = 3,  /* io expander, rtc, power rails              */
    CZ_INIT_DRIVER  = 4,  /* display, keyboard, audio, sd card          */
    CZ_INIT_FS      = 5,  /* filesystems / mounts                       */
    CZ_INIT_NET     = 6,  /* network stack, wifi, bt                    */
    CZ_INIT_SERVICE = 7,  /* sshd, player, power manager, settings      */
    CZ_INIT_APP     = 8,  /* UI / launcher (last)                       */
};
typedef int (*cz_initcall_fn)(void);
typedef struct {
    cz_initcall_fn fn;
    const char    *name;
    u32            level;
} cz_initcall_t;
#define CZ__STR2(x) #x
#define CZ__STR(x) CZ__STR2(x)
#define CZ_INIT(fn, level)                                                         \
    static const cz_initcall_t __cz_init_##fn                                      \
        __attribute__((used, section(".cz_initcall." CZ__STR(level) "." #fn))) = \
            { fn, #fn, level }

/* ======================= logging ========================================= */
enum { CZ_LOG_ERR = 0, CZ_LOG_WARN = 1, CZ_LOG_INFO = 2, CZ_LOG_DEBUG = 3 };
void cz_log(int level, const char *tag, const char *fmt, ...) CZ_PRINTF(3, 4);
#define CZ_LOGE(tag, ...) cz_log(CZ_LOG_ERR, tag, __VA_ARGS__)
#define CZ_LOGW(tag, ...) cz_log(CZ_LOG_WARN, tag, __VA_ARGS__)
#define CZ_LOGI(tag, ...) cz_log(CZ_LOG_INFO, tag, __VA_ARGS__)
#define CZ_LOGD(tag, ...) cz_log(CZ_LOG_DEBUG, tag, __VA_ARGS__)
void cz_log_set_level(int level);
/* Kernel log ring (dmesg). Copies up to len bytes of the most recent log. */
size_t cz_log_read(char *buf, size_t len);
/* Incremental read: copies up to len log bytes starting at the absolute
 * offset *pos (bytes logged since boot) and advances *pos.  If *pos already
 * left the ring, *lost (optional) gets the number of bytes skipped. */
size_t cz_log_read_from(u64 *pos, char *buf, size_t len, u64 *lost);
/* Raw console output (UART). [IRQ-safe]
 * Console = mini UART (GPIO14/15) on hardware, PL011 UART0 in QEMU/emulator
 * (QEMU -serial stdio; czrun "serial <text>").  Output goes through a 16 KiB
 * TX ring drained by the UART TX interrupt, so writers normally never wait.
 * If the ring is full, cz_console_write() called from a thread with IRQs
 * enabled BLOCKS (yields) until space frees up (stream semantics, e.g. the
 * serial shell); from IRQ context / IRQs masked it busy-polls the UART.
 * Log messages (cz_log) never block or yield: they are dropped from the
 * console (still kept in the dmesg ring) when the TX ring is full.
 * '\n' is sent as "\r\n".  After a panic everything is polled.          */
void cz_console_putc(char c);
void cz_console_write(const char *s, size_t n);
int  cz_console_getc(void);          /* -1 if nothing available, non-blocking */
int  cz_printk(const char *fmt, ...) CZ_PRINTF(1, 2);   /* direct to console */
/* Read received console bytes (IRQ-driven 4 KiB RX ring; raw bytes, Enter
 * arrives as '\r').  Waits up to timeout_ms (-1 forever, 0 poll) for at least
 * one byte, then returns everything available up to n bytes.
 * Returns the number of bytes read (>0), 0 on timeout, <0 on error.       */
int  cz_console_read(char *buf, size_t n, int timeout_ms);
size_t cz_console_rx_avail(void);    /* bytes waiting in the RX ring */
/* Wait until the TX ring has been handed to the UART (e.g. before reboot). */
void cz_console_flush(int timeout_ms);

CZ_NORETURN void cz_panic(const char *fmt, ...) CZ_PRINTF(1, 2);
#define CZ_ASSERT(x) do { if (CZ_UNLIKELY(!(x))) cz_panic("assert %s at %s:%d", #x, __FILE__, __LINE__); } while (0)

/* ======================= time ============================================ */
u64  cz_time_us(void);                /* monotonic since boot [IRQ-safe] */
u64  cz_time_ms(void);                /* [IRQ-safe] */
void cz_delay_us(u32 us);             /* busy wait [IRQ-safe] */
void cz_delay_ms(u32 ms);             /* busy wait — prefer cz_sleep_ms */
/* wall clock (seconds since 1970, UTC). Backed by RTC / host time. */
i64  cz_wallclock(void);
void cz_wallclock_set(i64 unix_seconds);
/* The same clock in microseconds.  Its sub-second part lets a clock that shows
 * seconds change exactly on the second; cz_wallclock_set_us keeps it (SNTP). */
i64  cz_wallclock_us(void);
void cz_wallclock_set_us(i64 unix_us);

/* ======================= threads ========================================= */
typedef struct cz_thread cz_thread_t;
typedef void (*cz_thread_fn)(void *arg);
enum { CZ_PRIO_LOW = 0, CZ_PRIO_NORMAL = 1, CZ_PRIO_HIGH = 2, CZ_PRIO_REALTIME = 3 };
#define CZ_STACK_DEFAULT (32 * 1024)

/* Create and start a thread (runs when the creator blocks or yields).
 * stack_size 0 = CZ_STACK_DEFAULT, minimum 2 KiB. Returns NULL on OOM. */
cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack_size, int prio);
cz_thread_t *cz_thread_self(void);
/* Borrowed runtime context of the calling thread. Not inherited. The
 * caller must restore the previous value before leaving its scope. */
void *cz_thread_context(void);
void *cz_thread_swap_context(void *next);
const char  *cz_thread_name(cz_thread_t *t);
void cz_yield(void);
/* True for higher priority work or an overdue lower queue (16 ms,
 * never ahead of REALTIME). No IRQ masking. This hint is
 * meant for loops that run long without blocking (interpreter hooks), to
 * call cz_yield() at once instead of after their time slice, so that a
 * LOW background job does not delay the foreground by a whole slice. */
bool cz_should_yield(void);
void cz_sleep_ms(u32 ms);
void cz_sleep_us(u64 us);
CZ_NORETURN void cz_thread_exit(void);
/* Change a thread's base priority (thread context).  A ready thread moves to
 * its new queue; it does not run before the caller blocks or yields.  The
 * effective priority can be higher while the thread holds a mutex that a
 * higher-priority thread waits for (priority inheritance, see cz_mutex_t). */
void cz_thread_set_prio(cz_thread_t *t, int prio);
int  cz_thread_get_prio(cz_thread_t *t);        /* effective priority */
/* Wait until thread t finishes (returns immediately if already finished).
 * Threads are reaped automatically after they exit; the last 32 exited
 * thread handles stay reserved so a late join cannot hit a reused handle.
 * Every thread stack has a canary at its bottom, checked on each context
 * switch: an overflow panics with "stack overflow in thread '<name>'".   */
void cz_thread_join(cz_thread_t *t);

/* Per-thread pointers owned by subsystems (CZ_TLS_UI: the app context of
 * an app thread, CZ_TLS_GFX: its drawing context).  A new thread starts with its
 * creator's values, so helper threads of an app draw into the app's window.
 * set_local(NULL, ...) sets the caller's own slot. */
enum { CZ_TLS_UI = 0, CZ_TLS_GFX = 1, CZ_TLS_SLOTS = 2 };
void *cz_thread_local(int slot);
void  cz_thread_set_local(cz_thread_t *t, int slot, void *v);
/* Every thread whose slot holds old gets v instead (a drawing context that
 * goes away, and the threads that inherited it); returns how many. */
int   cz_thread_local_replace(int slot, void *old, void *v);

/* Run fn(arg) in the calling thread but on another stack (stack_top = one
 * past its highest byte; rounded down to 16 bytes).  For code that needs a
 * deep stack now and then (FreeType's rasteriser) without giving every
 * thread one.  fn must not block or yield: another thread could then take
 * the same stack.  Interrupts run on their own stack (SP_EL1). */
void  cz_call_on_stack(void (*fn)(void *), void *arg, void *stack_top);

/* ---- threads that run an ELF app at EL0 (services/elf) ----
 * Kernel code runs until it blocks or yields.  A thread that runs an app at
 * EL0 (cz/uspace.h) may be stopped anywhere there: it calls user_resched
 * before it goes back to EL0, where threads of a higher priority run first and
 * an app that has not waited for ~100 ms shares the CPU at the lowest priority.
 *
 * set_user marks the calling thread (NULL: no longer) with its owner's data.
 * abort asks for the end of such a thread: user_resched then returns false, and
 * a wait between set_intr(true) and set_intr(false) ends as if it had timed
 * out.  set_intr returns false when the thread is to end.  abort returns false
 * if t is no such thread, or hogs_only and it does not keep the CPU. */
void  cz_thread_set_user(void *user);
void *cz_thread_user(void);
bool  cz_thread_user_resched(void);
bool  cz_thread_set_intr(bool on);
bool  cz_thread_abort(cz_thread_t *t, bool hogs_only);

/* Thread statistics for `ps`/`top`. Returns number filled. */
typedef struct {
    char name[24];
    int  state;            /* 0 running/ready, 1 blocked, 2 sleeping, 3 dead */
    int  prio;
    u64  cpu_us;           /* accumulated run time */
    size_t stack_size, stack_used_max;
    u32  timer_wakes;      /* times the timer woke it (sleeps, wait timeouts) */
    int  pid;              /* process (include/cz/proc.h); 0 = kernel     */
    int  base_prio;        /* prio is the effective (maybe inherited) one */
    uintptr_t timer_wake_pc; /* caller of the sleep / wait the timer ended last (0: none) */
} cz_thread_info_t;
int  cz_thread_list(cz_thread_info_t *out, int max);
u64  cz_idle_time_us(void);   /* total time spent in WFI */

/* ======================= wait queues / sync ============================== */
typedef struct cz_waitq {
    cz_list_t waiters;
} cz_waitq_t;
#define CZ_WAITQ_INIT(name) { CZ_LIST_INIT((name).waiters) }
void cz_waitq_init(cz_waitq_t *wq);
/* Block until woken or timeout (ms, -1 = forever). Returns 0 if woken, -CZ_ETIMEDOUT. */
int  cz_waitq_wait(cz_waitq_t *wq, int timeout_ms);
/* Block until woken or until the absolute deadline cz_time_us() >= deadline_us
 * (~0ULL = forever).  Returns 0 if woken, -CZ_ETIMEDOUT (immediately, without
 * yielding, if the deadline already passed).  To check a condition set by an
 * IRQ handler without losing a wakeup, mask IRQs around check + wait (the
 * wait releases the mask while blocked), or use cz_wait_event().          */
int  cz_waitq_wait_until(cz_waitq_t *wq, u64 deadline_us);
/* Wait until cond is true, re-checking after each wake.  Returns 0 when cond
 * is true, -CZ_ETIMEDOUT after timeout_ms (-1 forever, 0 = just check).
 * cond is evaluated with IRQs masked (so a wake from an IRQ handler between
 * the check and the sleep cannot be lost): it must be short and must not
 * block.  timeout_ms is evaluated once.                                   */
#define cz_wait_event(wq, cond, timeout_ms) ({                                 \
    int __we_to = (timeout_ms), __we_r = 0;                                     \
    u64 __we_dl = __we_to < 0 ? ~0ULL : cz_time_us() + (u64)__we_to * 1000u;   \
    for (;;) {                                                                  \
        cz_irqflags_t __we_f = cz_irq_save();                                   \
        if (cond) { cz_irq_restore(__we_f); break; }                            \
        if (__we_to >= 0 && cz_time_us() >= __we_dl) {                          \
            cz_irq_restore(__we_f); __we_r = -CZ_ETIMEDOUT; break;              \
        }                                                                       \
        cz_waitq_wait_until((wq), __we_dl);                                     \
        cz_irq_restore(__we_f);                                                 \
    }                                                                           \
    __we_r; })
void cz_waitq_wake_one(cz_waitq_t *wq);   /* [IRQ-safe] */
void cz_waitq_wake_all(cz_waitq_t *wq);   /* [IRQ-safe] */

typedef struct {
    cz_thread_t *owner;
    int          depth;
    cz_waitq_t   wq;
    cz_list_t    owned_node;   /* in the owner's list of held mutexes */
} cz_mutex_t;
#define CZ_MUTEX_INIT(name) { NULL, 0, CZ_WAITQ_INIT((name).wq), { NULL, NULL } }
/* Recursive, FIFO hand-off on unlock (no starvation).  A zero-initialised
 * cz_mutex_t / cz_sem_t / cz_waitq_t is valid too.  Thread context only.
 * Priority inheritance: while a thread waits for a mutex, the owner runs at
 * the waiter's priority if that is higher (along a chain of up to 8 owners),
 * so a LOW thread holding a lock cannot be starved by a NORMAL thread while a
 * HIGH thread waits.  Unlock hands the mutex over but does not switch threads
 * by itself.  Semaphores and wait queues have no owner and no inheritance. */
void cz_mutex_init(cz_mutex_t *m);
void cz_mutex_lock(cz_mutex_t *m);        /* recursive */
bool cz_mutex_trylock(cz_mutex_t *m);
void cz_mutex_unlock(cz_mutex_t *m);

typedef struct {
    volatile int count;
    cz_waitq_t   wq;
} cz_sem_t;
void cz_sem_init(cz_sem_t *s, int initial);
int  cz_sem_wait(cz_sem_t *s, int timeout_ms); /* 0 or -CZ_ETIMEDOUT */
void cz_sem_post(cz_sem_t *s);                 /* [IRQ-safe] */

/* ======================= software timers ================================= */
/* Callbacks run in the kernel "timer" thread (NOT in IRQ context), so they may
 * call any non-blocking API. Keep them short.  cz_timer_start/stop are
 * [IRQ-safe]; a cz_timer_t must stay valid while active (zero-init is fine).
 * Restarting an active timer re-arms it.  Precision ~ tens of microseconds. */
typedef struct cz_timer {
    cz_list_t node;
    u64       deadline_us;
    u32       period_ms;     /* 0 = one shot */
    void    (*fn)(struct cz_timer *t, void *arg);
    void     *arg;
    bool      active;
} cz_timer_t;
void cz_timer_start(cz_timer_t *t, u32 delay_ms, u32 period_ms, void (*fn)(cz_timer_t *, void *), void *arg);
void cz_timer_stop(cz_timer_t *t);

/* ======================= interrupts ====================================== */
/* IRQ numbers: 0-63 = BCM2835 "GPU" interrupts (see BCM2835 ARM peripherals
 * p.113: 0-31 IRQ basic pending 1 bank, 32-63 bank 2), 64-71 = ARM basic
 * (timer, mailbox, doorbells), 96+ = BCM2836 local (core0) sources.         */
#define CZ_IRQ_SYSTIMER1   1
#define CZ_IRQ_SYSTIMER3   3
#define CZ_IRQ_USB         9
#define CZ_IRQ_V3D         10           /* VideoCore IV 3D (FLDONE/FRDONE)  */
#define CZ_IRQ_DMA(n)      (16 + (n))   /* DMA ch 0-10 own IRQs 16-26; ch 11-14 share IRQ 27; 28 = all channels */
#define CZ_IRQ_AUX         29           /* mini UART / aux SPI */
#define CZ_IRQ_I2C         53
#define CZ_IRQ_SPI         54
#define CZ_IRQ_PCM         55
#define CZ_IRQ_SDHOST      56
#define CZ_IRQ_UART0       57           /* PL011 */
#define CZ_IRQ_EMMC        62           /* Arasan SDHCI (WiFi SDIO) */
#define CZ_IRQ_GPIO0       49           /* GPIO bank 0 (pins 0-27) */
#define CZ_IRQ_GPIO1       50
#define CZ_IRQ_GPIO_ALL    52
#define CZ_IRQ_LOCAL_CNTV  (96 + 3)     /* generic virtual timer (used by kernel) */
#define CZ_IRQ_LOCAL_MBOX0 (96 + 4)     /* from worker cores (kernel/core/smp.c) */
#define CZ_IRQ_MAX         128
typedef void (*cz_irq_handler_t)(int irq, void *arg);
int  cz_irq_register(int irq, cz_irq_handler_t h, void *arg);  /* also enables it */
void cz_irq_unregister(int irq);
void cz_irq_enable(int irq);
void cz_irq_disable(int irq);
typedef u64 cz_irqflags_t;
cz_irqflags_t cz_irq_save(void);          /* mask IRQs, return previous state */
void cz_irq_restore(cz_irqflags_t f);
bool cz_in_irq(void);

/* ======================= statistics ======================================= */
typedef struct {
    u64 uptime_us;
    u64 idle_us;           /* total time in WFI (same as cz_idle_time_us)   */
    u64 ctx_switches;      /* thread switches since boot                     */
    u64 irqs;              /* interrupts dispatched since boot               */
    u64 timer_irqs;        /* scheduler timer (CNTV) interrupts = wakeups    */
    u32 load_permille;     /* CPU busy ratio over the last ~1 s (0..1000)    */
    u32 threads;           /* live threads (incl. not yet reaped)            */
    u32 spurious_irqs;     /* interrupts without a handler                   */
    u32 console_rx_overruns, console_tx_dropped;
} cz_sched_stats_t;
void cz_sched_stats(cz_sched_stats_t *st);
void cz_sched_ready_max(u64 out[4]); /* longest completed wait per effective priority, us; CZ_OXIDE_METRICS builds only */
int  cz_cpu_load(void);              /* busy permille over the last ~1 s     */
u64  cz_ctx_switches(void);
/* Software timer callbacks that fired most often (for `wakeups`).
 * Fills up to max entries, returns how many. */
int  cz_timer_fn_stats(void **fns, u32 *counts, int max);
u32  cz_irq_count(int irq);          /* number of times irq was dispatched   */
u64  cz_irq_total(void);
/* Check every thread's stack canary (also done on each context switch);
 * panics naming the thread on corruption. */
void cz_stack_check(void);

/* ======================= misc ============================================= */
/* Called by the scheduler right before WFI (IRQs masked; must not block,
 * log or take long) with the next timer deadline (~0ULL = none, i.e. only an
 * interrupt can wake us).  The power manager can hook in here. */
typedef void (*cz_idle_hook_t)(u64 sleep_until_us);
void cz_set_idle_hook(cz_idle_hook_t hook);
CZ_NORETURN void cz_reboot(void);
CZ_NORETURN void cz_poweroff(void);
/* Build / version information */
extern const char cz_version_string[];
