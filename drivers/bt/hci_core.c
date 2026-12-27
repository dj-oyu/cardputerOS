/* Bluetooth HCI core: command queue with credits, controller init, BR/EDR
 * inquiry + LE scanning with a device cache, ACL connections, Secure Simple
 * Pairing with link keys in the settings store, and the cz_bt_* API.
 *
 * Portable: only bt_os_* (bt_internal.h), cz_log and cz_setting_* are used,
 * so tests/host/bt links this file against the controller simulator.
 *
 * Threads (kernel): API callers run in their own thread and block in BT_WAIT;
 * the "bt-rx" thread receives packets and dispatches events (it never blocks
 * on the controller itself: replies from event handlers are queued with
 * bt_hci_cmd_async).                                                          */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/ui.h>
#include "bt_internal.h"

#define MAX_DEVS        32
#define CMDQ_N          24
#define INFLIGHT_N      4
#define CMD_TIMEOUT_MS  5000
#define MAX_LISTENERS   6
#define NAME_RESOLVE_MAX 4
#define COD_CARDPUTER   0x200110u   /* service: audio; major: computer; minor: handheld/PDA */

enum { CONN_NONE = 0, CONN_PENDING = 1, CONN_UP = 2, CONN_CLOSING = 3 };
enum { CONFIRM_LE = 0x100 };
enum { PAIR_NONE = 0, PAIR_ACTIVE = 1, PAIR_DONE = 2, PAIR_FAILED = 3 };

typedef struct {
    bool  used;
    cz_bt_devinfo_t i;
    bool  name_complete;
    u8    psrm;
    u16   clock_offset;
    bool  clock_valid;
    u8    key[16];
    bool  has_key;
    int   conn_state;
    volatile int conn_status;     /* -1 pending, else HCI status of last attempt */
    bool  le_link;
    int   pair_state;
    volatile int auth_status;     /* -1 pending */
    volatile int enc_status;      /* -1 pending */
    int   ssp_status;
    u8    remote_io;
    volatile bool name_pending;
    bool  seen_scan;
    bool  confirm_pending;        /* waiting for cz_bt_pairing_reply */
    int   confirm_kind;           /* CZ_BT_PAIR_* or 0x31 (IO cap request) */
    bool  we_initiated;
    volatile int le_answer;       /* cz_bt_pairing_reply on an LE pairing: -1 pending */
    /* LE */
    bt_le_keys_t le;
    bool  has_ltk;
    u8    air[6], air_type;       /* the address it advertises with (its private one, or d.addr) */
} bt_dev_t;

typedef struct {
    u16  op;
    volatile bool done;
    int  status;                  /* HCI status, or -CZ_E* */
    u8  *rsp;
    int  rsp_max, rsp_len;
} bt_req_t;

static const cz_hci_transport_t *tp;
static volatile int state = CZ_BT_OFF;
static bool link_up;              /* transport open, RX running */
static bt_dev_t devs[MAX_DEVS];

/* command queue */
static struct { u16 op; u8 plen; u8 p[255]; bt_req_t *req; } cmdq[CMDQ_N];
static int cq_head, cq_count;
static struct { bool used; u16 op; bt_req_t *req; u64 t; } inflight[INFLIGHT_N];
static int cmd_credits = 1;
static bool kicking;

/* ACL flow control */
static int acl_credits, le_credits;
static bool in_rx;                /* dispatching in the RX thread */
bool bt_hci_in_rx(void) { return in_rx; }
#define ACLQ_N 8
static struct { u16 len; u8 d[96]; } aclq[ACLQ_N];  /* small PDUs sent from RX context */
static int aq_head, aq_count;

/* adapter */
static cz_bt_info_t info;
static u8   local_addr[6];
static char local_name[64] = "Cardputer";
static bool discoverable, connectable = true;
static u64  discoverable_until;
static int  io_cap = CZ_BT_IO_DISPLAY_YESNO;
static bool inquiry_active;
static bool le_bg;                /* the controller waits for one of our LE keyboards */
static bt_dev_t *le_conn_dev;     /* LE connection the user asked for */
static volatile bool le_scanning;
static int  last_status;
static cz_bt_pair_handler_t pair_handler;
static struct { cz_bt_listener_t fn; void *arg; } listeners[MAX_LISTENERS];

static void le_bg_start(void);
static void le_incoming_thread(void *arg);

/* ============================ utilities ==================================== */
static const char *const status_names[] = {
    [0x00] = "success", [0x01] = "unknown command", [0x02] = "unknown connection",
    [0x03] = "hardware failure", [0x04] = "page timeout", [0x05] = "authentication failure",
    [0x06] = "key missing", [0x07] = "memory full", [0x08] = "connection timeout",
    [0x09] = "connection limit", [0x0B] = "connection exists", [0x0C] = "command disallowed",
    [0x0D] = "rejected: resources", [0x0E] = "rejected: security", [0x0F] = "rejected: address",
    [0x11] = "unsupported", [0x12] = "invalid parameters", [0x13] = "remote user terminated",
    [0x14] = "remote low resources", [0x15] = "remote power off", [0x16] = "local host terminated",
    [0x18] = "pairing not allowed", [0x1A] = "unsupported remote feature", [0x22] = "LMP timeout",
    [0x29] = "pairing with unit key unsupported", [0x3E] = "failed to establish",
};

const char *cz_bt_hci_status_str(int s)
{
    if (s >= 0 && s < (int)CZ_ARRAY_SIZE(status_names) && status_names[s])
        return status_names[s];
    return "error";
}

int cz_bt_last_hci_status(void) { return last_status; }

int bt_hci_err(int s)
{
    if (s <= 0)
        return s;
    last_status = s;
    switch (s) {
    case HCI_ST_UNKNOWN_CMD: case 0x11: return -CZ_ENOSYS;
    case HCI_ST_UNKNOWN_CONN: return -CZ_ENOTCONN;
    case HCI_ST_PAGE_TIMEOUT: case 0x3E: return -CZ_EHOSTUNREACH;
    case HCI_ST_AUTH_FAILURE: case HCI_ST_KEY_MISSING: case HCI_ST_REJ_SECURITY:
    case HCI_ST_PAIRING_NOT_ALLOWED: case 0x29: return -CZ_EAUTH;
    case HCI_ST_CONN_TIMEOUT: case 0x22: return -CZ_ETIMEDOUT;
    case HCI_ST_CONN_EXISTS: return -CZ_EEXIST;
    case HCI_ST_CMD_DISALLOWED: return -CZ_EBUSY;
    case 0x0D: case 0x07: case 0x09: return -CZ_ENOMEM;
    case HCI_ST_REJ_BDADDR: return -CZ_ECONNREFUSED;
    case HCI_ST_INVALID_PARAMS: return -CZ_EINVAL;
    case HCI_ST_REMOTE_USER_TERM: case 0x14: case 0x15: case HCI_ST_LOCAL_HOST_TERM:
        return -CZ_ECONNRESET;
    default: return -CZ_EIO;
    }
}

void cz_bt_addr_str(const u8 a[6], char out[18])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int cz_bt_addr_parse(const char *s, u8 a[6])
{
    if (!s)
        return -CZ_EINVAL;
    for (int i = 0; i < 6; i++) {
        int h = hexval(s[0]), l = h >= 0 ? hexval(s[1]) : -1;
        if (h < 0 || l < 0)
            return -CZ_EINVAL;
        a[i] = (u8)(h << 4 | l);
        s += 2;
        if (i < 5 && (*s == ':' || *s == '-'))
            s++;
    }
    return *s ? -CZ_EINVAL : 0;
}

static void addr_key(char *out, size_t n, const char *prefix, const u8 a[6])
{
    snprintf(out, n, "%s%02X%02X%02X%02X%02X%02X", prefix, a[0], a[1], a[2], a[3], a[4], a[5]);
}

void bt_notify(int ev, const u8 addr[6])
{
    static const u8 zero[6];
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (listeners[i].fn)
            listeners[i].fn(ev, addr ? addr : zero, listeners[i].arg);
}

int cz_bt_add_listener(cz_bt_listener_t fn, void *arg)
{
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (!listeners[i].fn) {
            listeners[i].fn = fn;
            listeners[i].arg = arg;
            return 0;
        }
    return -CZ_ENOMEM;
}

/* ============================ device cache ================================= */
static bt_dev_t *dev_find(const u8 a[6])
{
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && !memcmp(devs[i].i.d.addr, a, 6))
            return &devs[i];
    return NULL;
}

static bt_dev_t *dev_by_handle(u16 h)
{
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].conn_state != CONN_NONE && devs[i].i.handle == h)
            return &devs[i];
    return NULL;
}

static bt_dev_t *dev_get(const u8 a[6])
{
    bt_dev_t *d = dev_find(a);
    if (d)
        return d;
    for (int i = 0; i < MAX_DEVS && !d; i++)
        if (!devs[i].used)
            d = &devs[i];
    if (!d) {   /* evict the stalest idle, unpaired entry */
        for (int i = 0; i < MAX_DEVS; i++) {
            bt_dev_t *c = &devs[i];
            if (c->has_key || c->has_ltk || c->conn_state != CONN_NONE || c->pair_state == PAIR_ACTIVE)
                continue;
            if (!d || c->i.last_seen_ms < d->i.last_seen_ms)
                d = c;
        }
        if (!d)
            return NULL;
    }
    memset(d, 0, sizeof(*d));
    d->used = true;
    memcpy(d->i.d.addr, a, 6);
    d->i.handle = 0xFFFF;
    d->i.tx_power = 127;
    d->i.d.rssi = -127;
    d->conn_status = -1;
    d->auth_status = -1;
    d->enc_status = -1;
    return d;
}

static void dev_set_name(bt_dev_t *d, const u8 *name, size_t n, bool complete)
{
    if (d->name_complete && !complete)
        return;
    size_t len = 0;
    while (len < n && len < sizeof(d->i.d.name) - 1 && name[len])
        len++;
    if (!len)
        return;
    memcpy(d->i.d.name, name, len);
    d->i.d.name[len] = 0;
    d->name_complete = complete;
}

static const char *dev_label(const bt_dev_t *d)
{
    static char buf[18];
    if (d->i.d.name[0])
        return d->i.d.name;
    cz_bt_addr_str(d->i.d.addr, buf);
    return buf;
}

