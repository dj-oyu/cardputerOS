/* Paravirtual WiFi backend (CZ_PLATFORM_EMU): drives the command mailbox
 * struct czpv_wifi served by the emulator's simulated radio (emu/core/wifi_sim.c).
 *
 * Protocol (include/cz/pv.h): the guest fills cmd + arguments, barrier,
 * increments cmd_seq; the host finishes asynchronously, writes status (0 or
 * -CZ_E*), state and scan results, then sets done_seq = cmd_seq.  A CONNECT
 * completes when association succeeded or failed; czpv_net.link_up follows
 * the association (the net agent's PV netdev carries the frames).
 * Link changes made by the host (AP gone) are noticed by a 10 ms poller. */
#include <cz/kernel.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include <cz/services.h>
#include <cz/wireless.h>
#include <cz/wifi_manager.h>
#include <string.h>
#include <stdio.h>

#define TAG "pv-wifi"

#ifndef PVW
#define PVW CZ_PV_WIFI            /* host unit tests redirect this */
#endif

static bool powered, powersave = true, expect_link;
static int debug;
static u32 last_state = CZPV_WIFI_IDLE;
static char cur_ssid[33];
static u8 cur_channel;
static u32 n_cmds, n_timeouts, n_link_events;

static int to_cz_state(u32 s)
{
    switch (s) {
    case CZPV_WIFI_SCANNING: return CZ_WIFI_SCANNING;
    case CZPV_WIFI_CONNECTING: return CZ_WIFI_CONNECTING;
    case CZPV_WIFI_CONNECTED: return CZ_WIFI_CONNECTED;
    case CZPV_WIFI_FAILED: return CZ_WIFI_FAILED;
    default: return CZ_WIFI_IDLE;
    }
}

static int to_cz_sec(u8 s)
{
    switch (s) {
    case CZPV_SEC_OPEN: return CZ_WIFI_SEC_OPEN;
    case CZPV_SEC_WEP: return CZ_WIFI_SEC_WEP;
    case CZPV_SEC_WPA: return CZ_WIFI_SEC_WPA;
    case CZPV_SEC_WPA3: return CZ_WIFI_SEC_WPA3;
    default: return CZ_WIFI_SEC_WPA2;
    }
}

static void put_str(volatile char *dst, size_t cap, const char *s)
{
    size_t i = 0;
    for (; s && s[i] && i < cap - 1; i++)
        dst[i] = s[i];
    for (; i < cap; i++)
        dst[i] = 0;
}

/* Issue one command and wait for done_seq. Returns host status or -CZ_ETIMEDOUT. */
static int pv_cmd(u32 cmd, int timeout_ms)
{
    volatile struct czpv_wifi *w = PVW;
    w->cmd = cmd;
    CZ_DMB();
    u32 seq = w->cmd_seq + 1;
    w->cmd_seq = seq;
    n_cmds++;
    u64 deadline = cz_time_ms() + (u64)timeout_ms;
    for (;;) {
        CZ_DMB();
        if (w->done_seq == seq) {
            CZ_DMB();
            int st = (int)(i32)w->status;
            if (debug)
                CZ_LOGI(TAG, "cmd %u -> %d (state %u)", cmd, st, w->state);
            return st;
        }
        if (cz_time_ms() >= deadline)
            break;
        cz_sleep_ms(10);
    }
    n_timeouts++;
    CZ_LOGW(TAG, "cmd %u timed out (host not answering?)", cmd);
    return -CZ_ETIMEDOUT;
}

static int pv_power(bool on)
{
    if (!on && powered) {
        expect_link = false;
        if (PVW->state == CZPV_WIFI_CONNECTED || PVW->state == CZPV_WIFI_CONNECTING)
            pv_cmd(CZPV_WIFI_CMD_DISCONNECT, 2000);
        cur_ssid[0] = 0;
    }
    powered = on;
    debug = cz_setting_get_int("wifi.debug", 0);
    return 0;
}

static int pv_scan(cz_wifi_ap_t *out, int max, int timeout_ms)
{
    if (!powered)
        return -CZ_ENODEV;
    int r = pv_cmd(CZPV_WIFI_CMD_SCAN, timeout_ms);
    if (r < 0)
        return r;
    volatile struct czpv_wifi *w = PVW;
    u32 n = w->scan_count;
    if (n > CZPV_WIFI_MAX_SCAN)
        n = CZPV_WIFI_MAX_SCAN;
    int cnt = 0;
    for (u32 i = 0; i < n && cnt < max; i++) {
        volatile struct czpv_wifi_ap *a = &w->scan[i];
        cz_wifi_ap_t *o = &out[cnt];
        memset(o, 0, sizeof(*o));
        for (int k = 0; k < 32; k++)
            o->ssid[k] = a->ssid[k];
        o->ssid[32] = 0;
        if (!o->ssid[0])
            continue;
        for (int k = 0; k < 6; k++)
            o->bssid[k] = a->bssid[k];
        o->rssi = a->rssi;
        o->channel = a->channel;
        o->security = (u8)to_cz_sec(a->security);
        cnt++;
    }
    return cnt;
}

static u8 channel_of(const char *ssid)
{
    volatile struct czpv_wifi *w = PVW;
    u32 n = w->scan_count;
    for (u32 i = 0; i < n && i < CZPV_WIFI_MAX_SCAN; i++) {
        char s[33];
        for (int k = 0; k < 32; k++)
            s[k] = w->scan[i].ssid[k];
        s[32] = 0;
        if (!strcmp(s, ssid))
            return w->scan[i].channel;
    }
    return 0;
}

