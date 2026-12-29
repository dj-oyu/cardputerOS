/* libcz: start and end of an ELF app, threads, waiting, timers, time, log.
 *
 * The API is the kernel's (cz/kernel.h), with its rules: a thread runs until
 * it waits or yields.  The kernel lets one thread of an app run at a time and
 * changes over only in system calls that may block (services/elf/proc.c), so
 * the lists here need no lock. */
#include <cz/away.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/crypto.h>
#include <cz/mem.h>
#include <cz/update.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "ucz.h"
#include "usys.h"

#define T_MAGIC 0x54685264
static cz_thread_t main_thread = { .tid = 1, .magic = T_MAGIC, .name = "main" };
static us_info_t info;
char version[48] __asm__("cz_version_string") __attribute__((used));
extern unsigned char __cz_memset_zva;

/* ------------------------------------------------------------ start, end -- */
static inline void set_self(cz_thread_t *t) { __asm__ volatile("msr tpidr_el0, %0" :: "r"(t)); }

cz_thread_t *cz_thread_self(void)
{
    cz_thread_t *t;
    __asm__("mrs %0, tpidr_el0" : "=r"(t));
    return t;
}

static void run_list(u64 list, u64 n, bool back)
{
    void (*const *f)(void) = (void (*const *)(void))list;
    for (u64 i = 0; i < n; i++) {
        void (*fn)(void) = f[back ? n - 1 - i : i];
        if (fn && fn != (void (*)(void))-1)
            fn();
    }
}

static void call(u64 f)
{
    if (f)
        ((void (*)(void))f)();
}

/* the kernel starts the app's first thread here */
CZ_NORETURN void cz__ustart(const ustart_t *st)
{
    set_self(&main_thread);
    US(info, &info);
    __cz_memset_zva = info.platform == CZ_PLATFORM_HW;
    snprintf(version, sizeof(version), "CardputerOS %s", info.version);
    cz__u_gfx_init();
    call(st->linit);
    run_list(st->linit_array, st->linit_n, false);
    call(st->init);
    run_list(st->init_array, st->init_n, false);
    ((void (*)(void *))st->main)(NULL);
    fflush(NULL);
    run_list(st->fini_array, st->fini_n, true);
    call(st->fini);
    run_list(st->lfini_array, st->lfini_n, true);
    call(st->lfini);
    for (;;)
        US(exit, 0);
}

/* and every further one here */
CZ_NORETURN void cz__uthread(cz_thread_t *t)
{
    set_self(t);
    t->fn(t->arg);
    cz_thread_exit();
}

void cz_panic(const char *fmt, ...)
{
    char m[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    for (;;)
        US(panic, m);
}

cz_platform_t cz_platform(void) { return (cz_platform_t)info.platform; }
const char *cz_os_version(void) { return info.version; }
const char *cz_build_id(void) { return info.build; }
void *cz__u_grow(size_t n) { i64 r = US(grow, n); return r > 0 ? (void *)r : NULL; }

/* ----------------------------------------------------------------- output -- */
static int log_level = CZ_LOG_INFO;
void cz_log_set_level(int level) { log_level = level; }

void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (level > log_level)
        return;
    char m[256], t[24];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    strlcpy(t, tag ? tag : "", sizeof(t));
    US(log, level, t, m);
}