/* Parse EIR / LE advertising data (identical TLV format). */
static void parse_ad(bt_dev_t *d, const u8 *ad, size_t len)
{
    size_t i = 0;
    while (i < len) {
        u8 l = ad[i];
        if (l == 0 || i + 1 + l > len)
            break;
        u8 t = ad[i + 1];
        const u8 *v = ad + i + 2;
        size_t vl = l - 1u;
        switch (t) {
        case 0x01: if (vl >= 1) d->i.ad_flags = v[0]; break;
        case 0x08: dev_set_name(d, v, vl, false); break;
        case 0x09: dev_set_name(d, v, vl, true); break;
        case 0x0A: if (vl >= 1) d->i.tx_power = (i8)v[0]; break;
        case 0x0D: if (vl >= 3 && !d->i.d.cod) d->i.d.cod = bt_le24(v); break;
        case 0x19: if (vl >= 2) d->i.appearance = bt_le16(v); break;
        case 0x02: case 0x03:                  /* services: HID without an appearance is a keyboard, too */
            for (size_t k = 0; k + 2 <= vl; k += 2)
                if (bt_le16(v + k) == 0x1812 && !d->i.appearance)
                    d->i.appearance = 0x03C0;
            break;
        default: break;
        }
        i += 1u + l;
    }
}

