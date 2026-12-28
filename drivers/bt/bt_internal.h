/* Internal interfaces of the Bluetooth stack (drivers/bt).
 *
 * The HCI core (hci_core.c), H4 framing (h4.c) and L2CAP/A2DP are portable C:
 * they only use the bt_os_* glue below, cz_log and the settings API, so the
 * host unit tests (tests/host/bt) link them against the controller simulator
 * (emu/sim/bt) with a single-threaded, virtual-time bt_os implementation.  */
#pragma once
#include <cz/types.h>
#include <cz/wireless.h>
#include <cz/bt_hci.h>

#define BT_TAG "bt"

/* ---- H4 packet types ------------------------------------------------------- */
#define H4_CMD 0x01
#define H4_ACL 0x02
#define H4_SCO 0x03
#define H4_EVT 0x04
#define H4_ISO 0x05

/* ---- HCI opcodes ------------------------------------------------------------- */
#define HCI_OP(ogf, ocf) ((u16)(((ogf) << 10) | (ocf)))
/* link control (OGF 1) */
#define HCI_INQUIRY               HCI_OP(1, 0x0001)
#define HCI_INQUIRY_CANCEL        HCI_OP(1, 0x0002)
#define HCI_CREATE_CONN           HCI_OP(1, 0x0005)
#define HCI_DISCONNECT            HCI_OP(1, 0x0006)
#define HCI_CREATE_CONN_CANCEL    HCI_OP(1, 0x0008)
#define HCI_ACCEPT_CONN_REQ       HCI_OP(1, 0x0009)
#define HCI_REJECT_CONN_REQ       HCI_OP(1, 0x000A)
#define HCI_LINK_KEY_REPLY        HCI_OP(1, 0x000B)
#define HCI_LINK_KEY_NEG_REPLY    HCI_OP(1, 0x000C)
#define HCI_PIN_CODE_REPLY        HCI_OP(1, 0x000D)
#define HCI_PIN_CODE_NEG_REPLY    HCI_OP(1, 0x000E)
#define HCI_AUTH_REQUESTED        HCI_OP(1, 0x0011)
#define HCI_SET_CONN_ENCRYPT      HCI_OP(1, 0x0013)
#define HCI_REMOTE_NAME_REQ       HCI_OP(1, 0x0019)
#define HCI_REMOTE_NAME_REQ_CANCEL HCI_OP(1, 0x001A)
#define HCI_IO_CAP_REPLY          HCI_OP(1, 0x002B)
#define HCI_USER_CONFIRM_REPLY    HCI_OP(1, 0x002C)
#define HCI_USER_CONFIRM_NEG_REPLY HCI_OP(1, 0x002D)
#define HCI_USER_PASSKEY_REPLY    HCI_OP(1, 0x002E)
#define HCI_USER_PASSKEY_NEG_REPLY HCI_OP(1, 0x002F)
#define HCI_SETUP_SYNC_CONN       HCI_OP(1, 0x0028)
#define HCI_IO_CAP_NEG_REPLY      HCI_OP(1, 0x0034)
/* link policy (OGF 2) */
#define HCI_SNIFF_MODE            HCI_OP(2, 0x0003)
#define HCI_EXIT_SNIFF_MODE       HCI_OP(2, 0x0004)
#define HCI_WRITE_LINK_POLICY     HCI_OP(2, 0x000D)
#define HCI_WRITE_DEF_LINK_POLICY HCI_OP(2, 0x000F)
/* controller & baseband (OGF 3) */
#define HCI_SET_EVENT_MASK        HCI_OP(3, 0x0001)
#define HCI_RESET                 HCI_OP(3, 0x0003)
#define HCI_WRITE_LOCAL_NAME      HCI_OP(3, 0x0013)
#define HCI_READ_LOCAL_NAME       HCI_OP(3, 0x0014)
#define HCI_WRITE_PAGE_TIMEOUT    HCI_OP(3, 0x0018)
#define HCI_WRITE_SCAN_ENABLE     HCI_OP(3, 0x001A)
#define HCI_WRITE_PAGE_SCAN_ACT   HCI_OP(3, 0x001C)
#define HCI_WRITE_INQ_SCAN_ACT    HCI_OP(3, 0x001E)
#define HCI_WRITE_CLASS_OF_DEV    HCI_OP(3, 0x0024)
#define HCI_WRITE_VOICE_SETTING   HCI_OP(3, 0x0026)
#define HCI_WRITE_INQUIRY_MODE    HCI_OP(3, 0x0045)
#define HCI_WRITE_PAGE_SCAN_TYPE  HCI_OP(3, 0x0047)
#define HCI_WRITE_EIR             HCI_OP(3, 0x0052)
#define HCI_WRITE_SSP_MODE        HCI_OP(3, 0x0056)
#define HCI_WRITE_LE_HOST_SUPP    HCI_OP(3, 0x006D)
/* informational (OGF 4) */
#define HCI_READ_LOCAL_VERSION    HCI_OP(4, 0x0001)
#define HCI_READ_LOCAL_COMMANDS   HCI_OP(4, 0x0002)
#define HCI_READ_LOCAL_FEATURES   HCI_OP(4, 0x0003)
#define HCI_READ_BUFFER_SIZE      HCI_OP(4, 0x0005)
#define HCI_READ_BD_ADDR          HCI_OP(4, 0x0009)
/* status (OGF 5) */
#define HCI_READ_LINK_QUALITY     HCI_OP(5, 0x0003)
#define HCI_READ_RSSI             HCI_OP(5, 0x0005)
/* LE (OGF 8) */
#define HCI_LE_SET_EVENT_MASK     HCI_OP(8, 0x0001)
#define HCI_LE_READ_BUFFER_SIZE   HCI_OP(8, 0x0002)
#define HCI_LE_SET_ADV_PARAMS     HCI_OP(8, 0x0006)
#define HCI_LE_SET_ADV_DATA       HCI_OP(8, 0x0008)
#define HCI_LE_SET_SCAN_RSP_DATA  HCI_OP(8, 0x0009)
#define HCI_LE_SET_ADV_ENABLE     HCI_OP(8, 0x000A)
#define HCI_LE_SET_SCAN_PARAMS    HCI_OP(8, 0x000B)
#define HCI_LE_SET_SCAN_ENABLE    HCI_OP(8, 0x000C)
#define HCI_LE_CREATE_CONN        HCI_OP(8, 0x000D)
#define HCI_LE_CREATE_CONN_CANCEL HCI_OP(8, 0x000E)
#define HCI_LE_CLEAR_ACCEPT_LIST  HCI_OP(8, 0x0010)
#define HCI_LE_ADD_ACCEPT_LIST    HCI_OP(8, 0x0011)
#define HCI_LE_CONN_UPDATE        HCI_OP(8, 0x0013)
#define HCI_LE_START_ENCRYPTION   HCI_OP(8, 0x0019)
/* Broadcom vendor specific (OGF 0x3F) */
#define HCI_BCM_WRITE_BDADDR      HCI_OP(0x3F, 0x0001)
#define HCI_BCM_WRITE_SCO_PCM     HCI_OP(0x3F, 0x001C)
#define HCI_BCM_UPDATE_BAUD       HCI_OP(0x3F, 0x0018)
#define HCI_BCM_WRITE_SLEEP_MODE  HCI_OP(0x3F, 0x0027)
#define HCI_BCM_DOWNLOAD_MINIDRV  HCI_OP(0x3F, 0x002E)
#define HCI_BCM_WRITE_UART_CLOCK  HCI_OP(0x3F, 0x0045)
#define HCI_BCM_WRITE_RAM         HCI_OP(0x3F, 0x004C)
#define HCI_BCM_LAUNCH_RAM        HCI_OP(0x3F, 0x004E)