static int pv_connect(const char *ssid, const char *pass, int timeout_ms)
{
    if (!powered)
        return -CZ_ENODEV;
    volatile struct czpv_wifi *w = PVW;
    expect_link = false;
    /* The mailbox reports no channel for the link: make sure the scan table
     * knows this SSID (a real radio scans before joining as well). */
    if (!channel_of(ssid))
        pv_cmd(CZPV_WIFI_CMD_SCAN, 3000);
    put_str(w->ssid, sizeof(w->ssid), ssid);
    put_str(w->pass, sizeof(w->pass), pass);
    u64 deadline = cz_time_ms() + (u64)timeout_ms;
    int r = pv_cmd(CZPV_WIFI_CMD_CONNECT, timeout_ms);
    /* the host may report completion before the state settles */
    while (r == 0 && w->state != CZPV_WIFI_CONNECTED) {
        if (w->state == CZPV_WIFI_FAILED || cz_time_ms() >= deadline) {
            r = w->state == CZPV_WIFI_FAILED ? -CZ_EAUTH : -CZ_ETIMEDOUT;
            break;
        }
        cz_sleep_ms(10);
    }
    put_str(w->pass, sizeof(w->pass), "");      /* do not leave secrets around */
    if (r) {
        if (r == -CZ_ETIMEDOUT)
            pv_cmd(CZPV_WIFI_CMD_DISCONNECT, 1000);
        cur_ssid[0] = 0;
        return r;
    }
    strncpy(cur_ssid, ssid, 32);
    cur_ssid[32] = 0;
    cur_channel = channel_of(ssid);
    last_state = CZPV_WIFI_CONNECTED;
    expect_link = true;
    return 0;
}

static int pv_disconnect(void)
{
    expect_link = false;
    cur_ssid[0] = 0;
    if (!powered)
        return 0;
    int r = pv_cmd(CZPV_WIFI_CMD_DISCONNECT, 2000);
    last_state = PVW->state;
    return r;
}

static int pv_status(cz_wifi_status_t *st)
{
    volatile struct czpv_wifi *w = PVW;
    memset(st, 0, sizeof(*st));
    if (!powered) {
        st->state = CZ_WIFI_OFF;
        return 0;
    }
    st->state = to_cz_state(w->state);
    if (st->state == CZ_WIFI_CONNECTED) {
        strncpy(st->ssid, cur_ssid, 32);
        int rssi = (int)(i32)w->rssi;
        st->rssi = (i8)CZ_CLAMP(rssi, -127, 0);
        st->channel = cur_channel;
    } else if (st->state == CZ_WIFI_FAILED) {
        st->state = CZ_WIFI_IDLE;
    }
    return 0;
}

static int pv_set_powersave(bool on)
{
    powersave = on;
    if (!powered)
        return 0;
    PVW->powersave = on ? 1 : 0;
    return pv_cmd(CZPV_WIFI_CMD_POWERSAVE, 1000);
}

/* 10 ms poller (timer thread): detect host-side link loss. */
static void pv_poll(void)
{
    if (!powered)
        return;
    u32 s = PVW->state;
    if (s == last_state)
        return;
    u32 prev = last_state;
    last_state = s;
    if (expect_link && prev == CZPV_WIFI_CONNECTED && s != CZPV_WIFI_CONNECTED &&
        s != CZPV_WIFI_SCANNING) {
        expect_link = false;
        n_link_events++;
        CZ_LOGW(TAG, "link lost (host state %u)", s);
        cz_wifi_notify_link(false);
    }
}

static int pv_info(char *buf, size_t len)
{
    volatile struct czpv_wifi *w = PVW;
    return snprintf(buf, len,
                    "driver: pv-wifi (emulator mailbox)\n"
                    "host state %u, cmd_seq %u done_seq %u, last status %d\n"
                    "commands %u (timeouts %u), link-loss events %u, powersave %d\n",
                    w->state, w->cmd_seq, w->done_seq, (int)(i32)w->status, n_cmds, n_timeouts,
                    n_link_events, powersave);
}

static void pv_set_debug(int level) { debug = level; }

static const cz_wifi_ops_t pv_ops = {
    .name = "pv-wifi",
    .power = pv_power,
    .scan = pv_scan,
    .connect = pv_connect,
    .disconnect = pv_disconnect,
    .status = pv_status,
    .set_powersave = pv_set_powersave,
};

static const cz_wifi_ext_ops_t pv_ext = {
    .info = pv_info,
    .set_debug = pv_set_debug,
};

static int pv_wifi_init(void)
{
#ifdef CZ_WIFI_HW_ON_EMU
    return 0;                  /* the cyw43 driver is under test instead */
#endif
    if (cz_platform() != CZ_PLATFORM_EMU || !cz_pv_present())
        return 0;
    if (!(CZ_PV_HDR->host_features & CZPV_F_WIFI)) {
        CZ_LOGI(TAG, "emulator has no WiFi simulator");
        return 0;
    }
    cz_pv_set_feature(CZPV_F_WIFI);
    last_state = PVW->state;
    cz_pv_add_poller(pv_poll);
    cz_wifi_register_backend(&pv_ops);
    cz_wifi_register_ext(&pv_ext);
    return 0;
}
CZ_INIT(pv_wifi_init, CZ_INIT_DRIVER);