/* ============================ settings: link keys ========================== */
static void paired_list_update(const u8 a[6], bool add)
{
    char list[512], out[512], me[13];
    snprintf(me, sizeof(me), "%02X%02X%02X%02X%02X%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
    strncpy(list, cz_setting_get("bt.paired", ""), sizeof(list) - 1);
    list[sizeof(list) - 1] = 0;
    out[0] = 0;
    char *save = NULL;
    for (char *tok = strtok_r(list, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        if (!strcmp(tok, me) || strlen(tok) != 12)
            continue;
        if (out[0])
            strncat(out, ",", sizeof(out) - strlen(out) - 1);
        strncat(out, tok, sizeof(out) - strlen(out) - 1);
    }
    if (add && strlen(out) + 14 < sizeof(out)) {
        if (out[0])
            strncat(out, ",", sizeof(out) - strlen(out) - 1);
        strncat(out, me, sizeof(out) - strlen(out) - 1);
    }
    cz_setting_set("bt.paired", out);
}

static void hex_put(char *out, const u8 *p, int n)
{
    for (int i = 0; i < n; i++)
        snprintf(out + 2 * i, 3, "%02x", p[i]);
}

static bool hex_get(const char **s, u8 *p, int n)
{
    for (int i = 0; i < n; i++, *s += 2) {
        int h = hexval((*s)[0]), l = h >= 0 ? hexval((*s)[1]) : -1;
        if (l < 0)
            return false;
        p[i] = (u8)(h << 4 | l);
    }
    return true;
}

/* "bt.le.<addr>": LTK, Rand, EDIV, flags (1 IRK, 2 SC, 4 MITM, 8 random address), IRK */
static void le_key_store(bt_dev_t *d)
{
    char k[32], v[96];
    u8 fl = (u8)((d->le.has_irk ? 1 : 0) | (d->le.sc ? 2 : 0) | (d->le.mitm ? 4 : 0) | (d->i.addr_type & 1 ? 8 : 0));
    hex_put(v, d->le.ltk, 16);
    hex_put(v + 32, d->le.rand, 8);
    hex_put(v + 48, d->le.ediv, 2);
    hex_put(v + 52, &fl, 1);
    hex_put(v + 54, d->le.irk, d->le.has_irk ? 16 : 0);
    addr_key(k, sizeof(k), "bt.le.", d->i.d.addr);
    cz_setting_set(k, v);
    addr_key(k, sizeof(k), "bt.dev.", d->i.d.addr);
    snprintf(v, sizeof(v), "%06x,1,%s", (unsigned)d->i.appearance, d->i.d.name);   /* no class: the appearance */
    cz_setting_set(k, v);
    paired_list_update(d->i.d.addr, true);
    cz_settings_save();
}

static bool le_key_load(const u8 a[6])
{
    char k[32];
    bt_le_keys_t le;
    u8 fl;
    memset(&le, 0, sizeof(le));
    addr_key(k, sizeof(k), "bt.le.", a);
    const char *s = cz_setting_get(k, "");
    if (strlen(s) < 54 || !hex_get(&s, le.ltk, 16) || !hex_get(&s, le.rand, 8) || !hex_get(&s, le.ediv, 2) ||
        !hex_get(&s, &fl, 1))
        return false;
    le.has_irk = (fl & 1) && hex_get(&s, le.irk, 16);
    le.sc = (fl & 2) != 0;
    le.mitm = (fl & 4) != 0;
    bt_dev_t *d = dev_get(a);
    if (!d)
        return false;
    d->le = le;
    d->has_ltk = true;
    d->i.d.paired = true;
    d->i.d.le = true;
    if (d->conn_state == CONN_NONE) {
        d->i.addr_type = (fl & 8) ? 1 : 0;
        memcpy(d->air, a, 6);
        d->air_type = d->i.addr_type;
    }
    addr_key(k, sizeof(k), "bt.dev.", a);
    s = cz_setting_get(k, "");
    if (*s) {
        d->i.appearance = (u16)strtoul(s, NULL, 16);
        if ((s = strchr(s, ',')) && (s = strchr(s + 1, ',')))
            dev_set_name(d, (const u8 *)s + 1, strlen(s + 1), true);
    }
    return true;
}

static void key_store(bt_dev_t *d)
{
    char k[32], v[128];
    addr_key(k, sizeof(k), "bt.key.", d->i.d.addr);
    for (int i = 0; i < 16; i++)
        snprintf(v + 2 * i, 3, "%02x", d->key[i]);
    snprintf(v + 32, 4, "%02x", d->i.key_type);
    cz_setting_set(k, v);
    addr_key(k, sizeof(k), "bt.dev.", d->i.d.addr);
    snprintf(v, sizeof(v), "%06x,%d,%s", (unsigned)d->i.d.cod, d->i.d.le ? 1 : 0, d->i.d.name);
    cz_setting_set(k, v);
    paired_list_update(d->i.d.addr, true);
    cz_settings_save();
}

static void key_forget(bt_dev_t *d)
{
    char k[32];
    d->has_key = d->has_ltk = false;
    d->i.d.paired = false;
    memset(d->key, 0, sizeof(d->key));
    memset(&d->le, 0, sizeof(d->le));
    bt_hid_forget(d->i.d.addr);
    addr_key(k, sizeof(k), "bt.le.", d->i.d.addr);
    if (cz_setting_get(k, "")[0])
        cz_setting_set(k, "");
    addr_key(k, sizeof(k), "bt.key.", d->i.d.addr);
    cz_setting_set(k, "");
    addr_key(k, sizeof(k), "bt.dev.", d->i.d.addr);
    cz_setting_set(k, "");
    paired_list_update(d->i.d.addr, false);
    cz_settings_save();
}

static void keys_load(void)
{
    char list[512];
    strncpy(list, cz_setting_get("bt.paired", ""), sizeof(list) - 1);
    list[sizeof(list) - 1] = 0;
    char *save = NULL;
    for (char *tok = strtok_r(list, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        u8 a[6];
        char k[32];
        if (cz_bt_addr_parse(tok, a))
            continue;
        addr_key(k, sizeof(k), "bt.key.", a);
        const char *v = cz_setting_get(k, "");
        if (strlen(v) < 32) {
            le_key_load(a);
            continue;
        }
        bt_dev_t *d = dev_get(a);
        if (!d)
            break;
        for (int i = 0; i < 16; i++)
            d->key[i] = (u8)(hexval(v[2 * i]) << 4 | hexval(v[2 * i + 1]));
        d->i.key_type = strlen(v) >= 34 ? (u8)(hexval(v[32]) << 4 | hexval(v[33])) : 4;
        d->has_key = true;
        d->i.d.paired = true;
        d->i.bredr = true;
        addr_key(k, sizeof(k), "bt.dev.", a);
        const char *dv = cz_setting_get(k, "");
        if (*dv) {
            char *end;
            d->i.d.cod = (u32)strtoul(dv, &end, 16);
            if (*end == ',') {
                d->i.d.le = end[1] == '1';
                const char *nm = strchr(end + 1, ',');
                if (nm)
                    dev_set_name(d, (const u8 *)nm + 1, strlen(nm + 1), true);
            }
        }
    }
}

/* ============================ transport + command queue ==================== */
void cz_bt_register_transport(const cz_hci_transport_t *t)
{
    tp = t;
    info.transport = t ? t->name : NULL;
    CZ_LOGI(BT_TAG, "HCI transport: %s", t ? t->name : "none");
}

const cz_hci_transport_t *bt_transport(void) { return tp; }

static int tx(const u8 *pkt, size_t len)
{
    if (!tp || !link_up)
        return -CZ_ENODEV;
    bt_os_tx_lock();
    int r = tp->send(pkt, len);
    bt_os_tx_unlock();
    if (r < 0)
        info.errors++;
    return r;
}

static void req_finish(bt_req_t *req, int status, const u8 *rp, int rlen)
{
    if (!req)
        return;
    if (req->rsp && rp && rlen > 0) {
        int n = rlen < req->rsp_max ? rlen : req->rsp_max;
        memcpy(req->rsp, rp, (size_t)n);
        req->rsp_len = n;
    }
    req->status = status;
    req->done = true;
}

static void hci_kick(void)
{
    if (kicking)
        return;
    kicking = true;
    while (cmd_credits > 0 && cq_count > 0 && link_up) {
        int slot = -1;
        for (int i = 0; i < INFLIGHT_N; i++)
            if (!inflight[i].used) { slot = i; break; }
        if (slot < 0)
            break;
        u8 pkt[4 + 255];
        int idx = cq_head;
        pkt[0] = H4_CMD;
        bt_put16(pkt + 1, cmdq[idx].op);
        pkt[3] = cmdq[idx].plen;
        memcpy(pkt + 4, cmdq[idx].p, cmdq[idx].plen);
        bt_req_t *req = cmdq[idx].req;
        cq_head = (cq_head + 1) % CMDQ_N;
        cq_count--;
        inflight[slot].used = true;
        inflight[slot].op = bt_le16(pkt + 1);
        inflight[slot].req = req;
        inflight[slot].t = bt_os_ms();
        cmd_credits--;
        info.cmds_sent++;
        if (tx(pkt, 4u + pkt[3]) < 0) {
            inflight[slot].used = false;
            cmd_credits++;
            req_finish(req, -CZ_EIO, NULL, 0);
            break;
        }
    }
    kicking = false;
}

static int enqueue(u16 op, const void *p, u8 plen, bt_req_t *req)
{
    if (!link_up)
        return -CZ_ENODEV;
    if (cq_count >= CMDQ_N) {
        CZ_LOGW(BT_TAG, "command queue full (op %04x)", op);
        return -CZ_EBUSY;
    }
    int idx = (cq_head + cq_count) % CMDQ_N;
    cmdq[idx].op = op;
    cmdq[idx].plen = plen;
    if (plen)
        memcpy(cmdq[idx].p, p, plen);
    cmdq[idx].req = req;
    cq_count++;
    return 0;
}

static void req_cancel(bt_req_t *req)
{
    for (int i = 0; i < CMDQ_N; i++)
        if (cmdq[i].req == req)
            cmdq[i].req = NULL;   /* still sent (harmless), nobody waits */
    for (int i = 0; i < INFLIGHT_N; i++)
        if (inflight[i].used && inflight[i].req == req)
            inflight[i].req = NULL;
}

int bt_hci_cmd_async(u16 op, const void *params, u8 plen)
{
    int r = enqueue(op, params, plen, NULL);
    if (r == 0)
        hci_kick();
    return r;
}

int bt_hci_cmd(u16 op, const void *params, u8 plen, u8 *rsp, int rsp_max, int timeout_ms)
{
    bt_req_t req = { .op = op, .rsp = rsp, .rsp_max = rsp_max, .status = -1 };
    int r = enqueue(op, params, plen, &req);
    if (r)
        return r;
    hci_kick();
    r = BT_WAIT(req.done, timeout_ms);
    if (r) {
        req_cancel(&req);
        CZ_LOGW(BT_TAG, "command %04x timed out", op);
        return -CZ_ETIMEDOUT;
    }
    if (req.status < 0)
        return req.status;
    if (req.status > 0) {
        CZ_LOGD(BT_TAG, "command %04x failed: 0x%02x %s", op, req.status, cz_bt_hci_status_str(req.status));
        return bt_hci_err(req.status);
    }
    return req.rsp_len;
}

int cz_bt_hci_command(u16 opcode, const void *params, u8 plen, u8 *rsp, int rsp_max, int timeout_ms)
{
    if (state == CZ_BT_OFF)
        return -CZ_EAGAIN;
    u8 tmp[256];
    bt_req_t req = { .op = opcode, .rsp = tmp, .rsp_max = sizeof(tmp), .status = -1 };
    int r = enqueue(opcode, params, plen, &req);
    if (r)
        return r;
    hci_kick();
    r = BT_WAIT(req.done, timeout_ms > 0 ? timeout_ms : 2000);
    if (r) {
        req_cancel(&req);
        return r;
    }
    if (req.status < 0)
        return req.status;
    int n = req.rsp_len;
    if (n == 0) {           /* command status: report the status byte */
        tmp[0] = (u8)req.status;
        n = 1;
    }
    if (rsp)
        memcpy(rsp, tmp, (size_t)(n < rsp_max ? n : rsp_max));
    return n;
}

static void cmd_done(u16 op, int status, const u8 *rp, int rlen, int ncmd)
{
    cmd_credits = ncmd;
    if (op != 0) {
        for (int i = 0; i < INFLIGHT_N; i++) {
            if (inflight[i].used && inflight[i].op == op) {
                inflight[i].used = false;
                req_finish(inflight[i].req, status, rp, rlen);
                break;
            }
        }
    }
}

void bt_hci_housekeeping(void)
{
    u64 now = bt_os_ms();
    for (int i = 0; i < INFLIGHT_N; i++) {
        if (inflight[i].used && now - inflight[i].t > CMD_TIMEOUT_MS) {
            CZ_LOGE(BT_TAG, "no response to command %04x", inflight[i].op);
            inflight[i].used = false;
            req_finish(inflight[i].req, -CZ_ETIMEDOUT, NULL, 0);
            if (cmd_credits < 1)
                cmd_credits = 1;
            info.errors++;
        }
    }
    if (discoverable && discoverable_until && now > discoverable_until && state != CZ_BT_OFF) {
        CZ_LOGI(BT_TAG, "discoverable timeout");
        discoverable = false;
        discoverable_until = 0;
        u8 se = connectable ? 0x02 : 0x00;
        bt_hci_cmd_async(HCI_WRITE_SCAN_ENABLE, &se, 1);
        if (info.le) {
            u8 off = 0;
            bt_hci_cmd_async(HCI_LE_SET_ADV_ENABLE, &off, 1);
        }
    }
    hci_kick();
}

/* ============================ ACL =========================================== */
static void aclq_flush(void)
{
    while (aq_count > 0) {
        u16 h = bt_le16(aclq[aq_head].d + 1) & 0x0FFF;
        bt_dev_t *d = dev_by_handle(h);
        int *cred = (d && d->le_link && info.le_pkts) ? &le_credits : &acl_credits;
        if (*cred <= 0)
            break;
        (*cred)--;
        info.acl_tx++;
        tx(aclq[aq_head].d, aclq[aq_head].len);
        aq_head = (aq_head + 1) % ACLQ_N;
        aq_count--;
    }
}

int bt_acl_send(u16 handle, const u8 *pdu, size_t len, int timeout_ms)
{
    bt_dev_t *d = dev_by_handle(handle);
    if (!d || d->conn_state != CONN_UP)
        return -CZ_ENOTCONN;
    bool le = d->le_link && info.le_pkts;
    int *cred = le ? &le_credits : &acl_credits;
    size_t mtu = le ? info.le_mtu : info.acl_mtu;
    if (mtu == 0)
        mtu = 27;
    if (mtu > BT_H4_MAX - 8)
        mtu = BT_H4_MAX - 8;
    size_t off = 0;
    u8 pkt[BT_H4_MAX];
    while (off < len) {
        size_t n = len - off < mtu ? len - off : mtu;
        pkt[0] = H4_ACL;
        bt_put16(pkt + 1, (u16)(handle | ((off ? 0x1 : d->le_link ? 0x0 : 0x2) << 12)));
        bt_put16(pkt + 3, (u16)n);
        memcpy(pkt + 5, pdu + off, n);
        if (in_rx && (*cred <= 0 || aq_count)) {
            /* RX thread can't wait for credits: park it until the next NOCP */
            if (aq_count >= ACLQ_N || n + 5 > sizeof(aclq[0].d))
                return -CZ_EBUSY;
            int i = (aq_head + aq_count) % ACLQ_N;
            memcpy(aclq[i].d, pkt, n + 5);
            aclq[i].len = (u16)(n + 5);
            aq_count++;
        } else {
            int r = BT_WAIT(*cred > 0 || !bt_conn_alive(handle), timeout_ms);
            if (r)
                return r;
            if (!bt_conn_alive(handle))
                return -CZ_ENOTCONN;
            (*cred)--;
            info.acl_tx++;
            r = tx(pkt, n + 5);
            if (r < 0)
                return r;
        }
        off += n;
    }
    return 0;
}

int bt_sco_send(const u8 *pkt, size_t n) { return tx(pkt, n); }

bool bt_conn_alive(u16 handle)
{
    bt_dev_t *d = dev_by_handle(handle);
    return d && d->conn_state == CONN_UP;
}

bool bt_conn_encrypted(u16 handle)
{
    bt_dev_t *d = dev_by_handle(handle);
    return d && d->conn_state == CONN_UP && d->i.encrypted;
}

bool bt_addr_of_handle(u16 handle, u8 addr[6])
{
    bt_dev_t *d = dev_by_handle(handle);
    if (!d)
        return false;
    memcpy(addr, d->i.d.addr, 6);
    return true;
}

u16 bt_handle_of_addr(const u8 addr[6])
{
    bt_dev_t *d = dev_find(addr);
    return d && d->conn_state == CONN_UP ? d->i.handle : 0xFFFF;
}

/* ============================ event handlers ================================ */
/* Paired LE keyboards and mice advertise when they are used: the controller
 * listens for them (accept list, 22.5 ms every 1.28 s) and connects; the CPU
 * sleeps.  Any context; does nothing when there is nobody to wait for. */
static void le_bg_start(void)
{
    if (state == CZ_BT_OFF || !info.le || le_scanning || le_bg || le_conn_dev)
        return;
    int n = 0;
    for (int i = 0; i < MAX_DEVS && n < 4; i++) {
        bt_dev_t *d = &devs[i];
        if (!d->used || !d->has_ltk || d->conn_state != CONN_NONE || !bt_hid_is_input(&d->i))
            continue;
        if (!n++)
            bt_hci_cmd_async(HCI_LE_CLEAR_ACCEPT_LIST, NULL, 0);
        u8 b[7];
        b[0] = d->air_type;
        bt_put_addr(b + 1, d->air);
        bt_hci_cmd_async(HCI_LE_ADD_ACCEPT_LIST, b, 7);
    }
    if (!n)
        return;
    u8 b[25];
    memset(b, 0, sizeof(b));
    bt_put16(b + 0, 0x0800);
    bt_put16(b + 2, 0x0024);
    b[4] = 1;                              /* whoever is on the accept list */
    bt_put16(b + 13, 0x0018);
    bt_put16(b + 15, 0x0028);
    bt_put16(b + 19, 0x01F4);
    le_bg = bt_hci_cmd_async(HCI_LE_CREATE_CONN, b, 25) == 0;
}

/* Before a scan or a connection of our own (thread context). */
static void le_bg_stop(void)
{
    if (!le_bg)
        return;
    bt_hci_cmd(HCI_LE_CREATE_CONN_CANCEL, NULL, 0, NULL, 0, 2000);
    if (BT_WAIT(!le_bg, 1000) < 0)
        le_bg = false;
}

static void conn_down(bt_dev_t *d, int reason)
{
    u16 h = d->i.handle;
    bool was_up = d->conn_state == CONN_UP || d->conn_state == CONN_CLOSING;
    d->conn_state = CONN_NONE;
    d->i.d.connected = false;
    d->i.encrypted = false;
    d->i.handle = 0xFFFF;
    if (d->conn_status < 0)
        d->conn_status = reason ? reason : HCI_ST_UNKNOWN_CONN;
    if (d->auth_status < 0)
        d->auth_status = reason ? reason : HCI_ST_UNKNOWN_CONN;
    if (d->enc_status < 0)
        d->enc_status = reason ? reason : HCI_ST_UNKNOWN_CONN;
    if (d->pair_state == PAIR_ACTIVE)
        d->pair_state = PAIR_FAILED;
    if (was_up) {
        bt_l2cap_conn_closed(h);
        bt_a2dp_conn_closed(h);
        bt_gatt_conn_closed(h);
        CZ_LOGI(BT_TAG, "disconnected %s (0x%02x %s)", dev_label(d), reason, cz_bt_hci_status_str(reason));
        bt_auto_lost(d->i.d.addr, reason);
        bt_notify(CZ_BT_EV_DISCONNECTED, d->i.d.addr);
        le_bg_start();
    }
}

static void conn_up(bt_dev_t *d, u16 handle, bool le)
{
    d->conn_state = CONN_UP;
    d->conn_status = 0;
    d->i.handle = handle;
    d->i.d.connected = true;
    d->le_link = le;
    d->i.last_seen_ms = bt_os_ms();
    CZ_LOGI(BT_TAG, "connected %s handle %u%s", dev_label(d), handle, le ? " (LE)" : "");
    if (!le && !d->we_initiated && d->has_key)
        bt_auto_incoming(d->i.d.addr);
    if (!le && !d->i.d.name[0] && !d->name_pending) {   /* connected by address: learn the name */
        u8 b[10];
        bt_put_addr(b, d->i.d.addr);
        b[6] = d->psrm;
        b[7] = 0;
        bt_put16(b + 8, (u16)(d->clock_valid ? (d->clock_offset | 0x8000) : 0));
        if (bt_hci_cmd_async(HCI_REMOTE_NAME_REQ, b, 10) == 0)
            d->name_pending = true;
    }
    bt_notify(CZ_BT_EV_CONNECTED, d->i.d.addr);
}

static void found(bt_dev_t *d, i8 rssi)
{
    bool first = !d->seen_scan;
    d->i.d.rssi = rssi;
    d->i.last_seen_ms = bt_os_ms();
    d->seen_scan = true;
    if (first)
        bt_notify(CZ_BT_EV_DEVICE_FOUND, d->i.d.addr);
}

static void on_inquiry_result(u8 evt, const u8 *p, size_t len)
{
    if (len < 1)
        return;
    u8 num = p[0];
    const u8 *e = p + 1;
    size_t esz = evt == EVT_INQUIRY_RESULT ? 14 : evt == EVT_INQUIRY_RESULT_RSSI ? 14 : 254;
    for (u8 k = 0; k < num && (size_t)(e - p) + esz <= len; k++, e += esz) {
        u8 a[6];
        bt_get_addr(a, e);
        bt_dev_t *d = dev_get(a);
        if (!d)
            return;
        d->i.bredr = true;
        d->psrm = e[6];
        if (evt == EVT_INQUIRY_RESULT) {
            d->i.d.cod = bt_le24(e + 9);
            d->clock_offset = bt_le16(e + 12);
            d->clock_valid = true;
            found(d, d->i.d.rssi > -127 ? d->i.d.rssi : -127);
        } else {
            d->i.d.cod = bt_le24(e + 8);
            d->clock_offset = bt_le16(e + 11);
            d->clock_valid = true;
            if (evt == EVT_EXT_INQUIRY_RESULT)
                parse_ad(d, e + 14, 240);
            found(d, (i8)e[13]);
        }
    }
}

/* A paired device behind a private address that changes. */
static bt_dev_t *dev_by_rpa(const u8 a[6])
{
    if ((a[0] & 0xC0) != 0x40)
        return NULL;
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].has_ltk && devs[i].le.has_irk && bt_smp_resolve(devs[i].le.irk, a))
            return &devs[i];
    return NULL;
}

static void on_le_adv(const u8 *p, size_t len)
{
    if (len < 1)
        return;
    u8 num = p[0];
    size_t off = 1;
    for (u8 k = 0; k < num && off + 9 <= len; k++) {
        u8 type = p[off], atype = p[off + 1], dl = p[off + 8];
        if (off + 9 + dl + 1 > len)
            break;
        u8 a[6];
        bt_get_addr(a, p + off + 2);
        bt_dev_t *d = atype == 1 ? dev_by_rpa(a) : NULL;
        if (!d) {
            d = dev_get(a);
            if (!d)
                return;
            d->i.addr_type = atype;
        }
        d->i.d.le = true;
        memcpy(d->air, a, 6);
        d->air_type = atype;
        parse_ad(d, p + off + 9, dl);
        (void)type;
        found(d, (i8)p[off + 9 + dl]);
        off += 10u + dl;
    }
}

static void reply_addr(u16 op, const u8 a[6])
{
    u8 b[6];
    bt_put_addr(b, a);
    bt_hci_cmd_async(op, b, 6);
}

static bool pairable_for(bt_dev_t *d)
{
    return d->we_initiated || d->pair_state == PAIR_ACTIVE || discoverable;
}

static void send_io_cap_reply(bt_dev_t *d, bool accept)
{
    u8 b[9];
    bt_put_addr(b, d->i.d.addr);
    if (!accept) {
        b[6] = HCI_ST_PAIRING_NOT_ALLOWED;
        bt_hci_cmd_async(HCI_IO_CAP_NEG_REPLY, b, 7);
        return;
    }
    bool mitm = io_cap != CZ_BT_IO_NO_IO;
    b[6] = (u8)io_cap;
    b[7] = 0;                                              /* no OOB data */
    b[8] = (u8)((d->we_initiated ? 0x02 : 0x04) | (mitm ? 1 : 0));  /* dedicated / general bonding */
    bt_hci_cmd_async(HCI_IO_CAP_REPLY, b, 9);
}

static void send_confirm(bt_dev_t *d, bool accept)
{
    reply_addr(accept ? HCI_USER_CONFIRM_REPLY : HCI_USER_CONFIRM_NEG_REPLY, d->i.d.addr);
}

static void on_link_key_request(const u8 *p)
{
    u8 a[6];
    bt_get_addr(a, p);
    bt_dev_t *d = dev_find(a);
    if (d && d->has_key && d->pair_state != PAIR_ACTIVE) {
        u8 b[22];
        bt_put_addr(b, a);
        memcpy(b + 6, d->key, 16);
        bt_hci_cmd_async(HCI_LINK_KEY_REPLY, b, 22);
    } else {
        reply_addr(HCI_LINK_KEY_NEG_REPLY, a);
    }
}

static void on_link_key_notify(const u8 *p)
{
    u8 a[6];
    bt_get_addr(a, p);
    bt_dev_t *d = dev_get(a);
    if (!d)
        return;
    memcpy(d->key, p + 6, 16);
    d->i.key_type = p[22];
    d->has_key = true;
    d->i.d.paired = true;
    d->i.bredr = true;
    key_store(d);
    CZ_LOGI(BT_TAG, "paired with %s (key type %u)", dev_label(d), d->i.key_type);
    bt_notify(CZ_BT_EV_PAIRED, a);
}

static void on_user_confirm(const u8 *p)
{
    u8 a[6];
    bt_get_addr(a, p);
    u32 val = bt_le32(p + 6);
    bt_dev_t *d = dev_get(a);
    if (!d) {
        reply_addr(HCI_USER_CONFIRM_NEG_REPLY, a);
        return;
    }
    int r = 1;
    if (pair_handler)
        r = pair_handler(CZ_BT_PAIR_CONFIRM, a, val);
    else if (!pairable_for(d))
        r = 0;
    CZ_LOGI(BT_TAG, "pairing %s: confirm %06u -> %s", dev_label(d), (unsigned)val,
            r > 0 ? "accept" : r == 0 ? "reject" : "ask user");
    if (r < 0) {
        d->confirm_pending = true;
        d->confirm_kind = CZ_BT_PAIR_CONFIRM;
        return;
    }
    send_confirm(d, r > 0);
}

static void on_passkey_notify(const u8 *p)
{
    u8 a[6];
    bt_get_addr(a, p);
    u32 pk = bt_le32(p + 6);
    bt_dev_t *d = dev_get(a);
    char msg[96];
    snprintf(msg, sizeof(msg), "Type %06u on %s", (unsigned)pk, d ? dev_label(d) : "device");
    CZ_LOGI(BT_TAG, "pairing: %s", msg);
    if (pair_handler)
        pair_handler(CZ_BT_PAIR_DISPLAY, a, pk);
    else
        cz_ui_notify("Bluetooth pairing", msg);
}

static void on_io_cap_request(const u8 *p)
{
    u8 a[6];
    bt_get_addr(a, p);
    bt_dev_t *d = dev_get(a);
    if (!d) {
        u8 b[7];
        bt_put_addr(b, a);
        b[6] = HCI_ST_PAIRING_NOT_ALLOWED;
        bt_hci_cmd_async(HCI_IO_CAP_NEG_REPLY, b, 7);
        return;
    }
    if (!d->we_initiated && d->pair_state != PAIR_ACTIVE) {
        /* remote-initiated pairing */
        int r = pairable_for(d) ? 1 : 0;
        if (pair_handler)
            r = pair_handler(CZ_BT_PAIR_INCOMING, a, 0);
        if (r < 0) {
            d->confirm_pending = true;
            d->confirm_kind = EVT_IO_CAP_REQUEST;
            return;
        }
        if (r > 0)
            d->pair_state = PAIR_ACTIVE;
        send_io_cap_reply(d, r > 0);
        return;
    }
    send_io_cap_reply(d, true);
}

int cz_bt_pairing_reply(const u8 addr[6], bool accept)
{
    bt_dev_t *d = dev_find(addr);
    if (!d || !d->confirm_pending)
        return -CZ_ENOENT;
    d->confirm_pending = false;
    if (d->confirm_kind == CONFIRM_LE) {
        d->le_answer = accept;
        bt_os_wake();
        return 0;
    }
    if (d->confirm_kind == EVT_IO_CAP_REQUEST) {
        if (accept)
            d->pair_state = PAIR_ACTIVE;
        send_io_cap_reply(d, accept);
    } else {
        send_confirm(d, accept);
    }
    return 0;
}

/* The keys are no longer known there: pair again. */
static int le_secure(bt_dev_t *d)
{
    if (d->i.encrypted)
        return 0;
    int r = bt_le_encrypt(d->i.handle, d->le.rand, d->le.ediv, d->le.ltk);
    if (d->enc_status == HCI_ST_KEY_MISSING) {
        CZ_LOGW(BT_TAG, "%s lost our key: unpaired", dev_label(d));
        key_forget(d);
    }
    return r;
}

static void le_incoming_thread(void *arg)
{
    bt_dev_t *d = arg;
    u16 h = d->i.handle;
    int r = le_secure(d);
    if (r == 0)
        r = bt_hogp_start(d->i.d.addr, h);
    if (r < 0 && d->conn_state == CONN_UP && d->i.handle == h)
        cz_bt_disconnect(d->i.d.addr);
}

static void on_le_meta(const u8 *p, size_t len)
{
    if (len < 1)
        return;
    switch (p[0]) {
    case LE_EVT_ADV_REPORT:
        on_le_adv(p + 1, len - 1);
        break;
    case LE_EVT_CONN_COMPLETE: {
        if (len < 19)
            return;
        u8 st = p[1];
        u16 h = bt_le16(p + 2) & 0x0FFF;
        u8 a[6];
        bt_get_addr(a, p + 6);
        bool bg = le_bg;
        bt_dev_t *d = le_conn_dev;             /* a cancelled one comes without an address */
        le_bg = false;
        le_conn_dev = NULL;
        if (bg || !d) {
            if (st)
                return;
            for (int i = 0; i < MAX_DEVS && !d; i++)
                if (devs[i].used && devs[i].i.d.le && !memcmp(devs[i].air, a, 6))
                    d = &devs[i];
            if (!d && p[5] == 1)
                d = dev_by_rpa(a);
            if (!d && !(d = dev_get(a)))
                return;
            d->we_initiated = false;
        }
        d->i.d.le = true;
        if (st == 0) {
            conn_up(d, h, true);
            if (bg && d->has_ltk) {
                bt_os_thread("bt-hid", le_incoming_thread, d);
            }
            le_bg_start();                     /* the others */
        } else {
            d->conn_status = st;
            d->conn_state = CONN_NONE;
        }
        break;
    }
    default:
        break;
    }
}

void bt_hci_dispatch(const u8 *pkt, size_t len)
{
    if (len < 1)
        return;
    if (pkt[0] == H4_ACL) {
        if (len < 5)
            return;
        u16 hf = bt_le16(pkt + 1);
        u16 dl = bt_le16(pkt + 3);
        if ((size_t)dl + 5 > len)
            return;
        info.acl_rx++;
        in_rx = true;
        bt_l2cap_acl_rx(hf & 0x0FFF, (u8)((hf >> 12) & 3), pkt + 5, dl);
        in_rx = false;
        return;
    }
    if (pkt[0] == H4_SCO) {
        bt_hfp_sco_rx(pkt, len);
        return;
    }
    if (pkt[0] != H4_EVT || len < 3)
        return;
    info.events++;
    u8 evt = pkt[1];
    size_t plen = pkt[2];
    const u8 *p = pkt + 3;
    if (plen + 3 > len)
        return;
    in_rx = true;
    u8 a[6];
    bt_dev_t *d;
    switch (evt) {
    case EVT_CMD_COMPLETE:
        if (plen >= 3)
            cmd_done(bt_le16(p + 1), plen > 3 ? p[3] : 0, p + 3, (int)plen - 3, p[0]);
        break;
    case EVT_CMD_STATUS:
        if (plen >= 4) {
            u16 op = bt_le16(p + 2);
            if (op == HCI_INQUIRY && p[0])
                inquiry_active = false;
            cmd_done(op, p[0], NULL, 0, p[1]);
            if (op == HCI_LE_CREATE_CONN && p[0])
                le_bg = false;
            if (p[0] && (op == HCI_CREATE_CONN || op == HCI_AUTH_REQUESTED || op == HCI_REMOTE_NAME_REQ))
                CZ_LOGD(BT_TAG, "cmd %04x status 0x%02x", op, p[0]);
        }
        break;
    case EVT_INQUIRY_COMPLETE:
        inquiry_active = false;
        break;
    case EVT_INQUIRY_RESULT:
    case EVT_INQUIRY_RESULT_RSSI:
    case EVT_EXT_INQUIRY_RESULT:
        on_inquiry_result(evt, p, plen);
        break;
    case EVT_REMOTE_NAME_COMPLETE:
        if (plen >= 7) {
            bt_get_addr(a, p + 1);
            d = dev_find(a);
            if (d) {
                bool had = d->i.d.name[0] != 0;
                if (p[0] == 0)
                    dev_set_name(d, p + 7, plen - 7, true);
                if (!had && d->i.d.name[0] && d->has_key)
                    key_store(d);                /* paired by address: remember the name */
                d->name_pending = false;
            }
        }
        break;
    case EVT_CONN_COMPLETE:
        if (plen >= 11 && p[9] == 0x01) {        /* ACL links only */
            bt_get_addr(a, p + 3);
            d = dev_get(a);
            if (!d)
                break;
            d->i.bredr = true;
            if (p[0] == 0) {
                conn_up(d, bt_le16(p + 1) & 0x0FFF, false);
                d->i.encrypted = p[10] != 0;
            } else {
                d->conn_state = CONN_NONE;
                d->conn_status = p[0];
                CZ_LOGI(BT_TAG, "connection to %s failed: 0x%02x %s", dev_label(d), p[0],
                        cz_bt_hci_status_str(p[0]));
            }
        }
        break;
    case EVT_SYNC_CONN_COMPLETE:
        if (plen >= 3)
            bt_hfp_on_sync(p[0], bt_le16(p + 1) & 0x0FFF);
        break;
    case EVT_CONN_REQUEST:
        if (plen >= 10) {
            bt_get_addr(a, p);
            d = dev_get(a);
            u8 b[7];
            bt_put_addr(b, a);
            bool ok = d && p[9] == 0x01 && connectable && (d->has_key || discoverable);
            if (d) {
                d->i.d.cod = bt_le24(p + 6);
                d->i.bredr = true;
            }
            if (ok) {
                d->conn_state = CONN_PENDING;
                d->conn_status = -1;
                d->we_initiated = false;
                b[6] = 0x01;                     /* remain peripheral */
                bt_hci_cmd_async(HCI_ACCEPT_CONN_REQ, b, 7);
            } else {
                b[6] = HCI_ST_REJ_BDADDR;
                bt_hci_cmd_async(HCI_REJECT_CONN_REQ, b, 7);
            }
            CZ_LOGI(BT_TAG, "incoming connection from %s: %s", d ? dev_label(d) : "?", ok ? "accept" : "reject");
        }
        break;
    case EVT_DISCONN_COMPLETE:
        if (plen >= 4 && p[0] == 0 && !bt_hfp_on_disconnect(bt_le16(p + 1) & 0x0FFF)) {
            d = dev_by_handle(bt_le16(p + 1) & 0x0FFF);
            if (d)
                conn_down(d, p[3]);
        }
        break;
    case EVT_AUTH_COMPLETE:
        if (plen >= 3) {
            d = dev_by_handle(bt_le16(p + 1) & 0x0FFF);
            if (!d)
                break;
            d->auth_status = p[0];
            if (p[0] == HCI_ST_KEY_MISSING && d->has_key) {
                CZ_LOGW(BT_TAG, "%s lost our link key: unpaired", dev_label(d));
                key_forget(d);
            }
            if (d->pair_state == PAIR_ACTIVE) {
                d->pair_state = p[0] ? PAIR_FAILED : PAIR_DONE;
                if (p[0])
                    bt_notify(CZ_BT_EV_PAIR_FAILED, d->i.d.addr);
            }
        }
        break;
    case EVT_ENCRYPT_CHANGE:
        if (plen >= 4) {
            d = dev_by_handle(bt_le16(p + 1) & 0x0FFF);
            if (d) {
                d->enc_status = p[0];
                d->i.encrypted = p[0] == 0 && p[3];
            }
        }
        break;
    case EVT_NUM_COMP_PKTS:
        if (plen >= 1) {
            for (u8 k = 0; k < p[0] && 1u + 4u * (k + 1u) <= plen; k++) {
                u16 h = bt_le16(p + 1 + 4 * k) & 0x0FFF;
                u16 c = bt_le16(p + 3 + 4 * k);
                d = dev_by_handle(h);
                if (d && d->le_link && info.le_pkts)
                    le_credits = CZ_MIN(le_credits + c, (int)info.le_pkts);
                else
                    acl_credits = CZ_MIN(acl_credits + c, (int)info.acl_pkts);
            }
            aclq_flush();
        }
        break;
    case EVT_HARDWARE_ERROR:
        CZ_LOGE(BT_TAG, "controller hardware error 0x%02x", plen ? p[0] : 0);
        info.errors++;
        break;
    case EVT_DATA_BUFFER_OVERFLOW:
        CZ_LOGW(BT_TAG, "controller buffer overflow");
        info.errors++;
        break;
    case EVT_PIN_CODE_REQ:
        if (plen >= 6) {
            bt_get_addr(a, p);
            const char *pin = cz_setting_get("bt.pin", "0000");
            u8 b[23];
            memset(b, 0, sizeof(b));
            bt_put_addr(b, a);
            size_t pl = strlen(pin);
            d = dev_find(a);
            if (d && bt_hid_is_input(&d->i)) {       /* an old keyboard: the PIN is typed there */
                char msg[96];
                snprintf(msg, sizeof(msg), "Type %s and Enter on %s", pin, dev_label(d));
                cz_ui_notify("Bluetooth pairing", msg);
            }
            if (pl > 16)
                pl = 16;
            b[6] = (u8)pl;
            memcpy(b + 7, pin, pl);
            bt_hci_cmd_async(HCI_PIN_CODE_REPLY, b, 23);
            CZ_LOGI(BT_TAG, "legacy pairing: PIN requested, sent '%s'", pin);
        }
        break;
    case EVT_LINK_KEY_REQ:
        if (plen >= 6)
            on_link_key_request(p);
        break;
    case EVT_LINK_KEY_NOTIFY:
        if (plen >= 23)
            on_link_key_notify(p);
        break;
    case EVT_IO_CAP_REQUEST:
        if (plen >= 6)
            on_io_cap_request(p);
        break;
    case EVT_IO_CAP_RESPONSE:
        if (plen >= 9) {
            bt_get_addr(a, p);
            d = dev_find(a);
            if (d)
                d->remote_io = p[6];
        }
        break;
    case EVT_USER_CONFIRM_REQ:
        if (plen >= 10)
            on_user_confirm(p);
        break;
    case EVT_USER_PASSKEY_REQ:
        if (plen >= 6) {
            bt_get_addr(a, p);
            reply_addr(HCI_USER_PASSKEY_NEG_REPLY, a);   /* we only display */
        }
        break;
    case EVT_USER_PASSKEY_NOTIFY:
        if (plen >= 10)
            on_passkey_notify(p);
        break;
    case EVT_SIMPLE_PAIR_COMPLETE:
        if (plen >= 7) {
            bt_get_addr(a, p + 1);
            d = dev_find(a);
            if (d) {
                d->ssp_status = p[0];
                if (p[0]) {
                    CZ_LOGW(BT_TAG, "pairing with %s failed: 0x%02x %s", dev_label(d), p[0],
                            cz_bt_hci_status_str(p[0]));
                    if (d->pair_state == PAIR_ACTIVE && !d->we_initiated) {
                        d->pair_state = PAIR_FAILED;
                        bt_notify(CZ_BT_EV_PAIR_FAILED, a);
                    }
                } else if (!d->we_initiated && d->pair_state == PAIR_ACTIVE) {
                    d->pair_state = PAIR_DONE;
                }
            }
        }
        break;
    case EVT_LE_META:
        on_le_meta(p, plen);
        break;
    default:
        break;
    }
    in_rx = false;
}

int bt_hci_rx_once(int timeout_ms)
{
    static u8 buf[BT_H4_MAX];
    if (!tp || !link_up)
        return -CZ_ENODEV;
    int n = tp->recv(buf, sizeof(buf), timeout_ms);
    if (n > 0) {
        bt_hci_dispatch(buf, (size_t)n);
        bt_os_wake();
    }
    bt_hci_housekeeping();
    bt_a2dp_housekeeping();
    bt_avrcp_housekeeping();
    bt_auto_housekeeping();
    return n > 0 ? 1 : n;
}

/* ============================ controller init ================================ */
static int cmd_simple(u16 op, const void *p, u8 plen)
{
    return bt_hci_cmd(op, p, plen, NULL, 0, 2000);
}

static int write_scan_enable(void)
{
    u8 se = (u8)((discoverable ? 0x01 : 0) | (connectable ? 0x02 : 0));
    return cmd_simple(HCI_WRITE_SCAN_ENABLE, &se, 1);
}

static int write_eir(void)
{
    if (!(info.features[6] & 0x01))
        return 0;
    u8 b[241];
    memset(b, 0, sizeof(b));
    size_t nl = strlen(local_name);
    if (nl > 200)
        nl = 200;
    size_t o = 1;                         /* FEC required = 0 */
    b[o++] = (u8)(nl + 1);
    b[o++] = 0x09;
    memcpy(b + o, local_name, nl);
    o += nl;
    b[o++] = 3;                           /* 16-bit service UUIDs: A2DP source */
    b[o++] = 0x03;
    bt_put16(b + o, 0x110A);
    return cmd_simple(HCI_WRITE_EIR, b, sizeof(b));
}

static int le_adv_update(void)
{
    if (!info.le)
        return 0;
    u8 en = 0;
    cmd_simple(HCI_LE_SET_ADV_ENABLE, &en, 1);
    if (!discoverable)
        return 0;
    u8 prm[15];
    memset(prm, 0, sizeof(prm));
    bt_put16(prm + 0, 0x0640);            /* 1 s interval: cheap on battery */
    bt_put16(prm + 2, 0x0800);
    prm[4] = 0x03;                        /* ADV_NONCONN_IND */
    prm[13] = 0x07;                       /* all channels */
    cmd_simple(HCI_LE_SET_ADV_PARAMS, prm, sizeof(prm));
    u8 ad[32];
    memset(ad, 0, sizeof(ad));
    size_t nl = strlen(local_name);
    if (nl > 26)
        nl = 26;
    ad[1] = 2; ad[2] = 0x01; ad[3] = 0x02 | 0x18;   /* general discoverable, LE+BR/EDR */
    ad[4] = (u8)(nl + 1); ad[5] = 0x09;
    memcpy(ad + 6, local_name, nl);
    ad[0] = (u8)(5 + nl);
    cmd_simple(HCI_LE_SET_ADV_DATA, ad, sizeof(ad));
    en = 1;
    return cmd_simple(HCI_LE_SET_ADV_ENABLE, &en, 1);
}

static int hci_init(void)
{
    u8 r[80];
    int n;
    if ((n = bt_hci_cmd(HCI_RESET, NULL, 0, r, sizeof(r), 4000)) < 0) {
        CZ_LOGE(BT_TAG, "controller does not answer HCI_Reset (%d)", n);
        return n;
    }
    if (bt_hci_cmd(HCI_READ_LOCAL_VERSION, NULL, 0, r, sizeof(r), 2000) >= 9) {
        info.hci_version = r[1];
        info.hci_revision = bt_le16(r + 2);
        info.lmp_version = r[4];
        info.manufacturer = bt_le16(r + 5);
        info.lmp_subversion = bt_le16(r + 7);
    }
    if (bt_hci_cmd(HCI_READ_LOCAL_FEATURES, NULL, 0, r, sizeof(r), 2000) >= 9)
        memcpy(info.features, r + 1, 8);
    info.ssp = (info.features[6] & 0x08) != 0;
    info.le = (info.features[4] & 0x40) != 0;
    if (bt_hci_cmd(HCI_READ_BD_ADDR, NULL, 0, r, sizeof(r), 2000) >= 7)
        bt_get_addr(local_addr, r + 1);
    if (bt_hci_cmd(HCI_READ_BUFFER_SIZE, NULL, 0, r, sizeof(r), 2000) >= 8) {
        info.acl_mtu = bt_le16(r + 1);
        info.acl_pkts = bt_le16(r + 4);
    }
    if (!info.acl_mtu)
        info.acl_mtu = 27;
    if (!info.acl_pkts)
        info.acl_pkts = 1;
    acl_credits = info.acl_pkts;
    static const u8 evmask[8] = { 0xFF, 0xFF, 0xFB, 0xFF, 0x07, 0xF8, 0xBF, 0x3D };
    cmd_simple(HCI_SET_EVENT_MASK, evmask, 8);
    if (info.le) {
        u8 lh[2] = { 1, 0 };
        cmd_simple(HCI_WRITE_LE_HOST_SUPP, lh, 2);
        static const u8 lemask[8] = { 0x1F, 0, 0, 0, 0, 0, 0, 0 };
        cmd_simple(HCI_LE_SET_EVENT_MASK, lemask, 8);
        if (bt_hci_cmd(HCI_LE_READ_BUFFER_SIZE, NULL, 0, r, sizeof(r), 2000) >= 4) {
            info.le_mtu = bt_le16(r + 1);
            info.le_pkts = r[3];
        }
        le_credits = info.le_pkts;
    }
    if (info.ssp) {
        u8 one = 1;
        cmd_simple(HCI_WRITE_SSP_MODE, &one, 1);
    }
    u8 im = (info.features[6] & 0x01) ? 2 : (info.features[3] & 0x40) ? 1 : 0;
    cmd_simple(HCI_WRITE_INQUIRY_MODE, &im, 1);
    u8 lp[2];
    bt_put16(lp, 0x0005);                  /* role switch + sniff (power save) */
    cmd_simple(HCI_WRITE_DEF_LINK_POLICY, lp, 2);
    u8 pt[2];
    bt_put16(pt, 0x2000);                  /* 5.12 s page timeout */
    cmd_simple(HCI_WRITE_PAGE_TIMEOUT, pt, 2);
    u8 cod[3];
    bt_put24(cod, COD_CARDPUTER);
    cmd_simple(HCI_WRITE_CLASS_OF_DEV, cod, 3);
    u8 nm[248];
    memset(nm, 0, sizeof(nm));
    strncpy((char *)nm, local_name, sizeof(nm) - 1);
    cmd_simple(HCI_WRITE_LOCAL_NAME, nm, sizeof(nm));
    write_eir();
    int rr = write_scan_enable();
    le_adv_update();
    char as[18];
    cz_bt_addr_str(local_addr, as);
    CZ_LOGI(BT_TAG, "controller up: %s hci %u.%04x lmp %u.%04x manuf %u%s%s acl %u x %u", as,
            info.hci_version, info.hci_revision, info.lmp_version, info.lmp_subversion,
            info.manufacturer, info.ssp ? " ssp" : "", info.le ? " le" : "", info.acl_pkts, info.acl_mtu);
    return rr < 0 ? rr : 0;
}

/* ============================ power ======================================== */
static void runtime_reset(void)
{
    cq_head = cq_count = 0;
    memset(inflight, 0, sizeof(inflight));
    cmd_credits = 1;
    kicking = false;
    aq_head = aq_count = 0;
    acl_credits = le_credits = 0;
    inquiry_active = false;
    le_scanning = false;
    le_bg = false;
    le_conn_dev = NULL;
    for (int i = 0; i < MAX_DEVS; i++) {
        bt_dev_t *d = &devs[i];
        if (!d->used)
            continue;
        d->conn_state = CONN_NONE;
        d->i.d.connected = false;
        d->i.encrypted = false;
        d->i.handle = 0xFFFF;
        d->pair_state = PAIR_NONE;
        d->confirm_pending = false;
        d->name_pending = false;
        d->we_initiated = false;
    }
    bt_l2cap_reset();
}

static bool any_conn_up(void)
{
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].conn_state == CONN_UP)
            return true;
    return false;
}

