/* WiFi manager extensions (owner: drivers/wifi).
 *
 * The core API (cz_wifi_power/scan/connect/status, saved networks,
 * autoconnect) is in <cz/wireless.h>.  This header adds what the UI (status
 * bar, Settings app) and the backends need on top of it.
 *
 * Settings keys used (services.h settings store):
 *   wifi.enabled=1          user switch (`wifi on|off`); radio off when 0
 *   wifi.autoconnect=1      join saved networks unprompted (boot, `wifi on`);
 *                           0 = only re-join a user-chosen network after a drop
 *   wifi.powersave=1        802.11 power save (PM2) while associated
 *   wifi.net.N.ssid / .pass saved networks, N = 0..CZ_WIFI_MAX_SAVED-1
 *   wifi.idle_off_s=120     park the radio after this long unconnected
 *   wifi.debug=0            driver verbosity (0..3)
 * Hardware driver only: wifi.wl_on_gpio=41, wifi.sdio_mhz=25, wifi.country,
 *   wifi.fw_dir=/sd/firmware/brcm, wifi.fw_name, wifi.poll_ms,
 *   wifi.ampdu_tx=0 (1: A-MPDU on send; the 43439 firmware then stalls
 *   under many small frames, see drivers/wifi/cyw43/cyw43.c fw_init),
 *   wifi.btc_mode=1 (share the antenna with Bluetooth; 0: A2DP stutters).
 */
#pragma once
#include <cz/wireless.h>

#define CZ_WIFI_MAX_SAVED 8

/* ---- for backends ---------------------------------------------------------- */
/* Report an unexpected link change (e.g. AP lost / deauthenticated). Callable
 * from any thread or the timer thread (not IRQ); never blocks. The manager
 * then reconnects with exponential backoff. */
void cz_wifi_notify_link(bool up);
/* Report that the chip stopped working (no send credit, no answers) and
 * needs a restart; why is a short phrase for the log.  Same contexts as
 * cz_wifi_notify_link.  The manager powers the radio off and on again and
 * rejoins (backing off when it keeps failing). */
void cz_wifi_notify_fault(const char *why);

/* Optional diagnostics interface of the active backend. */
typedef struct cz_wifi_ext_ops {
    int  (*info)(char *buf, size_t len);   /* multi-line driver state */
    void (*set_debug)(int level);          /* 0 quiet .. 3 frame dumps */
    int  (*counters)(char *buf, size_t len);   /* addition: firmware counters (`wifi counters`) */
    int  (*iovar)(const char *name, bool set, u32 *val);   /* addition: `wifi iovar` */
} cz_wifi_ext_ops_t;
void cz_wifi_register_ext(const cz_wifi_ext_ops_t *ext);

/* ---- for the UI ------------------------------------------------------------- */
bool cz_wifi_has_backend(void);
const char *cz_wifi_backend_name(void);       /* "cyw43", "pv-wifi" or "none" */
bool cz_wifi_is_enabled(void);                /* user setting wifi.enabled */
bool cz_wifi_is_powered(void);                /* radio powered right now */
int  cz_wifi_radio_off(void);                 /* radio off, stays enabled (powers up on demand) */
/* Power the radio off and on again, then rejoin the network unless the user
 * disconnected (`wifi restart`).  -CZ_EPERM while WiFi is switched off. */
int  cz_wifi_restart(void);
/* Persist wifi.enabled and power the radio on (+ autoconnect) or off. */
int  cz_wifi_set_enabled(bool on);
/* Saved networks */
int  cz_wifi_saved_count(void);
int  cz_wifi_saved_get(int idx, char ssid[33]);  /* 0 or -CZ_ENOENT */
bool cz_wifi_is_saved(const char *ssid);
/* Results of the most recent scan (sorted by signal, strongest first). */
int  cz_wifi_last_scan(cz_wifi_ap_t *out, int max);
/* Cheap, never blocks: for the status bar.  seq changes on every change. */
void cz_wifi_status_cached(cz_wifi_status_t *st);
u32  cz_wifi_status_seq(void);
int  cz_wifi_last_error(void);                /* result of the last connect */
/* Save the currently connected network with the password that was used.
 * -CZ_ENOTCONN when not connected. */
int  cz_wifi_save_current(void);
/* Diagnostics: manager + backend state as text; driver log verbosity. */
int  cz_wifi_info(char *buf, size_t len);
/* The radio firmware's packet and error counters, as text (`wifi counters`).
 * -CZ_ENOSYS when the backend has none. */
int  cz_wifi_counters(char *buf, size_t len);
/* Read (set = false) or write a u32 firmware variable (`wifi iovar`, for
 * diagnosis).  -CZ_ENOSYS when the backend has none. */
int  cz_wifi_iovar(const char *name, bool set, u32 *val);
void cz_wifi_set_debug(int level);
/* Helpers */
const char *cz_wifi_state_name(int state);    /* "off", "idle", "connected" ... */
const char *cz_wifi_sec_name(int sec);        /* "open", "WPA2" ... */
int  cz_wifi_rssi_bars(int rssi);             /* 0..4 signal bars */
const char *cz_wifi_strerror(int err);        /* "wrong password?" etc. */
