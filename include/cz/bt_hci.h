/* Bluetooth: extended API on top of cz/wireless.h (owner: drivers/bt).
 *
 * Addresses: every `u8 addr[6]` in the cz_bt_* API is in DISPLAY order
 * (addr[0] is the most significant byte, as printed "AA:BB:CC:DD:EE:FF").
 * The HCI layer converts to the little-endian wire order internally.
 *
 * All functions are thread context.  Long operations (scan, pair, connect)
 * are serialised by an internal mutex; status queries never block.
 */
#pragma once
#include <cz/types.h>
#include <cz/wireless.h>

/* ---- address helpers ------------------------------------------------------ */
void cz_bt_addr_str(const u8 addr[6], char out[18]);   /* "AA:BB:CC:DD:EE:FF" */
int  cz_bt_addr_parse(const char *s, u8 addr[6]);      /* accepts ':' '-' or none; 0 ok */

/* ---- device cache ----------------------------------------------------------- */
typedef struct {
    cz_bt_device_t d;
    bool  bredr;          /* seen by BR/EDR inquiry / classic connection */
    u8    addr_type;      /* LE: 0 public, 1 random */
    u16   appearance;     /* LE GAP appearance (0 unknown) */
    u8    ad_flags;       /* LE AD flags */
    i8    tx_power;       /* 127 = unknown */
    u16   handle;         /* ACL handle when connected, 0xFFFF otherwise */
    bool  encrypted;
    u8    key_type;       /* link key type when paired */
    u64   last_seen_ms;
} cz_bt_devinfo_t;
/* Paired devices plus devices seen since power on (most recent first). */
int  cz_bt_devices(cz_bt_device_t *out, int max);
int  cz_bt_device_info(const u8 addr[6], cz_bt_devinfo_t *out);   /* 0 / -CZ_ENOENT */
/* Find a cached device by address string or (case-insensitive) name prefix. */
int  cz_bt_find(const char *addr_or_name, u8 addr[6]);
/* Signal of a connected device, asked from the controller.  BR/EDR: *rssi is
 * dB above (+) or below (-) the receiver's ideal range, 0 inside it; LE: dBm.
 * *quality is 0..255 (chip specific; -1 not known).  0 / -CZ_ENOTCONN / error. */
int  cz_bt_link_info(const u8 addr[6], int *rssi, int *quality);
int  cz_bt_unpair(const u8 addr[6]);         /* forget link key (+disconnect) */

/* ---- local adapter ---------------------------------------------------------- */
int  cz_bt_get_name(char *out, size_t max);
bool cz_bt_is_discoverable(void);
/* Connectable = page scan on (paired devices can reconnect). Default on. */
int  cz_bt_set_connectable(bool on);
typedef struct {
    const char *transport;        /* "pv-h4", "uart-h4" or NULL */
    u8   hci_version, lmp_version;
    u16  hci_revision, manufacturer, lmp_subversion;
    u8   features[8];
    bool ssp, le;
    u16  acl_mtu, acl_pkts, le_mtu, le_pkts;
    u32  cmds_sent, events, acl_tx, acl_rx, errors;
    char firmware[32];            /* patch file loaded (hardware) */
} cz_bt_info_t;
int  cz_bt_info(cz_bt_info_t *out);

/* ---- pairing -----------------------------------------------------------------
 * Secure Simple Pairing.  Default IO capability DisplayYesNo with automatic
 * confirmation (numeric comparison values / passkeys are logged and sent to
 * cz_ui_notify).  A handler can take over: it runs in the BT RX thread and
 * must return quickly: 1 accept, 0 reject, -1 = decide later via
 * cz_bt_pairing_reply().                                                      */
enum { CZ_BT_IO_DISPLAY_ONLY = 0, CZ_BT_IO_DISPLAY_YESNO = 1, CZ_BT_IO_KEYBOARD_ONLY = 2,
       CZ_BT_IO_NO_IO = 3 };
enum { CZ_BT_PAIR_CONFIRM = 1,       /* numeric comparison / just works: passkey = value */
       CZ_BT_PAIR_DISPLAY = 2,       /* show passkey; remote types it (return ignored) */
       CZ_BT_PAIR_INCOMING = 3 };    /* remote wants to pair with us: accept? */
typedef int (*cz_bt_pair_handler_t)(int kind, const u8 addr[6], u32 passkey);
void cz_bt_set_pairing_handler(cz_bt_pair_handler_t fn);
int  cz_bt_pairing_reply(const u8 addr[6], bool accept);
void cz_bt_set_io_capability(int io_cap);    /* CZ_BT_IO_* */

/* ---- events for UI listeners (called in the BT RX thread, keep short) ------- */
enum { CZ_BT_EV_POWER = 1, CZ_BT_EV_DEVICE_FOUND = 2, CZ_BT_EV_CONNECTED = 3,
       CZ_BT_EV_DISCONNECTED = 4, CZ_BT_EV_PAIRED = 5, CZ_BT_EV_PAIR_FAILED = 6,
       CZ_BT_EV_AUDIO = 7 };
typedef void (*cz_bt_listener_t)(int ev, const u8 addr[6], void *arg);
int  cz_bt_add_listener(cz_bt_listener_t fn, void *arg);

/* ---- keyboards and mice -------------------------------------------------------
 * cz_bt_pair() and cz_bt_connect() also set an input device up (HID over
 * BR/EDR or over LE GATT); it then reconnects by itself.  True while this one
 * is attached to the input system. */
bool cz_bt_is_input_active(const u8 addr[6]);

/* ---- raw HCI (diagnostics) ---------------------------------------------------
 * Synchronous command; rsp receives the Command Complete return parameters
 * (status first).  Returns rsp length, or <0 error.                            */
int  cz_bt_hci_command(u16 opcode, const void *params, u8 plen, u8 *rsp, int rsp_max, int timeout_ms);
/* Last HCI status code of a failed operation (0 = none), for messages. */
int  cz_bt_last_hci_status(void);
const char *cz_bt_hci_status_str(int status);

/* ---- Bluetooth audio (A2DP source) --------------------------------------------
 * cz_bt_audio_connect(): pairs/connects (if needed), sets up AVDTP + an SBC
 * stream (44.1 kHz joint stereo, bitpool 53 when the sink allows) and routes
 * the audio core's output there (cz_audio_set_sink) until the stream ends;
 * idle streams are SUSPENDed after 2 s and restarted on the next write.
 * The device is remembered ("bt.audio_dev") and reconnected after power on or
 * a lost link (bt.audio_auto=1) until cz_bt_audio_disconnect().             */
int  cz_bt_audio_disconnect(void);
/* The stream's format, "SBC 44.1 kHz joint, bitpool 39"; -CZ_ENOTCONN without one. */
int  cz_bt_audio_format(char *out, size_t n);
/* True while the headphones apply the volume themselves (AVRCP absolute volume). */
bool cz_bt_audio_volume_linked(void);