static int power_off_locked(void)
{
    if (state == CZ_BT_OFF && !link_up)
        return 0;
    bt_auto_cancel();
    if (link_up) {
        bool any = false;
        for (int i = 0; i < MAX_DEVS; i++) {
            bt_dev_t *d = &devs[i];
            if (d->used && d->conn_state == CONN_UP) {
                u8 b[3];
                bt_put16(b, d->i.handle);
                b[2] = HCI_ST_REMOTE_USER_TERM;
                bt_hci_cmd_async(HCI_DISCONNECT, b, 3);
                any = true;
            }
        }
        if (any)
            BT_WAIT(!any_conn_up(), 1500);
    }
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].conn_state == CONN_UP)
            conn_down(&devs[i], HCI_ST_LOCAL_HOST_TERM);
    link_up = false;
    if (tp)
        tp->close();          /* wakes the RX thread out of recv() */
    bt_os_rx_stop();
    /* fail everything still waiting */
    for (int i = 0; i < INFLIGHT_N; i++)
        if (inflight[i].used)
            req_finish(inflight[i].req, -CZ_ENODEV, NULL, 0);
    for (int k = 0; k < cq_count; k++)
        req_finish(cmdq[(cq_head + k) % CMDQ_N].req, -CZ_ENODEV, NULL, 0);
    runtime_reset();
    state = CZ_BT_OFF;
    discoverable = false;
    bt_os_wake();
    CZ_LOGI(BT_TAG, "powered off");
    bt_notify(CZ_BT_EV_POWER, NULL);
    return 0;
}