/* ---- HCI events ---------------------------------------------------------------- */
#define EVT_INQUIRY_COMPLETE      0x01
#define EVT_INQUIRY_RESULT        0x02
#define EVT_CONN_COMPLETE         0x03
#define EVT_CONN_REQUEST          0x04
#define EVT_DISCONN_COMPLETE      0x05
#define EVT_AUTH_COMPLETE         0x06
#define EVT_REMOTE_NAME_COMPLETE  0x07
#define EVT_ENCRYPT_CHANGE        0x08
#define EVT_CMD_COMPLETE          0x0E
#define EVT_CMD_STATUS            0x0F
#define EVT_HARDWARE_ERROR        0x10
#define EVT_ROLE_CHANGE           0x12
#define EVT_NUM_COMP_PKTS         0x13
#define EVT_MODE_CHANGE           0x14
#define EVT_PIN_CODE_REQ          0x16
#define EVT_LINK_KEY_REQ          0x17
#define EVT_LINK_KEY_NOTIFY       0x18
#define EVT_DATA_BUFFER_OVERFLOW  0x1A
#define EVT_INQUIRY_RESULT_RSSI   0x22
#define EVT_SYNC_CONN_COMPLETE    0x2C
#define EVT_EXT_INQUIRY_RESULT    0x2F
#define EVT_IO_CAP_REQUEST        0x31
#define EVT_IO_CAP_RESPONSE       0x32
#define EVT_USER_CONFIRM_REQ      0x33
#define EVT_USER_PASSKEY_REQ      0x34
#define EVT_SIMPLE_PAIR_COMPLETE  0x36
#define EVT_USER_PASSKEY_NOTIFY   0x3B
#define EVT_LE_META               0x3E
#define LE_EVT_CONN_COMPLETE      0x01
#define LE_EVT_ADV_REPORT         0x02
#define LE_EVT_CONN_UPDATE        0x03

