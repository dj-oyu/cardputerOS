/* L2CAP (BR/EDR basic mode): ACL reassembly, signalling channel, connection
 * oriented channels for registered PSMs (AVDTP).  Incoming requests for other
 * PSMs are refused politely; information/echo requests answered.  LE links
 * have the fixed channels only: ATT (gatt.c), SMP (smp.c), LE signalling.   */
#include <string.h>
#include <cz/kernel.h>
#include "bt_internal.h"

#define MAX_CHANS   16
#define MAX_LINKS   4
#define RX_MAX      1100
#define OUR_MTU     1021

enum {
    SIG_CMD_REJECT = 0x01, SIG_CONN_REQ = 0x02, SIG_CONN_RSP = 0x03, SIG_CONF_REQ = 0x04,
    SIG_CONF_RSP = 0x05, SIG_DISC_REQ = 0x06, SIG_DISC_RSP = 0x07, SIG_ECHO_REQ = 0x08,
    SIG_ECHO_RSP = 0x09, SIG_INFO_REQ = 0x0A, SIG_INFO_RSP = 0x0B,
};

static bt_l2cap_chan_t chans[MAX_CHANS];
static struct { bool used; u16 handle; u16 len, need; u8 buf[RX_MAX]; } links[MAX_LINKS];
static struct { u16 psm; bt_l2cap_accept_t accept; } psms[8];
static u8 next_ident = 1;
static u16 next_cid = 0x0040;

void bt_l2cap_register_psm(u16 psm, bt_l2cap_accept_t accept)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(psms); i++)
        if (!psms[i].psm || psms[i].psm == psm) {
            psms[i].psm = psm;
            psms[i].accept = accept;
            return;
        }
}

void bt_l2cap_reset(void)
{
    memset(chans, 0, sizeof(chans));
    memset(links, 0, sizeof(links));
}

static u8 ident(void)
{
    u8 i = next_ident++;
    if (next_ident == 0)
        next_ident = 1;
    return i;
}

static bt_l2cap_chan_t *chan_alloc(u16 handle, u16 psm)
{
    for (int i = 0; i < MAX_CHANS; i++) {
        bt_l2cap_chan_t *c = &chans[i];
        if (!c->used) {
            memset(c, 0, sizeof(*c));
            c->used = true;
            c->handle = handle;
            c->psm = psm;
            c->rmtu = 672;
            /* unique local CID */
            for (;;) {
                u16 cid = next_cid++;
                if (next_cid < 0x0040)
                    next_cid = 0x0040;
                bool clash = false;
                for (int k = 0; k < MAX_CHANS; k++)
                    clash |= chans[k].used && &chans[k] != c && chans[k].lcid == cid;
                if (!clash) {
                    c->lcid = cid;
                    break;
                }
            }
            return c;
        }
    }
    return NULL;
}

static bt_l2cap_chan_t *chan_by_lcid(u16 handle, u16 lcid)
{
    for (int i = 0; i < MAX_CHANS; i++)
        if (chans[i].used && chans[i].handle == handle && chans[i].lcid == lcid)
            return &chans[i];
    return NULL;
}

static void chan_close(bt_l2cap_chan_t *c)
{
    if (!c->used)
        return;
    c->state = L2CAP_ST_CLOSED;
    if (c->closed)
        c->closed(c);
    c->used = false;
}

static int send_pdu(u16 handle, u16 cid, const u8 *data, size_t len)
{
    u8 pdu[RX_MAX + 8];
    if (len + 4 > sizeof(pdu))
        return -CZ_EINVAL;
    bt_put16(pdu, (u16)len);
    bt_put16(pdu + 2, cid);
    memcpy(pdu + 4, data, len);
    return bt_acl_send(handle, pdu, len + 4, 2000);
}

static int sig_send(u16 handle, u8 code, u8 id, const u8 *data, u16 len)
{
    u8 b[64];
    if (len + 4u > sizeof(b))
        return -CZ_EINVAL;
    b[0] = code;
    b[1] = id;
    bt_put16(b + 2, len);
    if (len)
        memcpy(b + 4, data, len);
    return send_pdu(handle, L2CAP_CID_SIGNALING, b, len + 4u);
}

static void send_conf_req(bt_l2cap_chan_t *c)
{
    u8 d[8];
    bt_put16(d, c->rcid);
    bt_put16(d + 2, 0);                  /* flags */
    d[4] = 0x01;                         /* option: MTU */
    d[5] = 2;
    bt_put16(d + 6, OUR_MTU);
    c->ident = ident();
    sig_send(c->handle, SIG_CONF_REQ, c->ident, d, 8);
}