static int power_on_locked(void)
{
    if (state != CZ_BT_OFF)
        return 0;
    if (!tp)
        return -CZ_ENODEV;
    runtime_reset();
    strncpy(local_name, cz_setting_get("bt.name", "Cardputer"), sizeof(local_name) - 1);
    local_name[sizeof(local_name) - 1] = 0;
    keys_load();
    int r = tp->open();
    if (r < 0) {
        CZ_LOGE(BT_TAG, "transport %s open failed: %d", tp->name, r);
        return r;
    }
    link_up = true;
    r = bt_os_rx_start();
    if (r < 0) {
        link_up = false;
        tp->close();
        return r;
    }
    r = hci_init();
    if (r < 0) {
        state = CZ_BT_ON;      /* so power_off cleans up */
        power_off_locked();
        return r;
    }
    state = CZ_BT_ON;
    le_bg_start();
    bt_auto_power_on();
    bt_notify(CZ_BT_EV_POWER, NULL);
    return 0;
}

int cz_bt_power(bool on)
{
    bt_os_lock();
    int r = on ? power_on_locked() : power_off_locked();
    bt_os_unlock();
    if (r == 0 && cz_setting_get_int("bt.enabled", 0) != (on ? 1 : 0))
        cz_setting_set_int("bt.enabled", on ? 1 : 0);   /* restored at boot */
    return r;
}

