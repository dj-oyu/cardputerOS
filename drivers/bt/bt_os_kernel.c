/* Kernel glue for the portable BT core: wait queue, mutexes, RX thread, and
 * module init (transport selection, optional power on at boot). */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/services.h>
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