static void check_open(bt_l2cap_chan_t *c)
{
    if (c->state == L2CAP_ST_CONFIG && c->cfg_done == 3) {
        c->state = L2CAP_ST_OPEN;
        CZ_LOGD(BT_TAG, "l2cap psm %04x open lcid %04x rcid %04x mtu %u", c->psm, c->lcid, c->rcid, c->rmtu);
        bt_os_wake();
    }
}

static void on_signal(u16 handle, u8 code, u8 id, const u8 *d, u16 len)
{
    bt_l2cap_chan_t *c;
    u8 r[16];
    switch (code) {
    case SIG_CONN_REQ: {
        if (len < 4)
            break;
        u16 psm = bt_le16(d), scid = bt_le16(d + 2);
        u16 result = 0x0002;                 /* PSM not supported */
        c = NULL;
        for (size_t i = 0; i < CZ_ARRAY_SIZE(psms); i++) {
            if (psms[i].psm == psm && psms[i].accept) {
                c = chan_alloc(handle, psm);
                if (!c) {
                    result = 0x0004;         /* no resources */
                } else {
                    c->rcid = scid;
                    c->state = L2CAP_ST_CONFIG;
                    if (psms[i].accept(c)) {
                        result = 0;
                    } else {
                        c->used = false;
                        c = NULL;
                        result = 0x0003;     /* security block */
                    }
                }
                break;
            }
        }
        bt_put16(r, c ? c->lcid : 0);
        bt_put16(r + 2, scid);
        bt_put16(r + 4, result);
        bt_put16(r + 6, 0);
        sig_send(handle, SIG_CONN_RSP, id, r, 8);
        CZ_LOGD(BT_TAG, "l2cap incoming psm %04x -> result %u", psm, result);
        if (c)
            send_conf_req(c);
        break;
    }
    case SIG_CONN_RSP: {
        if (len < 8)
            break;
        u16 dcid = bt_le16(d), scid = bt_le16(d + 2), result = bt_le16(d + 4);
        c = chan_by_lcid(handle, scid);
        if (!c || c->state != L2CAP_ST_WAIT_CONN)
            break;
        if (result == 1)                     /* pending */
            break;
        if (result != 0) {
            c->result = result;
            chan_close(c);
            bt_os_wake();
            break;
        }
        c->rcid = dcid;
        c->state = L2CAP_ST_CONFIG;
        send_conf_req(c);
        break;
    }
    case SIG_CONF_REQ: {
        if (len < 4)
            break;
        u16 dcid = bt_le16(d);
        c = chan_by_lcid(handle, dcid);
        if (!c) {
            u8 rej[6];
            bt_put16(rej, 0x0002);           /* invalid CID */
            bt_put16(rej + 2, dcid);
            bt_put16(rej + 4, 0);
            sig_send(handle, SIG_CMD_REJECT, id, rej, 6);
            break;
        }
        /* options */
        u16 o = 4;
        while (o + 2 <= len) {
            u8 t = d[o] & 0x7F, l = d[o + 1];
            if (o + 2u + l > len)
                break;
            if (t == 0x01 && l == 2)
                c->rmtu = bt_le16(d + o + 2);
            o += 2u + l;
        }
        bt_put16(r, c->rcid);
        bt_put16(r + 2, 0);                  /* flags */
        bt_put16(r + 4, 0);                  /* success */
        sig_send(handle, SIG_CONF_RSP, id, r, 6);
        c->cfg_done |= 2;
        check_open(c);
        break;
    }
    case SIG_CONF_RSP: {
        if (len < 6)
            break;
        c = chan_by_lcid(handle, bt_le16(d));
        if (!c)
            break;
        if (bt_le16(d + 4) == 0) {
            c->cfg_done |= 1;
            check_open(c);
        } else {
            CZ_LOGW(BT_TAG, "l2cap config rejected (%u)", bt_le16(d + 4));
            c->result = bt_le16(d + 4);
            chan_close(c);
            bt_os_wake();
        }
        break;
    }
    case SIG_DISC_REQ: {
        if (len < 4)
            break;
        u16 dcid = bt_le16(d), scid = bt_le16(d + 2);
        bt_put16(r, dcid);
        bt_put16(r + 2, scid);
        sig_send(handle, SIG_DISC_RSP, id, r, 4);
        c = chan_by_lcid(handle, dcid);
        if (c) {
            chan_close(c);
            bt_os_wake();
        }
        break;
    }
    case SIG_DISC_RSP:
        if (len >= 4) {
            c = chan_by_lcid(handle, bt_le16(d + 2));
            if (c) {
                chan_close(c);
                bt_os_wake();
            }
        }
        break;
    case SIG_ECHO_REQ:
        sig_send(handle, SIG_ECHO_RSP, id, d, (u16)(len > 32 ? 32 : len));
        break;
    case SIG_INFO_REQ: {
        if (len < 2)
            break;
        u16 type = bt_le16(d);
        bt_put16(r, type);
        if (type == 0x0002) {                /* extended features: none */
            bt_put16(r + 2, 0);
            bt_put32(r + 4, 0);
            sig_send(handle, SIG_INFO_RSP, id, r, 8);
        } else if (type == 0x0003) {         /* fixed channels: signalling only */
            bt_put16(r + 2, 0);
            memset(r + 4, 0, 8);
            r[4] = 0x02;
            sig_send(handle, SIG_INFO_RSP, id, r, 12);
        } else {
            bt_put16(r + 2, 1);              /* not supported */
            sig_send(handle, SIG_INFO_RSP, id, r, 4);
        }
        break;
    }
    case SIG_CMD_REJECT:
    case SIG_ECHO_RSP:
    case SIG_INFO_RSP:
        for (int i = 0; i < MAX_CHANS; i++) {
            c = &chans[i];
            if (code == SIG_CMD_REJECT && c->used && c->handle == handle && c->ident == id &&
                c->state != L2CAP_ST_OPEN) {
                c->result = -1;
                chan_close(c);
                bt_os_wake();
            }
        }
        break;
    default: {
        u8 rej[2] = { 0, 0 };               /* command not understood */
        sig_send(handle, SIG_CMD_REJECT, id, rej, 2);
        break;
    }
    }
}