int cz_bt_state(void) { return state; }

int cz_bt_local_addr(u8 addr[6])
{
    if (state == CZ_BT_OFF)
        return -CZ_EAGAIN;
    memcpy(addr, local_addr, 6);
    return 0;
}

void bt_hci_set_firmware(const char *name)
{
    strncpy(info.firmware, name ? name : "", sizeof(info.firmware) - 1);
    info.firmware[sizeof(info.firmware) - 1] = 0;
}

int cz_bt_info(cz_bt_info_t *out)
{
    *out = info;
    return 0;
}

/* ============================ scan ========================================= */
static int cmp_rssi(const void *a, const void *b)
{
    const cz_bt_device_t *x = a, *y = b;
    return y->rssi - x->rssi;
}

static void resolve_name(bt_dev_t *d, int timeout_ms)
{
    u8 b[10];
    bt_put_addr(b, d->i.d.addr);
    b[6] = d->psrm;
    b[7] = 0;
    bt_put16(b + 8, (u16)(d->clock_valid ? (d->clock_offset | 0x8000) : 0));
    d->name_pending = true;
    if (bt_hci_cmd(HCI_REMOTE_NAME_REQ, b, 10, NULL, 0, 2000) < 0) {
        d->name_pending = false;
        return;
    }
    if (BT_WAIT(!d->name_pending || state == CZ_BT_OFF, timeout_ms) < 0) {
        bt_hci_cmd(HCI_REMOTE_NAME_REQ_CANCEL, b, 6, NULL, 0, 1000);
        BT_WAIT(!d->name_pending, 1000);
        d->name_pending = false;
    }
}

