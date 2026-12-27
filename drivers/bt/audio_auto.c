/* Reconnects the headphones used last ("bt.audio_dev"; off with
 * bt.audio_auto=0): after Bluetooth comes up, after the link was lost, and
 * when they connect to us but leave the audio to us.  A few tries, then
 * nothing: each one pages for 5 s, and headphones that are switched on later
 * connect by themselves.  bt_auto_housekeeping() runs in the RX thread's
 * existing 500 ms round, so waiting costs no extra wakeups.                 */
#include <string.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include "bt_internal.h"

static const u16 retry_s[] = { 45, 15 };       /* pause before the last, the 2nd but last try */
static struct {
    u8   addr[6];
    int  left;                                 /* tries */
    u64  due;
    volatile bool running;
} au;

/* The device to reconnect.  If its pairing is gone (Forget), another paired
 * audio device takes its place, the one paired last. */
static bool last_device(u8 addr[6])
{
    if (!cz_setting_get_int("bt.audio_auto", 1) ||
        cz_bt_addr_parse(cz_setting_get("bt.audio_dev", ""), addr) != 0)
        return false;
    cz_bt_devinfo_t di;
    if (cz_bt_device_info(addr, &di) == 0 && di.d.paired)
        return true;
    static cz_bt_device_t devs[32];
    int n = cz_bt_devices(devs, 32), pick = -1;
    for (int i = 0; i < n; i++)
        if (devs[i].paired && ((devs[i].cod >> 8) & 0x1F) == 0x04)      /* major class audio / video */
            pick = i;
    char s[18] = "";
    if (pick >= 0) {
        memcpy(addr, devs[pick].addr, 6);
        cz_bt_addr_str(addr, s);
    }
    cz_setting_set("bt.audio_dev", s);
    return pick >= 0;
}

static void schedule(const u8 addr[6], u32 delay_ms, int tries)
{
    memcpy(au.addr, addr, 6);
    au.due = bt_os_ms() + delay_ms;
    au.left = tries;
}

void bt_auto_power_on(void)
{
    u8 a[6];
    if (last_device(a))
        schedule(a, 500, 3);
}

/* They connected to us.  Most then set up the audio themselves: wait for it. */
void bt_auto_incoming(const u8 addr[6])
{
    u8 a[6];
    if (last_device(a) && !memcmp(a, addr, 6))
        schedule(a, 2000, 2);
}

void bt_auto_lost(const u8 addr[6], int reason)
{
    u8 a[6];
    /* switched off or taken over by the phone: they come back by themselves */
    if (reason == HCI_ST_CONN_TIMEOUT && last_device(a) && !memcmp(a, addr, 6))
        schedule(a, 3000, 3);
}

/* The user's choice: addr is the output from now on, NULL: the local one. */
void bt_auto_remember(const u8 *addr)
{
    char s[18] = "";
    if (addr)
        cz_bt_addr_str(addr, s);
    au.left = 0;
    if (strcmp(cz_setting_get("bt.audio_dev", ""), s))
        cz_setting_set("bt.audio_dev", s);
}

static void auto_thread(void *arg)
{
    (void)arg;
    int r = bt_audio_connect_paired(au.addr);
    if (r >= 0 || r == -CZ_ENOENT || r == -CZ_EAUTH || r == -CZ_EAGAIN) {
        au.left = 0;                           /* done, or no use in trying again */
    } else if (au.left > 0 && --au.left > 0) {
        au.due = bt_os_ms() + retry_s[CZ_MIN(au.left, 2) - 1] * 1000u;
    }
    if (r < 0)
        CZ_LOGI(BT_TAG, "headphones not reconnected (%d)%s", r, au.left > 0 ? ", trying again" : "");
    au.running = false;
}

void bt_auto_housekeeping(void)
{
    if (au.left <= 0 || au.running || bt_os_ms() < au.due)
        return;
    if (cz_bt_state() != CZ_BT_ON) {           /* a scan is running: after it */
        au.due = bt_os_ms() + 1000;
        return;
    }
    au.running = true;
    if (bt_os_thread("bt-auto", auto_thread, NULL) < 0) {
        au.running = false;
        au.left = 0;
    }
}

void bt_auto_cancel(void) { au.left = 0; }
