/* Time keeping (ARM generic timer, virtual counter) and software timers.
 *
 * Conversions: ticks -> us uses a 64.64 fixed point multiplier rounded UP,
 * us -> ticks rounds UP as well, so for any deadline D the hardware compare
 * value C = us_to_ticks(D) satisfies ticks_to_us(C) >= D: when the CNTV
 * interrupt fires, the scheduler always sees the deadline as expired (no
 * early-fire / re-arm storms, no drift between the two directions).
 */
#ifndef CZ_WAKE_TRACE_FROM
#define CZ_WAKE_TRACE_FROM 15000000ull   /* -D CZ_WAKE_TRACE: log wakeups in a 10 s window */
#endif
#include <cz/kernel.h>
#include <cz/hal.h>
#include "../arch/arch.h"

static u64 cnt_freq;
static u64 us_mult;          /* ceil((1e6 << 64) / freq) */
static i64 wall_base_us;     /* unix time in us at time_us == 0 */

static inline u64 ticks_to_us(u64 t) { return (u64)(((unsigned __int128)t * us_mult) >> 64); }
static inline u64 us_to_ticks(u64 us)
{
    unsigned __int128 x = (unsigned __int128)us * cnt_freq + 999999u;
    return (u64)(x / 1000000u);
}

u64 cz_time_us(void) { return cnt_freq ? ticks_to_us(cz_read_cntvct()) : 0; }
u64 cz_time_ms(void) { return cz_time_us() / 1000; }

void cz_delay_us(u32 us)
{
    if (!cnt_freq)
        return;
    u64 end = cz_read_cntvct() + us_to_ticks(us);
    while (cz_read_cntvct() < end)
        ;
}

void cz_delay_ms(u32 ms)
{
    while (ms--)
        cz_delay_us(1000);
}

i64 cz_wallclock(void) { return (wall_base_us + (i64)cz_time_us()) / 1000000; }
void cz_wallclock_set(i64 unix_seconds) { wall_base_us = unix_seconds * 1000000 - (i64)cz_time_us(); }
i64 cz_wallclock_us(void) { return wall_base_us + (i64)cz_time_us(); }
void cz_wallclock_set_us(i64 unix_us) { wall_base_us = unix_us - (i64)cz_time_us(); }

void cz_time_init(void)
{
    cnt_freq = cz_read_cntfrq();
    if (!cnt_freq)
        cnt_freq = 19200000;
    unsigned __int128 m = ((unsigned __int128)1000000u << 64) + cnt_freq - 1;
    us_mult = (u64)(m / cnt_freq);
}

/* ---- hardware deadline (CNTV) ---------------------------------------------- */
void cz_timer_hw_set_deadline(u64 deadline_us)
{
    if (deadline_us >= ~0ULL - 1) {
        __asm__ volatile("msr cntv_ctl_el0, %0\n isb" :: "r"(2UL));   /* disabled, masked */
        return;
    }
    u64 cval = us_to_ticks(deadline_us);
    __asm__ volatile("msr cntv_cval_el0, %0\n msr cntv_ctl_el0, %1\n isb" :: "r"(cval), "r"(1UL));
}

static void cntv_irq(int irq, void *arg)
{
    /* level triggered: disable until reprogrammed by the scheduler */
    __asm__ volatile("msr cntv_ctl_el0, %0\n isb" :: "r"(2UL));
    cz_sched_timer_irq();
}

void cz_timer_hw_init(void)
{
    if (!cnt_freq)
        cz_time_init();
    cz_irq_register(CZ_IRQ_LOCAL_CNTV, cntv_irq, NULL);
}

/* ---- software timers (run in the "timer" thread) ------------------------------
 * The sorted list is protected by masking IRQs, so start/stop are IRQ-safe.
 * The timer thread sleeps on timer_wq until the earliest deadline.          */
static cz_list_t timers = CZ_LIST_INIT(timers);
static cz_waitq_t timer_wq = CZ_WAITQ_INIT(timer_wq);
static u64 timer_fired;
#define FN_STATS 16
static struct { void *fn; u32 n; } fn_stats[FN_STATS];

static void count_fn(void *fn)
{
    int free_slot = -1;
    for (int i = 0; i < FN_STATS; i++) {
        if (fn_stats[i].fn == fn) {
            fn_stats[i].n++;
            return;
        }
        if (!fn_stats[i].fn && free_slot < 0)
            free_slot = i;
    }
    if (free_slot >= 0) {
        fn_stats[free_slot].fn = fn;
        fn_stats[free_slot].n = 1;
    }
}