int cz_bt_scan(cz_bt_device_t *out, int max, int timeout_ms)
{
    bt_os_lock();
    if (state == CZ_BT_OFF) {
        bt_os_unlock();
        return -CZ_EAGAIN;
    }
    if (timeout_ms <= 0)
        timeout_ms = 5000;
    state = CZ_BT_SCANNING;
    for (int i = 0; i < MAX_DEVS; i++)
        devs[i].seen_scan = false;
    /* BR/EDR inquiry (GIAC), length in 1.28 s units */
    u8 inq[5] = { 0x33, 0x8B, 0x9E, 0, 0 };
    int len = (timeout_ms + 1279) / 1280;
    inq[3] = (u8)CZ_CLAMP(len, 1, 0x30);
    inquiry_active = true;
    if (bt_hci_cmd(HCI_INQUIRY, inq, 5, NULL, 0, 2000) < 0)
        inquiry_active = false;
    /* LE active scan, 50 % duty cycle */
    if (info.le) {
        le_bg_stop();
        u8 sp[7] = { 0x01, 0, 0, 0, 0, 0x00, 0x00 };
        bt_put16(sp + 1, 0x0060);
        bt_put16(sp + 3, 0x0030);
        cmd_simple(HCI_LE_SET_SCAN_PARAMS, sp, 7);
        u8 en[2] = { 1, 0 };
        if (cmd_simple(HCI_LE_SET_SCAN_ENABLE, en, 2) >= 0)
            le_scanning = true;
    }
    BT_WAIT(state == CZ_BT_OFF, timeout_ms);
    if (state != CZ_BT_OFF) {
        if (inquiry_active) {
            cmd_simple(HCI_INQUIRY_CANCEL, NULL, 0);
            inquiry_active = false;
        }
        if (le_scanning) {
            u8 en[2] = { 0, 0 };
            cmd_simple(HCI_LE_SET_SCAN_ENABLE, en, 2);
            le_scanning = false;
        }
        le_bg_start();
        /* BR/EDR devices that sent no name in EIR: remote name request */
        int asked = 0;
        for (int i = 0; i < MAX_DEVS && asked < NAME_RESOLVE_MAX && state != CZ_BT_OFF; i++) {
            bt_dev_t *d = &devs[i];
            if (d->used && d->seen_scan && d->i.bredr && !d->name_complete) {
                resolve_name(d, 3000);
                asked++;
            }
        }
    }
    int n = 0;
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && devs[i].seen_scan && n < max && out)
            out[n++] = devs[i].i.d;
    if (out && n > 1)
        qsort(out, (size_t)n, sizeof(*out), cmp_rssi);
    if (state == CZ_BT_SCANNING)
        state = CZ_BT_ON;
    bt_os_unlock();
    return n;
}

/* ============================ connections ==================================== */
static int deadline_left(u64 dl)
{
    u64 now = bt_os_ms();
    return now >= dl ? 0 : (int)(dl - now);
}

static int acl_connect(bt_dev_t *d, u64 dl)
{
    if (d->conn_state == CONN_UP)
        return 0;
    bool le = d->i.d.le && !d->i.bredr;
    d->conn_status = -1;
    d->conn_state = CONN_PENDING;
    d->we_initiated = true;
    int r;
    if (le) {
        le_bg_stop();
        le_conn_dev = d;
        u8 b[25];
        memset(b, 0, sizeof(b));
        bt_put16(b + 0, 0x0060);           /* scan interval */
        bt_put16(b + 2, 0x0030);           /* scan window */
        b[4] = 0;                          /* no white list */
        b[5] = d->air_type;
        bt_put_addr(b + 6, d->air);
        b[12] = 0;                         /* own address public */
        bt_put16(b + 13, 0x0018);          /* conn interval 30..50 ms */
        bt_put16(b + 15, 0x0028);
        bt_put16(b + 17, 0x0000);          /* latency */
        bt_put16(b + 19, 0x01F4);          /* supervision 5 s */
        r = bt_hci_cmd(HCI_LE_CREATE_CONN, b, 25, NULL, 0, 2000);
    } else {
        u8 b[13];
        bt_put_addr(b, d->i.d.addr);
        bt_put16(b + 6, 0xCC18);           /* DM1/DH1/DM3/DH3/DM5/DH5 */
        b[8] = d->psrm;
        b[9] = 0;
        bt_put16(b + 10, (u16)(d->clock_valid ? (d->clock_offset | 0x8000) : 0));
        b[12] = 0x01;                      /* allow role switch */
        r = bt_hci_cmd(HCI_CREATE_CONN, b, 13, NULL, 0, 2000);
    }
    if (r < 0) {
        d->conn_state = CONN_NONE;
        if (le)
            le_conn_dev = NULL;
        return r;
    }
    r = BT_WAIT(d->conn_status >= 0 || state == CZ_BT_OFF, deadline_left(dl));
    if (r < 0) {
        if (le) {
            cmd_simple(HCI_LE_CREATE_CONN_CANCEL, NULL, 0);
        } else {
            u8 b[6];
            bt_put_addr(b, d->i.d.addr);
            cmd_simple(HCI_CREATE_CONN_CANCEL, b, 6);
        }
        BT_WAIT(d->conn_status >= 0, 2000);
        if (d->conn_state == CONN_UP)
            return 0;
        d->conn_state = CONN_NONE;
        return -CZ_ETIMEDOUT;
    }
    if (d->conn_state != CONN_UP)
        return bt_hci_err(d->conn_status > 0 ? d->conn_status : HCI_ST_UNKNOWN_CONN);
    return 0;
}

/* Authenticate (pairing if we have no key) and enable encryption. */
static int authenticate(bt_dev_t *d, u64 dl)
{
    d->auth_status = -1;
    u8 b[3];
    bt_put16(b, d->i.handle);
    int r = bt_hci_cmd(HCI_AUTH_REQUESTED, b, 2, NULL, 0, 2000);
    if (r < 0)
        return r;
    r = BT_WAIT(d->auth_status >= 0 || d->conn_state != CONN_UP, deadline_left(dl));
    if (r < 0)
        return r;
    if (d->auth_status)
        return bt_hci_err(d->auth_status);
    if (d->i.encrypted)
        return 0;
    d->enc_status = -1;
    b[2] = 1;                              /* encryption on */
    r = bt_hci_cmd(HCI_SET_CONN_ENCRYPT, b, 3, NULL, 0, 2000);
    if (r < 0)
        return r;
    r = BT_WAIT(d->enc_status >= 0 || d->conn_state != CONN_UP, deadline_left(dl) + 2000);
    if (r < 0)
        return r;
    return d->enc_status ? bt_hci_err(d->enc_status) : 0;
}

static bt_dev_t *dev_for_op(const u8 addr[6], int *err)
{
    if (state == CZ_BT_OFF) {
        *err = -CZ_EAGAIN;
        return NULL;
    }
    bt_dev_t *d = dev_get(addr);
    if (!d)
        *err = -CZ_ENOMEM;
    return d;
}

/* ---- LE pairing: what smp.c needs, and the whole of it ---- */
int bt_le_encrypt(u16 handle, const u8 rnd[8], const u8 ediv[2], const u8 ltk[16])
{
    bt_dev_t *d = dev_by_handle(handle);
    if (!d)
        return -CZ_ENOTCONN;
    u8 b[28];
    bt_put16(b, handle);
    memcpy(b + 2, rnd, 8);
    memcpy(b + 10, ediv, 2);
    memcpy(b + 12, ltk, 16);
    d->enc_status = -1;
    int r = bt_hci_cmd(HCI_LE_START_ENCRYPTION, b, 28, NULL, 0, 2000);
    if (r < 0)
        return r;
    r = BT_WAIT(d->enc_status >= 0 || d->conn_state != CONN_UP, 10000);
    if (r < 0)
        return r;
    return d->enc_status ? bt_hci_err(d->enc_status) : d->i.encrypted ? 0 : -CZ_EAUTH;
}

static bt_dev_t *pairing_le;                  /* smp.c knows the address on the air */

void bt_pair_show(const u8 addr[6], u32 passkey)
{
    u8 p[10];
    bt_put_addr(p, pairing_le ? pairing_le->i.d.addr : addr);
    bt_put32(p + 6, passkey);
    on_passkey_notify(p);
}

bool bt_pair_confirm(const u8 addr[6], u32 value, u64 dl)
{
    bt_dev_t *d = pairing_le;
    if (!d)
        return false;
    int r = pair_handler ? pair_handler(CZ_BT_PAIR_CONFIRM, d->i.d.addr, value) : 1;
    CZ_LOGI(BT_TAG, "pairing %s: confirm %06u -> %s", dev_label(d), (unsigned)value,
            r > 0 ? "accept" : r == 0 ? "reject" : "ask user");
    if (r >= 0)
        return r > 0;
    d->le_answer = -1;
    d->confirm_pending = true;
    d->confirm_kind = CONFIRM_LE;
    BT_WAIT(d->le_answer >= 0 || d->conn_state != CONN_UP, deadline_left(dl));
    d->confirm_pending = false;
    return d->le_answer > 0;
}

static int le_pair(bt_dev_t *d, u64 dl)
{
    CZ_LOGI(BT_TAG, "pairing with %s (LE)", dev_label(d));
    int r = acl_connect(d, dl);
    if (r < 0)
        return r;
    if (d->has_ltk)
        key_forget(d);
    if (d->i.encrypted)                        /* only a new link pairs anew */
        return -CZ_EBUSY;
    d->pair_state = PAIR_ACTIVE;
    pairing_le = d;
    bt_le_keys_t k;
    r = bt_smp_pair(d->i.handle, local_addr, d->air, d->air_type, io_cap, &k, dl);
    pairing_le = NULL;
    if (r < 0) {
        cz_bt_disconnect(d->i.d.addr);
        return r;
    }
    d->le = k;
    d->has_ltk = true;
    d->i.d.paired = true;
    d->i.key_type = k.mitm ? 5 : 4;
    d->i.addr_type = d->air_type;
    if (k.has_irk && !dev_find(k.id_addr)) {   /* its real address: the private one changes */
        memcpy(d->i.d.addr, k.id_addr, 6);
        d->i.addr_type = k.id_type;
    }
    le_key_store(d);
    CZ_LOGI(BT_TAG, "paired with %s (LE%s)", dev_label(d), k.sc ? ", secure connections" : "");
    bt_notify(CZ_BT_EV_PAIRED, d->i.d.addr);
    if (bt_hid_is_input(&d->i))
        bt_hogp_start(d->i.d.addr, d->i.handle);
    return 0;
}

