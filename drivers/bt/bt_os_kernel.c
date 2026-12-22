/* Kernel glue for the portable BT core: wait queue, mutexes, RX thread, and
 * module init (transport selection, optional power on at boot). */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/services.h>
#include <cz/music_player.h>
#include <cz/hal.h>
#include <string.h>
#include "bt_internal.h"

void bt_pv_register(void);
void bt_uart_register(void);

static cz_waitq_t wq = CZ_WAITQ_INIT(wq);
static cz_mutex_t api_mtx = CZ_MUTEX_INIT(api_mtx);
static cz_mutex_t tx_mtx = CZ_MUTEX_INIT(tx_mtx);
static volatile bool rx_run;
static cz_thread_t *rx_thread;

u64  bt_os_ms(void) { return cz_time_ms(); }
void bt_os_sleep(u32 ms) { cz_sleep_ms(ms); }
int  bt_os_wait(int timeout_ms) { return cz_waitq_wait(&wq, timeout_ms); }
void bt_os_wake(void) { cz_waitq_wake_all(&wq); }
void bt_os_lock(void) { cz_mutex_lock(&api_mtx); }
void bt_os_unlock(void) { cz_mutex_unlock(&api_mtx); }
void bt_os_tx_lock(void) { cz_mutex_lock(&tx_mtx); }
void bt_os_tx_unlock(void) { cz_mutex_unlock(&tx_mtx); }

static void rx_main(void *arg)
{
    (void)arg;
    while (rx_run) {
        if (bt_hci_rx_once(500) < 0 && rx_run)
            cz_sleep_ms(50);          /* transport error: don't spin */
    }
}

int bt_os_rx_start(void)
{
    if (rx_thread)
        return 0;
    rx_run = true;
    rx_thread = cz_thread_create("bt-rx", rx_main, NULL, 24 * 1024, CZ_PRIO_HIGH);
    return rx_thread ? 0 : -CZ_ENOMEM;
}

void bt_os_rx_stop(void)
{
    rx_run = false;
    if (rx_thread && rx_thread != cz_thread_self())
        cz_thread_join(rx_thread);
    rx_thread = NULL;
}

int bt_os_thread(const char *name, void (*fn)(void *), void *arg)
{
    return cz_thread_create(name, fn, arg, 0, CZ_PRIO_NORMAL) ? 0 : -CZ_ENOMEM;
}

/* ---- player and volume for AVRCP: the player calls only set flags ---- */
void bt_os_media(int key)
{
    switch (key) {
    case BT_MEDIA_PLAY:  cz_player_resume(); break;
    case BT_MEDIA_PAUSE: cz_player_pause(); break;
    case BT_MEDIA_STOP:  cz_player_stop(); break;
    case BT_MEDIA_NEXT:  cz_player_next(); break;
    case BT_MEDIA_PREV:  cz_player_prev(); break;
    }
}

void bt_os_media_status(bt_media_status_t *st)
{
    static cz_player_status_t ps;             /* RX thread only */
    cz_player_status(&ps);
    st->state = ps.state == CZ_PLAYER_PLAYING ? 1 : ps.state == CZ_PLAYER_PAUSED ? 2 : 0;
    st->track = ps.index;
    st->position_ms = ps.position_ms;
    st->duration_ms = ps.duration_ms;
    strlcpy(st->title, ps.title, sizeof(st->title));
    strlcpy(st->artist, ps.artist, sizeof(st->artist));
    strlcpy(st->album, ps.album, sizeof(st->album));
}

static volatile int vol_req = -1;
static volatile bool vol_busy;

static void volume_thread(void *arg)
{
    (void)arg;
    int v;
    while ((v = vol_req) >= 0) {
        vol_req = -1;
        cz_audio_set_volume(v);
        cz_setting_set_int("audio.volume", v);
    }
    vol_busy = false;
}

void bt_os_volume(int pct)
{
    vol_req = pct;
    if (vol_busy)
        return;
    vol_busy = true;
    if (bt_os_thread("bt-vol", volume_thread, NULL) < 0)
        vol_busy = false;
}

static void autostart(void *arg)
{
    (void)arg;
    int r = cz_bt_power(true);
    if (r < 0)
        CZ_LOGW(BT_TAG, "power on at boot failed: %d", r);
}

static int bt_init(void)
{
    bt_a2dp_init();
    if (cz_platform() == CZ_PLATFORM_EMU)
        bt_pv_register();
    else if (cz_platform() == CZ_PLATFORM_HW)
        bt_uart_register();
    return 0;
}
CZ_INIT(bt_init, CZ_INIT_NET);

/* settings are loaded by now: honour bt.enabled (default off: battery) */
static int bt_autostart(void)
{
    if (bt_transport() && cz_setting_get_int("bt.enabled", 0))
        bt_os_thread("bt-on", autostart, NULL);
    return 0;
}
CZ_INIT(bt_autostart, CZ_INIT_APP);
