/* WiFi and Bluetooth management APIs.
 *   WiFi owner: drivers/wifi (CYW43436 SDIO backend + PV backend + manager)
 *   BT owner:   drivers/bt   (HCI core over H4 transport: UART or PV)       */
#pragma once
#include <cz/types.h>

/* =============================== WiFi ===================================== */
enum { CZ_WIFI_SEC_OPEN = 0, CZ_WIFI_SEC_WEP = 1, CZ_WIFI_SEC_WPA = 2,
       CZ_WIFI_SEC_WPA2 = 3, CZ_WIFI_SEC_WPA3 = 4 };
enum { CZ_WIFI_OFF = 0, CZ_WIFI_IDLE = 1, CZ_WIFI_SCANNING = 2, CZ_WIFI_CONNECTING = 3,
       CZ_WIFI_CONNECTED = 4, CZ_WIFI_FAILED = 5 };

typedef struct {
    char ssid[33];
    u8   bssid[6];
    i8   rssi;
    u8   channel;
    u8   security;   /* CZ_WIFI_SEC_* */
} cz_wifi_ap_t;

typedef struct {
    int  state;      /* CZ_WIFI_* */
    char ssid[33];
    i8   rssi;
    u8   channel;
} cz_wifi_status_t;

/* Backend interface (CYW43 or PV). All calls from thread context. */
typedef struct cz_wifi_ops {
    const char *name;
    int  (*power)(bool on);
    int  (*scan)(cz_wifi_ap_t *out, int max, int timeout_ms);   /* returns count */
    int  (*connect)(const char *ssid, const char *pass, int timeout_ms);
    int  (*disconnect)(void);
    int  (*status)(cz_wifi_status_t *st);
    int  (*set_powersave)(bool on);
} cz_wifi_ops_t;
void cz_wifi_register_backend(const cz_wifi_ops_t *ops);

int  cz_wifi_power(bool on);
int  cz_wifi_scan(cz_wifi_ap_t *out, int max, int timeout_ms);
int  cz_wifi_connect(const char *ssid, const char *pass, int timeout_ms);
int  cz_wifi_disconnect(void);
int  cz_wifi_status(cz_wifi_status_t *st);
int  cz_wifi_set_powersave(bool on);
/* Saved networks (stored in settings), auto-connect at boot. */
int  cz_wifi_save_network(const char *ssid, const char *pass);
int  cz_wifi_forget_network(const char *ssid);
int  cz_wifi_autoconnect(void);

/* =============================== Bluetooth ================================ */
/* H4 transport (hardware PL011 or PV). Packet type byte included. */
typedef struct cz_hci_transport {
    const char *name;
    int  (*open)(void);                           /* power on + firmware patch */
    void (*close)(void);
    int  (*send)(const u8 *pkt, size_t len);      /* whole H4 packet */
    /* Receive one whole H4 packet; returns length, 0 timeout, <0 error. */
    int  (*recv)(u8 *buf, size_t max, int timeout_ms);
} cz_hci_transport_t;
void cz_bt_register_transport(const cz_hci_transport_t *t);

typedef struct {
    u8   addr[6];
    char name[64];
    i8   rssi;
    u32  cod;        /* class of device (BR/EDR) */
    bool le;
    bool paired;
    bool connected;
} cz_bt_device_t;

enum { CZ_BT_OFF = 0, CZ_BT_ON = 1, CZ_BT_SCANNING = 2 };
int  cz_bt_power(bool on);
int  cz_bt_state(void);
int  cz_bt_local_addr(u8 addr[6]);
/* Discover devices (BR/EDR inquiry + LE scan) for timeout_ms. Returns count. */
int  cz_bt_scan(cz_bt_device_t *out, int max, int timeout_ms);
int  cz_bt_pair(const u8 addr[6], int timeout_ms);
int  cz_bt_connect(const u8 addr[6], int timeout_ms);
int  cz_bt_disconnect(const u8 addr[6]);
int  cz_bt_set_name(const char *name);
int  cz_bt_set_discoverable(bool on);
/* Bluetooth audio sink (A2DP source on our side): optional, may return -CZ_ENOSYS */
int  cz_bt_audio_connect(const u8 addr[6]);
bool cz_bt_audio_active(void);