/* LE signalling: the device asks for other connection parameters (a mouse for
 * a short interval, a keyboard for latency, which saves its battery). */
static void on_le_signal(u16 handle, const u8 *p, size_t n)
{
    if (n < 4)
        return;
    u16 cl = bt_le16(p + 2);
    u8 b[6] = { SIG_CMD_REJECT, p[1], 2, 0, 0, 0 };
    if (p[0] == SIG_CMD_REJECT)
        return;
    if (p[0] == 0x12 && cl >= 8 && n >= 12) {
        u16 lo = bt_le16(p + 4), hi = bt_le16(p + 6), lat = bt_le16(p + 8), to = bt_le16(p + 10);
        bool ok = lo >= 6 && lo <= hi && hi <= 3200 && lat < 500 && to >= 10 && to <= 3200 &&
                  (u32)to * 4 > (1u + lat) * hi;
        b[0] = 0x13;
        b[4] = ok ? 0 : 1;
        send_pdu(handle, L2CAP_CID_LE_SIG, b, 6);
        if (ok) {
            u8 c[14] = { 0 };
            bt_put16(c, handle);
            memcpy(c + 2, p + 4, 8);
            bt_hci_cmd_async(HCI_LE_CONN_UPDATE, c, 14);
        }
        return;
    }
    send_pdu(handle, L2CAP_CID_LE_SIG, b, 6);
}

static void on_pdu(u16 handle, const u8 *p, size_t len)
{
    if (len < 4)
        return;
    u16 plen = bt_le16(p), cid = bt_le16(p + 2);
    if ((size_t)plen + 4 > len)
        return;
    p += 4;
    if (cid == L2CAP_CID_SIGNALING) {
        size_t o = 0;
        while (o + 4 <= plen) {
            u16 cl = bt_le16(p + o + 2);
            if (o + 4 + cl > plen)
                break;
            on_signal(handle, p[o], p[o + 1], p + o + 4, cl);
            o += 4u + cl;
        }
        return;
    }
    if (cid < 0x0040) {
        if (cid == L2CAP_CID_ATT)
            bt_att_rx(handle, p, plen);
        else if (cid == L2CAP_CID_SMP)
            bt_smp_rx(handle, p, plen);
        else if (cid == L2CAP_CID_LE_SIG)
            on_le_signal(handle, p, plen);
        return;
    }
    bt_l2cap_chan_t *c = chan_by_lcid(handle, cid);
    if (c && c->state == L2CAP_ST_OPEN && c->recv)
        c->recv(c, p, plen);
}