void cz_console_write(const char *s, size_t n) { US(console, s, n); }
void cz_console_putc(char c) { cz_console_write(&c, 1); }
int  cz_console_getc(void) { return -1; }
int  cz_printk(const char *fmt, ...)
{
    char m[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    cz_console_write(m, strlen(m));
    return n;
}

/* ------------------------------------------------------------------- time -- */
u64  cz_time_us(void) { return (u64)US(time, 0); }
u64  cz_time_ms(void) { return cz_time_us() / 1000; }
i64  cz_wallclock_us(void) { return US(wallclock, 0); }
i64  cz_wallclock(void)
{
    i64 us = cz_wallclock_us();
    return us >= 0 ? us / 1000000 : -((999999 - us) / 1000000);
}
void cz_wallclock_set(i64 t) {}        /* the user sets the clock, apps do not */
void cz_wallclock_set_us(i64 t) {}
void cz_sleep_us(u64 us) { US(sleep, us); }
void cz_sleep_ms(u32 ms) { US(sleep, (u64)ms * 1000); }
void cz_yield(void) { US(yield, 0); }
/* cz/away.h: an app has one thread at a time, and as a whole another core now and then */
int cz_away(int (*fn)(void *), void *arg, size_t stack) { (void)stack; return fn(arg); }
void cz_breathe(void)
{
    static u64 last;
    const u64 now = cz_time_us();
    if (now - last >= 4000) {
        cz_yield();
        last = cz_time_us();
    }
}
void cz_delay_us(u32 us)
{
    for (u64 end = cz_time_us() + us; cz_time_us() < end;)
        ;
}
void cz_delay_ms(u32 ms) { cz_delay_us(ms * 1000); }

/* ---------------------------------------------------------------- threads -- */
#define GRAVES 32
static cz_thread_t *graves[GRAVES];
static unsigned grave;

cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio)
{
    cz_thread_t *t = cz_calloc(1, sizeof(*t)), *me = cz_thread_self();
    if (!t)
        return NULL;
    t->magic = T_MAGIC;
    t->fn = fn;
    t->arg = arg;
    memcpy(t->local, me->local, sizeof(t->local));
    strlcpy(t->name, name ? name : "", sizeof(t->name));
    us_thread_t c = { .arg = (u64)t, .stack = stack ? stack : CZ_STACK_DEFAULT, .prio = prio };
    strlcpy(c.name, t->name, sizeof(c.name));
    i64 r = US(thread_create, &c);
    if (r < 0) {
        cz_free(t);
        return NULL;
    }
    t->tid = (int)r;                   /* it runs when we wait or yield, not before */
    return t;
}

void cz_audio_close(void);
void cz_thread_exit(void)
{
    cz_thread_t *t = cz_thread_self();
    if (t->snd)
        cz_audio_close();
    if (t != &main_thread) {
        t->done = true;
        cz_waitq_wake_all(&t->joiners);
        cz_free(graves[grave % GRAVES]);       /* the handle stays good for a late join */
        graves[grave++ % GRAVES] = t;
    }
    for (;;)
        US(thread_exit, 0);
}

const char *cz_thread_name(cz_thread_t *t) { return (t ? t : cz_thread_self())->name; }

void cz_thread_join(cz_thread_t *t)
{
    while (t && t->magic == T_MAGIC && !t->done)
        cz_waitq_wait(&t->joiners, -1);
}

void *cz_thread_local(int slot) { return slot >= 0 && slot < CZ_TLS_SLOTS ? cz_thread_self()->local[slot] : NULL; }
void cz_thread_set_local(cz_thread_t *t, int slot, void *v)
{
    if (slot >= 0 && slot < CZ_TLS_SLOTS)
        (t ? t : cz_thread_self())->local[slot] = v;
}
int cz_thread_local_replace(int slot, void *old, void *v)
{
    if (cz_thread_local(slot) != old)
        return 0;
    cz_thread_set_local(NULL, slot, v);
    return 1;
}

/* ---------------------------------------------------------------- waiting -- */
typedef struct {
    cz_list_t    node;
    cz_thread_t *t;
    bool         woken;
} waiter_t;

void cz_waitq_init(cz_waitq_t *wq) { cz_list_init(&wq->waiters); }

int cz_waitq_wait_until(cz_waitq_t *wq, u64 deadline)
{
    if (!wq->waiters.next)
        cz_waitq_init(wq);
    waiter_t w = { .t = cz_thread_self() };
    cz_list_t *n = &w.node;
    __asm__("" : "+r"(n));             /* off the list before we return: no -Wdangling-pointer */
    cz_list_add_tail(&wq->waiters, n);
    while (!w.woken)                   /* an unpark meant for an earlier wait may come late */
        if (US(park, deadline) < 0 && !w.woken) {
            cz_list_del(&w.node);
            return -CZ_ETIMEDOUT;
        }
    return 0;
}

int cz_waitq_wait(cz_waitq_t *wq, int ms)
{
    return cz_waitq_wait_until(wq, ms < 0 ? ~0ull : cz_time_us() + (u64)ms * 1000);
}

void cz_waitq_wake_one(cz_waitq_t *wq)
{
    if (!wq->waiters.next || cz_list_empty(&wq->waiters))
        return;
    waiter_t *w = CZ_CONTAINER_OF(wq->waiters.next, waiter_t, node);
    cz_list_del(&w->node);
    w->woken = true;
    US(unpark, w->t->tid);
}

void cz_waitq_wake_all(cz_waitq_t *wq)
{
    while (wq->waiters.next && !cz_list_empty(&wq->waiters))
        cz_waitq_wake_one(wq);
}