/* HCI status codes used by the stack */
#define HCI_ST_SUCCESS            0x00
#define HCI_ST_UNKNOWN_CMD        0x01
#define HCI_ST_UNKNOWN_CONN       0x02
#define HCI_ST_PAGE_TIMEOUT       0x04
#define HCI_ST_AUTH_FAILURE       0x05
#define HCI_ST_KEY_MISSING        0x06
#define HCI_ST_CONN_TIMEOUT       0x08
#define HCI_ST_CONN_EXISTS        0x0B
#define HCI_ST_CMD_DISALLOWED     0x0C
#define HCI_ST_REJ_SECURITY       0x0E
#define HCI_ST_REJ_BDADDR         0x0F
#define HCI_ST_INVALID_PARAMS     0x12
#define HCI_ST_REMOTE_USER_TERM   0x13
#define HCI_ST_LOCAL_HOST_TERM    0x16
#define HCI_ST_PAIRING_NOT_ALLOWED 0x18

/* ---- little helpers ------------------------------------------------------------- */
static inline u16 bt_le16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static inline u32 bt_le24(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16); }
static inline u32 bt_le32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static inline void bt_put16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static inline void bt_put24(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); }
static inline void bt_put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
/* display-order address <-> HCI little-endian wire order */
static inline void bt_put_addr(u8 *p, const u8 a[6]) { for (int i = 0; i < 6; i++) p[i] = a[5 - i]; }
static inline void bt_get_addr(u8 a[6], const u8 *p) { for (int i = 0; i < 6; i++) a[i] = p[5 - i]; }

/* ---- H4 framing (h4.c) ----------------------------------------------------------- */
#define BT_H4_MAX 1100            /* type + ACL header + 1021 payload + slack */
typedef struct {
    u8     buf[BT_H4_MAX];
    size_t len;                   /* bytes received for the current packet */
    size_t need;                  /* total bytes needed for the current stage */
    int    stage;                 /* 0 type, 1 header, 2 payload */
    bool   drop;                  /* packet too large: discarding */
    u32    errors;
} bt_h4_rx_t;
void   bt_h4_reset(bt_h4_rx_t *r);
size_t bt_h4_want(const bt_h4_rx_t *r);   /* bytes to feed before the next state change */
/* Feed up to n bytes; *used = bytes consumed.  Returns the packet length (in
 * r->buf, type byte included) when a packet completed, else 0. */
int    bt_h4_put(bt_h4_rx_t *r, const u8 *data, size_t n, size_t *used);