int cz_bt_pair(const u8 addr[6], int timeout_ms)
{
    int r = 0;
    bt_os_lock();
    bt_dev_t *d = dev_for_op(addr, &r);
    if (!d)
        goto out;
    if (timeout_ms <= 0)
        timeout_ms = 30000;
    u64 dl = bt_os_ms() + (u64)timeout_ms;
    if (d->i.d.le && !d->i.bredr) {
        r = le_pair(d, dl);
        le_bg_start();
        goto fail_le;
    }
    CZ_LOGI(BT_TAG, "pairing with %s", dev_label(d));
    r = acl_connect(d, dl);
    if (r < 0)
        goto fail;
    if (d->has_key)
        key_forget(d);                     /* fresh bonding */
    d->pair_state = PAIR_ACTIVE;
    d->we_initiated = true;
    r = authenticate(d, dl);
    if (r == 0 && !d->has_key)
        r = -CZ_EAUTH;
fail:
fail_le:
    d->pair_state = r == 0 ? PAIR_DONE : PAIR_FAILED;
    if (r < 0) {
        CZ_LOGW(BT_TAG, "pairing with %s failed: %d (hci 0x%02x %s)", dev_label(d), r, last_status,
                cz_bt_hci_status_str(last_status));
        bt_notify(CZ_BT_EV_PAIR_FAILED, d->i.d.addr);
    } else if (d->has_key && bt_hid_is_input(&d->i)) {
        bt_hid_connect(d->i.d.addr, d->i.handle);          /* paired either way; it can connect later */
    }
out:
    bt_os_unlock();
    return r;
}

int cz_bt_connect(const u8 addr[6], int timeout_ms)
{
    int r = cz_bt_connect_link(addr, timeout_ms);
    bt_dev_t *d = dev_find(addr);
    if (r < 0 || !d || !bt_hid_is_input(&d->i))
        return r;
    bt_os_lock();
    if (d->has_key && !d->le_link)
        r = bt_hid_connect(d->i.d.addr, d->i.handle);
    else if (d->has_ltk && d->le_link)
        r = bt_hogp_start(d->i.d.addr, d->i.handle);
    bt_os_unlock();
    return r;
}

int cz_bt_connect_link(const u8 addr[6], int timeout_ms)
{
    int r = 0;
    bt_os_lock();
    bt_dev_t *d = dev_for_op(addr, &r);
    if (!d)
        goto out;
    if (timeout_ms <= 0)
        timeout_ms = 10000;
    u64 dl = bt_os_ms() + (u64)timeout_ms;
    r = acl_connect(d, dl);
    if (r == 0 && d->has_key && !d->le_link && !d->i.encrypted) {
        d->we_initiated = true;
        r = authenticate(d, dl);
        if (r < 0)
            CZ_LOGW(BT_TAG, "authentication with %s failed: %d", dev_label(d), r);
    }
    if (r == 0 && d->has_ltk && d->le_link)
        r = le_secure(d);
    le_bg_start();
out:
    bt_os_unlock();
    return r;
}

int cz_bt_disconnect(const u8 addr[6])
{
    int r = 0;
    bt_os_lock();
    bt_dev_t *d = state == CZ_BT_OFF ? NULL : dev_find(addr);
    if (!d || d->conn_state != CONN_UP) {
        r = state == CZ_BT_OFF ? -CZ_EAGAIN : -CZ_ENOTCONN;
        goto out;
    }
    u8 b[3];
    bt_put16(b, d->i.handle);
    b[2] = HCI_ST_REMOTE_USER_TERM;
    d->conn_state = CONN_CLOSING;
    r = bt_hci_cmd(HCI_DISCONNECT, b, 3, NULL, 0, 2000);
    if (r >= 0)
        r = BT_WAIT(d->conn_state == CONN_NONE, 3000);
    if (r < 0 && d->conn_state == CONN_CLOSING)
        d->conn_state = CONN_UP;
    if (r > 0)
        r = 0;
out:
    bt_os_unlock();
    return r;
}

int cz_bt_unpair(const u8 addr[6])
{
    bt_dev_t *d = dev_find(addr);
    if (!d || (!d->has_key && !d->has_ltk)) {
        /* still clear any stale settings entry */
        bt_dev_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        memcpy(tmp.i.d.addr, addr, 6);
        key_forget(&tmp);
        return d ? 0 : -CZ_ENOENT;
    }
    if (d->conn_state == CONN_UP)
        cz_bt_disconnect(addr);
    key_forget(d);
    return 0;
}

/* ============================ adapter settings =============================== */
int cz_bt_set_name(const char *name)
{
    if (!name || !*name)
        return -CZ_EINVAL;
    bt_os_lock();
    strncpy(local_name, name, sizeof(local_name) - 1);
    local_name[sizeof(local_name) - 1] = 0;
    cz_setting_set("bt.name", local_name);
    int r = 0;
    if (state != CZ_BT_OFF) {
        u8 nm[248];
        memset(nm, 0, sizeof(nm));
        strncpy((char *)nm, local_name, sizeof(nm) - 1);
        r = cmd_simple(HCI_WRITE_LOCAL_NAME, nm, sizeof(nm));
        if (r >= 0)
            r = write_eir();
        if (r >= 0 && discoverable)
            r = le_adv_update();
    }
    bt_os_unlock();
    return r < 0 ? r : 0;
}

int cz_bt_get_name(char *out, size_t max)
{
    if (state == CZ_BT_OFF) {
        strncpy(local_name, cz_setting_get("bt.name", local_name), sizeof(local_name) - 1);
        local_name[sizeof(local_name) - 1] = 0;
    }
    strncpy(out, local_name, max);
    if (max)
        out[max - 1] = 0;
    return 0;
}

int cz_bt_set_discoverable(bool on)
{
    bt_os_lock();
    int r = -CZ_EAGAIN;
    if (state != CZ_BT_OFF) {
        discoverable = on;
        int secs = cz_setting_get_int("bt.discoverable_s", 180);
        discoverable_until = on && secs > 0 ? bt_os_ms() + (u64)secs * 1000u : 0;
        r = write_scan_enable();
        if (r >= 0)
            r = le_adv_update();
    }
    bt_os_unlock();
    return r < 0 ? r : 0;
}

bool cz_bt_is_discoverable(void) { return discoverable; }

int cz_bt_set_connectable(bool on)
{
    bt_os_lock();
    connectable = on;
    int r = state != CZ_BT_OFF ? write_scan_enable() : 0;
    bt_os_unlock();
    return r < 0 ? r : 0;
}

void cz_bt_set_pairing_handler(cz_bt_pair_handler_t fn) { pair_handler = fn; }

void cz_bt_set_io_capability(int cap)
{
    if (cap >= CZ_BT_IO_DISPLAY_ONLY && cap <= CZ_BT_IO_NO_IO)
        io_cap = cap;
}

/* ============================ device queries ================================= */
static int cmp_dev(const void *a, const void *b)
{
    const bt_dev_t *x = *(bt_dev_t *const *)a, *y = *(bt_dev_t *const *)b;
    int px = (x->i.d.connected ? 2 : 0) + (x->i.d.paired ? 1 : 0);
    int py = (y->i.d.connected ? 2 : 0) + (y->i.d.paired ? 1 : 0);
    if (px != py)
        return py - px;
    return x->i.last_seen_ms < y->i.last_seen_ms ? 1 : x->i.last_seen_ms > y->i.last_seen_ms ? -1 : 0;
}

int cz_bt_devices(cz_bt_device_t *out, int max)
{
    if (state == CZ_BT_OFF && !devs[0].used)
        keys_load();   /* show paired devices even while off */
    bt_dev_t *list[MAX_DEVS];
    int n = 0;
    for (int i = 0; i < MAX_DEVS; i++)
        if (devs[i].used && (devs[i].i.last_seen_ms || devs[i].has_key || devs[i].i.d.connected))
            list[n++] = &devs[i];
    qsort(list, (size_t)n, sizeof(list[0]), cmp_dev);
    int k = 0;
    for (; k < n && k < max; k++)
        out[k] = list[k]->i.d;
    return k;
}

int cz_bt_device_info(const u8 addr[6], cz_bt_devinfo_t *out)
{
    bt_dev_t *d = dev_find(addr);
    if (!d)
        return -CZ_ENOENT;
    *out = d->i;
    return 0;
}

int cz_bt_link_info(const u8 addr[6], int *rssi, int *quality)
{
    bt_dev_t *d = dev_find(addr);
    if (!d || d->conn_state != CONN_UP)
        return -CZ_ENOTCONN;
    u8 h[2], r[8];
    bt_put16(h, d->i.handle);
    int n = cz_bt_hci_command(HCI_READ_RSSI, h, 2, r, sizeof(r), 500);
    if (n < 0)
        return n;
    if (n < 4 || r[0])
        return -CZ_EIO;
    *rssi = (i8)r[3];
    n = cz_bt_hci_command(HCI_READ_LINK_QUALITY, h, 2, r, sizeof(r), 500);
    *quality = n >= 4 && !r[0] ? r[3] : -1;
    return 0;
}

int cz_bt_find(const char *s, u8 addr[6])
{
    if (!s || !*s)
        return -CZ_EINVAL;
    if (cz_bt_addr_parse(s, addr) == 0)
        return 0;
    size_t n = strlen(s);
    bt_dev_t *best = NULL;
    for (int i = 0; i < MAX_DEVS; i++) {
        bt_dev_t *d = &devs[i];
        if (d->used && d->i.d.name[0] && !strncasecmp(d->i.d.name, s, n)) {
            if (!best || d->i.last_seen_ms > best->i.last_seen_ms)
                best = d;
        }
    }
    if (!best)
        return -CZ_ENOENT;
    memcpy(addr, best->i.d.addr, 6);
    return 0;
}

void bt_hci_reset_state(void)
{
    memset(devs, 0, sizeof(devs));
    runtime_reset();
    discoverable = false;
    connectable = true;
    pair_handler = NULL;
    memset(listeners, 0, sizeof(listeners));
    memset(&info, 0, sizeof(info));
    info.transport = tp ? tp->name : NULL;
    state = CZ_BT_OFF;
    link_up = false;
    io_cap = CZ_BT_IO_DISPLAY_YESNO;
}