void bt_l2cap_acl_rx(u16 handle, u8 pb, const u8 *data, size_t len)
{
    int li = -1, freei = -1;
    for (int i = 0; i < MAX_LINKS; i++) {
        if (links[i].used && links[i].handle == handle)
            li = i;
        else if (!links[i].used && freei < 0)
            freei = i;
    }
    if (pb != 0x01) {                        /* start of a PDU */
        if (len >= 4 && (size_t)bt_le16(data) + 4 == len) {
            on_pdu(handle, data, len);       /* unfragmented fast path */
            if (li >= 0)
                links[li].used = false;
            return;
        }
        if (li < 0)
            li = freei;
        if (li < 0 || len < 4)
            return;
        links[li].used = true;
        links[li].handle = handle;
        links[li].need = (u16)(bt_le16(data) + 4);
        links[li].len = 0;
        if (links[li].need > RX_MAX) {
            links[li].used = false;
            return;
        }
    } else if (li < 0) {
        return;
    }
    if (links[li].len + len > links[li].need) {
        links[li].used = false;
        return;
    }
    memcpy(links[li].buf + links[li].len, data, len);
    links[li].len = (u16)(links[li].len + len);
    if (links[li].len == links[li].need) {
        links[li].used = false;
        on_pdu(handle, links[li].buf, links[li].len);
    }
}

void bt_l2cap_conn_closed(u16 handle)
{
    for (int i = 0; i < MAX_LINKS; i++)
        if (links[i].used && links[i].handle == handle)
            links[i].used = false;
    for (int i = 0; i < MAX_CHANS; i++)
        if (chans[i].used && chans[i].handle == handle)
            chan_close(&chans[i]);
}

int bt_l2cap_connect(u16 handle, u16 psm, bt_l2cap_chan_t **out, int timeout_ms)
{
    return bt_l2cap_open(handle, psm, NULL, NULL, out, timeout_ms);
}

int bt_l2cap_open(u16 handle, u16 psm, void (*recv)(bt_l2cap_chan_t *, const u8 *, size_t),
                  void (*closed)(bt_l2cap_chan_t *), bt_l2cap_chan_t **out, int timeout_ms)
{
    return bt_l2cap_open_priv(handle, psm, recv, closed, NULL, out, timeout_ms);
}

int bt_l2cap_open_priv(u16 handle, u16 psm, void (*recv)(bt_l2cap_chan_t *, const u8 *, size_t),
                       void (*closed)(bt_l2cap_chan_t *), void *priv, bt_l2cap_chan_t **out, int timeout_ms)
{
    bt_l2cap_chan_t *c = chan_alloc(handle, psm);
    if (!c)
        return -CZ_ENOMEM;
    if (priv)
        *out = c;
    c->priv = priv;
    c->recv = recv;
    c->closed = closed;
    c->state = L2CAP_ST_WAIT_CONN;
    c->ident = ident();
    u8 d[4];
    bt_put16(d, psm);
    bt_put16(d + 2, c->lcid);
    int r = sig_send(handle, SIG_CONN_REQ, c->ident, d, 4);
    if (r < 0) {
        chan_close(c);
        return r;
    }
    r = BT_WAIT(!c->used || c->state == L2CAP_ST_OPEN, timeout_ms);
    if (!c->used)
        return c->result == 0x0002 ? -CZ_ECONNREFUSED : -CZ_EIO;
    if (r < 0) {
        chan_close(c);
        return r;
    }
    *out = c;
    return 0;
}

int bt_l2cap_send(bt_l2cap_chan_t *c, const u8 *data, size_t len)
{
    if (!c || !c->used || c->state != L2CAP_ST_OPEN)
        return -CZ_ENOTCONN;
    if (len > c->rmtu)
        return -CZ_EINVAL;
    return send_pdu(c->handle, c->rcid, data, len);
}

int bt_l2cap_disconnect(bt_l2cap_chan_t *c, int timeout_ms)
{
    if (!c || !c->used)
        return 0;
    u8 d[4];
    bt_put16(d, c->rcid);
    bt_put16(d + 2, c->lcid);
    c->state = L2CAP_ST_WAIT_DISCONN;
    sig_send(c->handle, SIG_DISC_REQ, ident(), d, 4);
    int r = BT_WAIT(!c->used, timeout_ms);
    if (c->used) {
        c->state = L2CAP_ST_OPEN;   /* let chan_close run the callbacks */
        chan_close(c);
    }
    return r;
}