/* ---- OS glue (bt_os_kernel.c in the kernel, tests/host/bt in host tests) ----------- */
u64  bt_os_ms(void);
void bt_os_sleep(u32 ms);
int  bt_os_wait(int timeout_ms);      /* wait for bt_os_wake() or timeout (pumps RX on host) */
void bt_os_wake(void);
int  bt_os_rx_start(void);            /* start the RX thread running bt_hci_rx_once() */
void bt_os_rx_stop(void);
void bt_os_lock(void);                /* serialise high level API operations (recursive) */
void bt_os_unlock(void);
void bt_os_tx_lock(void);             /* serialise transport->send */
void bt_os_tx_unlock(void);
/* Spawn a helper thread (used for boot-time power on, A2DP streaming). */
int  bt_os_thread(const char *name, void (*fn)(void *), void *arg);

/* Wait until cond is true (re-evaluated after every received packet). */
#define BT_WAIT(cond, timeout_ms) ({                                              \
    int __r = 0; u64 __dl = bt_os_ms() + (u64)(timeout_ms);                       \
    while (!(cond)) {                                                             \
        u64 __now = bt_os_ms();                                                   \
        if (__now >= __dl) { __r = -CZ_ETIMEDOUT; break; }                        \
        bt_hci_housekeeping();                                                    \
        bt_os_wait((int)(__dl - __now));                                          \
    }                                                                             \
    __r; })

/* ---- HCI core internals (hci_core.c) ------------------------------------------------ */
const cz_hci_transport_t *bt_transport(void);
int  bt_hci_rx_once(int timeout_ms);  /* receive + dispatch one packet; 1 got, 0 timeout, <0 err */
void bt_hci_housekeeping(void);       /* command timeouts, discoverable timeout */
void bt_hci_dispatch(const u8 *pkt, size_t len);
/* Synchronous command. rsp gets Command Complete return params (status first).
 * Returns 0 / rsp length (>0) on HCI success, <0 error (HCI status mapped). */
int  bt_hci_cmd(u16 op, const void *params, u8 plen, u8 *rsp, int rsp_max, int timeout_ms);
/* Fire and forget (queued under command credits; safe from the RX thread). */
int  bt_hci_cmd_async(u16 op, const void *params, u8 plen);
int  bt_hci_err(int hci_status);      /* HCI status -> -CZ_E* (records last status) */
/* ACL: send a complete L2CAP PDU (fragmented to the controller MTU, waits for credits). */
int  bt_acl_send(u16 handle, const u8 *pdu, size_t len, int timeout_ms);
bool bt_conn_alive(u16 handle);
bool bt_conn_encrypted(u16 handle);
void bt_notify(int ev, const u8 addr[6]);
bool bt_addr_of_handle(u16 handle, u8 addr[6]);
u16  bt_handle_of_addr(const u8 addr[6]);
void bt_hci_reset_state(void);        /* forget everything (host tests) */
void bt_hci_set_firmware(const char *name);   /* transport reports the patch it loaded */

/* ---- L2CAP (l2cap.c) --------------------------------------------------------------- */
#define L2CAP_CID_SIGNALING 0x0001
#define L2CAP_CID_ATT       0x0004
#define L2CAP_CID_LE_SIG    0x0005
#define L2CAP_CID_SMP       0x0006
#define L2CAP_PSM_SDP       0x0001
#define L2CAP_PSM_AVDTP     0x0019
#define L2CAP_PSM_AVCTP     0x0017
typedef struct bt_l2cap_chan bt_l2cap_chan_t;
struct bt_l2cap_chan {
    bool  used;
    u16   handle, psm;
    u16   lcid, rcid;
    u16   rmtu;                      /* remote MTU (what we may send) */
    int   state;                     /* L2CAP_ST_* */
    u8    cfg_done;                  /* bit0 our config accepted, bit1 theirs accepted */
    u8    ident;                     /* pending request identifier */
    int   result;                    /* connect result */
    void (*recv)(bt_l2cap_chan_t *c, const u8 *data, size_t len);
    void (*closed)(bt_l2cap_chan_t *c);
    void *priv;
};
enum { L2CAP_ST_CLOSED = 0, L2CAP_ST_WAIT_CONN = 1, L2CAP_ST_CONFIG = 2, L2CAP_ST_OPEN = 3,
       L2CAP_ST_WAIT_DISCONN = 4 };
