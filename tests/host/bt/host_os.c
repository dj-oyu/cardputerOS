/* Host (macOS/Linux) glue for the BT core unit tests: single-threaded,
 * virtual time.  Waiting pumps the controller simulator, so a 10 s inquiry
 * runs in milliseconds of real time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "../../../drivers/bt/bt_internal.h"
#include "../../../emu/sim/bt/bt_sim.h"
#include "host_os.h"

int host_verbose;
static u64 vnow = 1000, stall_end;

/* ---- transport: straight into the simulator ---------------------------------- */
static bt_h4_rx_t hrx;
static int h_open(void)
{
    bt_sim_reset();
    bt_h4_reset(&hrx);
    host_opens++;
    return 0;
}
static void h_close(void) { host_closes++; }
static int h_send(const u8 *p, size_t n)
{
    bt_sim_input(p, n);
    return (int)n;
}
static int h_recv(u8 *buf, size_t max, int timeout_ms)
{
    (void)timeout_ms;
    for (;;) {
        u8 tmp[256];
        size_t want = bt_h4_want(&hrx);
        size_t n = bt_sim_output(tmp, want < sizeof(tmp) ? want : sizeof(tmp));
        if (!n)
            return 0;
        size_t used = 0;
        int pl = bt_h4_put(&hrx, tmp, n, &used);
        if (pl > 0 && (size_t)pl <= max) {
            memcpy(buf, hrx.buf, (size_t)pl);
            return pl;
        }
    }
}
const cz_hci_transport_t host_transport = { "host-sim", h_open, h_close, h_send, h_recv };
int host_opens, host_closes;

/* ---- bt_os ------------------------------------------------------------------------ */
u64 bt_os_ms(void) { return vnow; }

int bt_os_wait(int timeout_ms)
{
    if (bt_hci_rx_once(0) > 0)
        return 0;
    int step = (timeout_ms < 0 || timeout_ms > 5) ? 5 : (timeout_ms > 0 ? timeout_ms : 1);
    vnow += (u64)step;
    if (vnow >= stall_end)
        bt_sim_tick(vnow);
    return 0;
}

void bt_os_sleep(u32 ms)
{
    u64 end = vnow + ms;
    while (vnow < end)
        bt_os_wait((int)(end - vnow));
}

void host_advance(u32 ms) { bt_os_sleep(ms); }
void host_stall(u32 ms) { stall_end = vnow + ms; }
void bt_os_wake(void) {}
int  bt_os_rx_start(void) { return 0; }
void bt_os_rx_stop(void) {}
void bt_os_lock(void) {}
void bt_os_unlock(void) {}
void bt_os_tx_lock(void) {}
void bt_os_tx_unlock(void) {}
/* only the reconnect thread is kept, for the test to run; the others' callers
 * do the work themselves then */
static void (*pending)(void *);
static struct { void (*fn)(void *); void *arg; } hid_thread;
int  bt_os_thread(const char *name, void (*fn)(void *), void *arg)
{
    if (!strcmp(name, "bt-hid")) {
        hid_thread.fn = fn;
        hid_thread.arg = arg;
        return 0;
    }
    if (strcmp(name, "bt-auto"))
        return -CZ_ENOSYS;
    pending = fn;
    return 0;
}
int host_run_hid_thread(void)
{
    void (*fn)(void *) = hid_thread.fn;
    hid_thread.fn = NULL;
    if (fn)
        fn(hid_thread.arg);
    return fn != NULL;
}
int host_run_thread(void)
{
    void (*fn)(void *) = pending;
    pending = NULL;
    if (fn)
        fn(NULL);
    return fn != NULL;
}

int host_media_key, host_volume = -1;
bt_media_status_t host_media;
void bt_os_media(int key) { host_media_key = key; }
void bt_os_media_status(bt_media_status_t *st) { *st = host_media; }
void bt_os_volume(int pct) { host_volume = pct; }

/* ---- kernel services used by the core -------------------------------------------- */
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (!host_verbose && level > 0)
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%6llu] %c %s: ", (unsigned long long)vnow, "EWID"[level & 3], tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void cz_ui_notify(const char *title, const char *msg)
{
    if (host_verbose)
        fprintf(stderr, "[notify] %s: %s\n", title, msg);
    snprintf(host_last_notify, sizeof(host_last_notify), "%s", msg);
}
char host_last_notify[128];

#define MAX_SET 128
static struct { char k[64]; char v[256]; } settings[MAX_SET];
static int nset;
int host_saves;

const char *cz_setting_get(const char *key, const char *def)
{
    for (int i = 0; i < nset; i++)
        if (!strcmp(settings[i].k, key))
            return settings[i].v;
    return def;
}
int cz_setting_get_int(const char *key, int def)
{
    const char *v = cz_setting_get(key, NULL);
    return v && *v ? atoi(v) : def;
}
int cz_setting_set(const char *key, const char *value)
{
    for (int i = 0; i < nset; i++)
        if (!strcmp(settings[i].k, key)) {
            snprintf(settings[i].v, sizeof(settings[i].v), "%s", value);
            return 0;
        }
    if (nset >= MAX_SET)
        return -CZ_ENOSPC;
    snprintf(settings[nset].k, sizeof(settings[nset].k), "%s", key);
    snprintf(settings[nset].v, sizeof(settings[nset].v), "%s", value);
    nset++;
    return 0;
}
int cz_setting_set_int(const char *key, int value)
{
    char b[16];
    snprintf(b, sizeof(b), "%d", value);
    return cz_setting_set(key, b);
}
int cz_settings_save(void) { host_saves++; return 0; }
void host_settings_clear(void) { nset = 0; }

static void sim_log(const char *line)
{
    if (host_verbose)
        fprintf(stderr, "[%6llu]   %s\n", (unsigned long long)vnow, line);
}

void host_init(void)
{
    host_verbose = getenv("BT_TEST_VERBOSE") != NULL;
    bt_sim_set_logger(sim_log);
    bt_sim_factory_reset();
    cz_bt_register_transport(&host_transport);
    bt_a2dp_init();
}