void cz_mutex_init(cz_mutex_t *m)
{
    memset(m, 0, sizeof(*m));
    cz_waitq_init(&m->wq);
}

bool cz_mutex_trylock(cz_mutex_t *m)
{
    cz_thread_t *me = cz_thread_self();
    if (m->owner && m->owner != me)
        return false;
    m->owner = me;
    m->depth++;
    return true;
}

void cz_mutex_lock(cz_mutex_t *m)
{
    if (!cz_mutex_trylock(m))
        cz_waitq_wait(&m->wq, -1);     /* unlock makes us the owner */
}

void cz_mutex_unlock(cz_mutex_t *m)
{
    if (m->owner != cz_thread_self())
        cz_panic("unlock of a mutex that is not ours");
    if (--m->depth)
        return;
    m->owner = NULL;
    if (m->wq.waiters.next && !cz_list_empty(&m->wq.waiters)) {
        m->owner = CZ_CONTAINER_OF(m->wq.waiters.next, waiter_t, node)->t;
        m->depth = 1;
        cz_waitq_wake_one(&m->wq);
    }
}

void cz_sem_init(cz_sem_t *s, int n)
{
    s->count = n;
    cz_waitq_init(&s->wq);
}

int cz_sem_wait(cz_sem_t *s, int ms)
{
    u64 dl = ms < 0 ? ~0ull : cz_time_us() + (u64)ms * 1000;
    while (s->count <= 0)
        if (!ms || cz_waitq_wait_until(&s->wq, dl) < 0) {
            if (s->count > 0)
                break;
            return -CZ_ETIMEDOUT;
        }
    s->count--;
    return 0;
}

void cz_sem_post(cz_sem_t *s)
{
    s->count++;
    cz_waitq_wake_one(&s->wq);
}

/* no interrupts here, and nobody runs in between */
cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) {}
bool cz_in_irq(void) { return false; }

/* ----------------------------------------------------------------- timers -- */
static cz_list_t timers = CZ_LIST_INIT(timers);         /* by deadline */
static cz_waitq_t timer_wq = CZ_WAITQ_INIT(timer_wq);
static cz_thread_t *timer_thread;

static void timer_add(cz_timer_t *t)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &timers)
        if (CZ_CONTAINER_OF(pos, cz_timer_t, node)->deadline_us > t->deadline_us)
            break;
    cz_list_add_tail(pos, &t->node);
    t->active = true;
}

static void timer_main(void *arg)
{
    for (;;) {
        cz_timer_t *t = cz_list_empty(&timers) ? NULL : CZ_CONTAINER_OF(timers.next, cz_timer_t, node);
        u64 now = cz_time_us();
        if (!t || t->deadline_us > now) {
            cz_waitq_wait_until(&timer_wq, t ? t->deadline_us : ~0ull);
            continue;
        }
        cz_list_del(&t->node);
        t->active = false;
        if (t->period_ms) {
            t->deadline_us = CZ_MAX(t->deadline_us + (u64)t->period_ms * 1000, now);
            timer_add(t);
        }
        t->fn(t, t->arg);
    }
}

void cz_timer_stop(cz_timer_t *t)
{
    if (t->active)
        cz_list_del(&t->node);
    t->active = false;
}

void cz_timer_start(cz_timer_t *t, u32 delay_ms, u32 period_ms, void (*fn)(cz_timer_t *, void *), void *arg)
{
    cz_timer_stop(t);
    t->deadline_us = cz_time_us() + (u64)delay_ms * 1000;
    t->period_ms = period_ms;
    t->fn = fn;
    t->arg = arg;
    timer_add(t);
    if (!timer_thread && !(timer_thread = cz_thread_create("timer", timer_main, NULL, 0, CZ_PRIO_NORMAL)))
        cz_panic("no thread for the timers");
    cz_waitq_wake_all(&timer_wq);
}

/* ----------------------------------------------------------------- random -- */
void cz_random_bytes(void *buf, size_t len)
{
    for (u8 *p = buf; len;) {
        size_t k = CZ_MIN(len, 65536u);
        if (US(random, p, k) < 0)
            cz_panic("cz_random_bytes: bad buffer");
        p += k;
        len -= k;
    }
}
uint32_t cz_random_u32(void)
{
    uint32_t v;
    cz_random_bytes(&v, sizeof(v));
    return v;
}
void cz__crypto_yield(void)
{
    static u64 last;
    u64 now = cz_time_us();
    if (now - last > 4000) {
        cz_yield();
        last = cz_time_us();
    }
}
