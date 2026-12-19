/* Host stand-ins for the kernel services the wifi code uses: fake clock,
 * cooperative primitives as no-ops, in-memory settings store, logging. */
#include <cz/services.h>
#include <cz/board.h>
#include <cz/pv_guest.h>

int t_failures, t_checks;
int t_verbose;

/* ---- fake time ------------------------------------------------------------ */
u64 t_now_ms = 1000;
void (*t_sleep_hook)(u32 ms);     /* e.g. run a simulated PV host */

u64 cz_time_ms(void) { return t_now_ms; }
u64 cz_time_us(void) { return t_now_ms * 1000; }
void cz_sleep_ms(u32 ms)
{
    t_now_ms += ms;
    if (t_sleep_hook)
        t_sleep_hook(ms);
}
void cz_yield(void) {}
void cz_delay_us(u32 us) { (void)us; }

/* ---- logging ---------------------------------------------------------------- */
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (!t_verbose)
        return;
    va_list ap;
    va_start(ap, fmt);
    printf("    [%s] ", tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
int cz_printk(const char *fmt, ...)
{
    if (!t_verbose)
        return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

/* ---- sync primitives (single threaded tests) -------------------------------- */
void cz_mutex_init(cz_mutex_t *m) { m->owner = NULL; m->depth = 0; }
void cz_mutex_lock(cz_mutex_t *m) { m->depth++; }
bool cz_mutex_trylock(cz_mutex_t *m) { m->depth++; return true; }
void cz_mutex_unlock(cz_mutex_t *m) { m->depth--; }
void cz_sem_init(cz_sem_t *s, int initial) { s->count = initial; }
int  cz_sem_wait(cz_sem_t *s, int timeout_ms)
{
    if (s->count > 0) { s->count--; return 0; }
    if (timeout_ms > 0) t_now_ms += (u64)timeout_ms;
    return -CZ_ETIMEDOUT;
}
void cz_sem_post(cz_sem_t *s) { s->count++; }
void cz_waitq_init(cz_waitq_t *wq) { (void)wq; }
void cz_waitq_wake_all(cz_waitq_t *wq) { (void)wq; }
int  t_threads_created;
cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t ss, int prio)
{
    t_threads_created++;
    return (cz_thread_t *)(uintptr_t)0x1000;   /* never runs: tests drive the logic */
}

/* ---- settings (in-memory key=value) ----------------------------------------- */
#define NSET 128
static char set_k[NSET][48], set_v[NSET][80];
int t_settings_saves;

void t_settings_clear(void) { memset(set_k, 0, sizeof(set_k)); t_settings_saves = 0; }
const char *cz_setting_get(const char *key, const char *def)
{
    for (int i = 0; i < NSET; i++)
        if (set_k[i][0] && !strcmp(set_k[i], key))
            return set_v[i];
    return def;
}
int cz_setting_get_int(const char *key, int def)
{
    const char *v = cz_setting_get(key, NULL);
    return v && *v ? atoi(v) : def;
}
int cz_setting_set(const char *key, const char *value)
{
    int free_slot = -1;
    for (int i = 0; i < NSET; i++) {
        if (set_k[i][0] && !strcmp(set_k[i], key)) {
            snprintf(set_v[i], sizeof(set_v[i]), "%s", value);
            return 0;
        }
        if (!set_k[i][0] && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0)
        return -CZ_ENOSPC;
    snprintf(set_k[free_slot], sizeof(set_k[0]), "%s", key);
    snprintf(set_v[free_slot], sizeof(set_v[0]), "%s", value);
    return 0;
}
int cz_setting_set_int(const char *key, int value)
{
    char b[16];
    snprintf(b, sizeof(b), "%d", value);
    return cz_setting_set(key, b);
}
int cz_settings_save(void) { t_settings_saves++; return 0; }

/* ---- platform ----------------------------------------------------------------- */
cz_platform_t cz_platform(void) { return CZ_PLATFORM_EMU; }
bool cz_pv_present(void) { return true; }
void cz_pv_set_feature(u32 f) { (void)f; }
cz_pv_poll_fn t_pv_poller;
void cz_pv_add_poller(cz_pv_poll_fn fn) { t_pv_poller = fn; }

int t_report(const char *name)
{
    printf("%s: %d checks, %d failures\n", name, t_checks, t_failures);
    return t_failures ? 1 : 0;
}