int cz_timer_fn_stats(void **fns, u32 *counts, int max)
{
    int n = 0;
    cz_irqflags_t f = cz_irq_save();
    for (int i = 0; i < FN_STATS && n < max; i++) {
        if (fn_stats[i].fn) {
            fns[n] = fn_stats[i].fn;
            counts[n] = fn_stats[i].n;
            n++;
        }
    }
    cz_irq_restore(f);
    return n;
}

static void timer_insert(cz_timer_t *t)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &timers) {
        cz_timer_t *o = CZ_CONTAINER_OF(pos, cz_timer_t, node);
        if (o->deadline_us > t->deadline_us)
            break;
    }
    cz_list_add_tail(pos, &t->node);
    t->active = true;
}

void cz_timer_start(cz_timer_t *t, u32 delay_ms, u32 period_ms, void (*fn)(cz_timer_t *, void *), void *arg)
{
    cz_irqflags_t f = cz_irq_save();
    if (t->active)
        cz_list_del(&t->node);
    t->fn = fn;
    t->arg = arg;
    t->period_ms = period_ms;
    t->deadline_us = cz_deadline_add(cz_time_us(), (u64)delay_ms * 1000);
    timer_insert(t);
    bool first = timers.next == &t->node;
    cz_irq_restore(f);
    if (first)
        cz_waitq_wake_one(&timer_wq);
}

void cz_timer_stop(cz_timer_t *t)
{
    cz_irqflags_t f = cz_irq_save();
    if (t->active) {
        cz_list_del(&t->node);
        t->active = false;
    }
    cz_irq_restore(f);
}

int cz__timers_purge(uintptr_t lo, uintptr_t hi)
{
    int n = 0;
    cz_irqflags_t f = cz_irq_save();
    cz_list_t *pos, *tmp;
    cz_list_for_each_safe(pos, tmp, &timers) {
        cz_timer_t *t = CZ_CONTAINER_OF(pos, cz_timer_t, node);
        if ((uintptr_t)t->fn >= lo && (uintptr_t)t->fn < hi) {
            cz_list_del(&t->node);
            t->active = false;
            n++;
        }
    }
    cz_irq_restore(f);
    return n;
}

u64 cz__timer_fired_count(void) { return timer_fired; }

static void timer_thread(void *arg)
{
    for (;;) {
        cz_irqflags_t f = cz_irq_save();
        u64 now = cz_time_us();
        if (!cz_list_empty(&timers)) {
            cz_timer_t *t = CZ_CONTAINER_OF(timers.next, cz_timer_t, node);
            if (t->deadline_us <= now) {
                cz_list_del(&t->node);
                t->active = false;
                if (t->period_ms) {
                    u64 p = (u64)t->period_ms * 1000;
                    t->deadline_us += p;
                    if (t->deadline_us <= now)       /* fell behind: skip missed periods */
                        t->deadline_us = now + p;
                    timer_insert(t);
                }
                void (*fn)(cz_timer_t *, void *) = t->fn;
                void *a = t->arg;
                timer_fired++;
                count_fn((void *)fn);
                cz_irq_restore(f);
#ifdef CZ_WAKE_TRACE
                if (now > CZ_WAKE_TRACE_FROM && now < CZ_WAKE_TRACE_FROM + 10000000)
                    cz_printk("[wake] timer fn %p\n", (void *)fn);
#endif
                if (fn)
                    fn(t, a);
                continue;
            }
            cz_waitq_wait_until(&timer_wq, t->deadline_us);
        } else {
            cz_waitq_wait_until(&timer_wq, ~0ULL);
        }
        cz_irq_restore(f);
    }
}

void cz_timers_init(void)
{
    cz_thread_create("timer", timer_thread, NULL, 16 * 1024, CZ_PRIO_HIGH);
}

/* ---- RTC hookup: initialise wall clock from RTC backend if present ----------- */
static int wallclock_init(void)
{
    i64 t;
    if (cz_rtc_get(&t) == 0 && t > 1600000000)
        cz_wallclock_set(t);
    return 0;
}
CZ_INIT(wallclock_init, CZ_INIT_SERVICE);