/* Incoming connection on psm: return true to accept and set callbacks. */
typedef bool (*bt_l2cap_accept_t)(bt_l2cap_chan_t *c);
void bt_l2cap_register_psm(u16 psm, bt_l2cap_accept_t accept);
int  bt_l2cap_connect(u16 handle, u16 psm, bt_l2cap_chan_t **out, int timeout_ms);
/* The same with the callbacks set before the first packet can arrive (closed is
 * also called when the connection fails). */
int  bt_l2cap_open(u16 handle, u16 psm, void (*recv)(bt_l2cap_chan_t *, const u8 *, size_t),
                   void (*closed)(bt_l2cap_chan_t *), bt_l2cap_chan_t **out, int timeout_ms);
/* The same with c->priv = priv and *out set before the request goes out
 * (closed() has to clear *out: it is called when the opening fails, too). */
int  bt_l2cap_open_priv(u16 handle, u16 psm, void (*recv)(bt_l2cap_chan_t *, const u8 *, size_t),
                        void (*closed)(bt_l2cap_chan_t *), void *priv, bt_l2cap_chan_t **out, int timeout_ms);
int  bt_l2cap_send(bt_l2cap_chan_t *c, const u8 *data, size_t len);
int  bt_l2cap_disconnect(bt_l2cap_chan_t *c, int timeout_ms);
void bt_l2cap_acl_rx(u16 handle, u8 pb, const u8 *data, size_t len);  /* from the core */
void bt_l2cap_conn_closed(u16 handle);                                 /* from the core */
void bt_l2cap_reset(void);

/* ---- A2DP (a2dp.c) ---------------------------------------------------------------- */
void bt_a2dp_init(void);
void bt_a2dp_conn_closed(u16 handle);
void bt_a2dp_housekeeping(void);
void bt_a2dp_hold(bool on);               /* the microphone has the link: no music */
bool bt_hci_in_rx(void);                  /* true while dispatching events in the RX thread */
void bt_a2dp_volume_refresh(void);        /* absolute volume came or went: gain again */
bool bt_a2dp_routed(void);                /* the audio core plays to the headphones */
int  bt_audio_connect_paired(const u8 addr[6]);   /* cz_bt_audio_connect without pairing */
u32  bt_a2dp_packets(void);

/* ---- keyboards and mice: hid.c (BR/EDR and the common part), LE: smp.c, gatt.c ------- */
typedef struct bt_hid bt_hid_t;
void bt_hid_init(void);
bool bt_hid_is_input(const cz_bt_devinfo_t *i);
int  bt_hid_connect(const u8 addr[6], u16 handle);    /* BR/EDR, the link is up */
void bt_hid_allow(const u8 a[6], bool on);
void bt_hid_forget(const u8 a[6]);
bt_hid_t *bt_hid_slot(const u8 a[6]);                 /* existing or new; NULL: all in use */
bool bt_hid_known(const bt_hid_t *h);
bool bt_hid_uses_ids(const bt_hid_t *h);
int  bt_hid_describe(bt_hid_t *h, const u8 *desc, int len);
void bt_hid_attach(bt_hid_t *h, void (*led)(bt_hid_t *, u8 id, const u8 *rep, size_t n));
void bt_hid_detach(bt_hid_t *h);
void bt_hid_input(bt_hid_t *h, const u8 *rep, int len);

typedef struct {
    u8   ltk[16], rand[8], ediv[2];       /* as sent over the air / to the controller */
    u8   irk[16], id_addr[6], id_type;    /* big-endian / display order */
    bool has_irk, sc, mitm;
} bt_le_keys_t;
/* Pair on an LE link we opened (thread context, blocks); encrypts it. */
int  bt_smp_pair(u16 handle, const u8 ia[6], const u8 ra[6], u8 ra_type, int io_cap, bt_le_keys_t *k, u64 deadline);
void bt_smp_rx(u16 handle, const u8 *p, size_t n);
bool bt_smp_resolve(const u8 irk[16], const u8 a[6]);
/* the specification's functions, for the tests */
void bt_smp_cmac(const u8 key[16], const u8 *m, size_t n, u8 mac[16]);
void bt_smp_f4(const u8 u[32], const u8 v[32], const u8 x[16], u8 z, u8 out[16]);
void bt_smp_f5(const u8 w[32], const u8 n1[16], const u8 n2[16], const u8 a1[7], const u8 a2[7], u8 mackey[16], u8 ltk[16]);
void bt_smp_f6(const u8 w[16], const u8 n1[16], const u8 n2[16], const u8 r[16], const u8 io[3], const u8 a1[7],
               const u8 a2[7], u8 out[16]);
u32  bt_smp_g2(const u8 u[32], const u8 v[32], const u8 x[16], const u8 y[16]);
void bt_smp_c1(const u8 k[16], const u8 r[16], const u8 preq[7], const u8 pres[7], u8 iat, const u8 ia[6], u8 rat,
               const u8 ra[6], u8 out[16]);
void bt_smp_s1(const u8 k[16], const u8 r1[16], const u8 r2[16], u8 out[16]);
/* in hci_core.c, for them */
int  bt_le_encrypt(u16 handle, const u8 rand[8], const u8 ediv[2], const u8 ltk[16]);   /* waits */
void bt_pair_show(const u8 addr[6], u32 passkey);
bool bt_pair_confirm(const u8 addr[6], u32 value, u64 deadline);
int  cz_bt_connect_link(const u8 addr[6], int timeout_ms);    /* the link and its encryption, no profile */

void bt_att_rx(u16 handle, const u8 *p, size_t n);
int  bt_hogp_start(const u8 addr[6], u16 handle);     /* the link is encrypted; thread context */
void bt_hogp_forget(bt_hid_t *hid);
void bt_gatt_conn_closed(u16 handle);

/* ---- hands-free: the headphones' microphone (hfp.c) ----------------------------------- */
#define BT_HFP_AG_CHANNEL 3                           /* our RFCOMM server channel */
void bt_hfp_init(void);
void bt_hfp_on_sync(int status, u16 handle);          /* synchronous connection complete */
bool bt_hfp_on_disconnect(u16 handle);                /* true: it was the synchronous link */
void bt_hfp_sco_rx(const u8 *pkt, size_t n);
int  bt_sco_send(const u8 *pkt, size_t n);            /* hci_core.c: a whole H4 SCO packet */
bool bt_a2dp_addr(u8 addr[6]);                        /* a2dp.c: the connected headphones */

/* ---- AVRCP (avrcp.c), SDP server (sdp.c), reconnecting (audio_auto.c) ---------------- */
void bt_avrcp_init(void);
void bt_avrcp_start(u16 handle);
void bt_avrcp_housekeeping(void);
bool bt_avrcp_set_volume(int pct);        /* true: the headphones apply it */
bool bt_avrcp_volume_linked(void);
void bt_sdp_init(void);
/* One attribute of the peer's records with this service class (16-bit UUID):
 * the raw attribute lists.  Length (0: none), or -CZ_E*.  Not in the RX thread. */
int  bt_sdp_query(u16 handle, u16 uuid, u16 attr, u8 *out, size_t max);
size_t bt_sdp_handle(const u8 *req, size_t n, u8 *rsp, size_t max);
void bt_auto_power_on(void);
void bt_auto_incoming(const u8 addr[6]);
void bt_auto_lost(const u8 addr[6], int reason);
void bt_auto_remember(const u8 *addr);
void bt_auto_cancel(void);
void bt_auto_housekeeping(void);

/* the player and the system volume, for AVRCP (OS glue) */
enum { BT_MEDIA_PLAY = 1, BT_MEDIA_PAUSE, BT_MEDIA_STOP, BT_MEDIA_NEXT, BT_MEDIA_PREV };
typedef struct {
    int  state;                           /* 0 stopped, 1 playing, 2 paused */
    int  track;                           /* changes with the track */
    u32  position_ms, duration_ms;
    char title[96], artist[64], album[64];
} bt_media_status_t;
void bt_os_media(int key);
void bt_os_media_status(bt_media_status_t *st);
void bt_os_volume(int pct);               /* apply + save; must not block */
