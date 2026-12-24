/* LE: ATT client and HID over GATT (keyboards and mice, HOGP).
 *
 * One request at a time, from the pairing / connecting thread; the RX thread
 * delivers the answers and the notifications.  bt_hogp_start() finds the HID
 * service, its report map and reports, turns the input reports' notifications
 * on and attaches the device (hid.c).  The handles are remembered while the
 * system runs: after a reconnect the keyboard works as soon as the link is
 * encrypted.  A device's first HID service is used. */
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include "bt_internal.h"

enum { ATT_ERROR = 0x01, ATT_MTU_REQ = 0x02, ATT_MTU_RSP = 0x03, ATT_FIND_INFO = 0x04, ATT_FIND_BY_TYPE = 0x06,
       ATT_READ_BY_TYPE = 0x08, ATT_READ = 0x0A, ATT_READ_BLOB = 0x0C, ATT_WRITE = 0x12, ATT_WRITE_CMD = 0x52,
       ATT_NOTIFY = 0x1B, ATT_INDICATE = 0x1D, ATT_CONFIRM = 0x1E };
#define OUR_MTU   247
#define MAP_MAX   1024
#define MAX_REP   12

static struct {
    bool busy;
    u16  handle;
    volatile bool done;
    int  len;                                  /* or -CZ_E* */
    u8   buf[OUR_MTU];
} rq;

typedef struct { u16 value, cccd; u8 id, type; } report_t;
static struct hogp {
    bt_hid_t *hid;
    u16 handle;                                /* the link, 0xFFFF: not connected */
    report_t rep[MAX_REP];
    int nrep;
} hg[2];

static int att_send(u16 h, const u8 *p, size_t n)
{
    u8 b[4 + OUR_MTU];
    if (n > OUR_MTU)
        return -CZ_EINVAL;
    bt_put16(b, (u16)n);
    bt_put16(b + 2, L2CAP_CID_ATT);
    memcpy(b + 4, p, n);
    return bt_acl_send(h, b, n + 4, 2000);
}

void bt_att_rx(u16 h, const u8 *p, size_t n)
{
    if (n < 1)
        return;
    u8 op = p[0];
    if ((op == ATT_NOTIFY || op == ATT_INDICATE) && n >= 3) {
        u16 v = bt_le16(p + 1);
        for (size_t i = 0; i < CZ_ARRAY_SIZE(hg); i++) {
            if (hg[i].handle != h || !hg[i].hid || !bt_conn_encrypted(h))
                continue;
            for (int k = 0; k < hg[i].nrep; k++) {
                if (hg[i].rep[k].value != v || hg[i].rep[k].type != 1)
                    continue;
                u8 b[1 + OUR_MTU];
                size_t l = CZ_MIN(n - 3, (size_t)OUR_MTU);
                b[0] = hg[i].rep[k].id;
                memcpy(b + 1, p + 3, l);
                if (bt_hid_uses_ids(hg[i].hid))
                    bt_hid_input(hg[i].hid, b, (int)l + 1);
                else
                    bt_hid_input(hg[i].hid, b + 1, (int)l);
            }
        }
        if (op == ATT_INDICATE) {
            const u8 c = ATT_CONFIRM;
            att_send(h, &c, 1);
        }
        return;
    }
    if (op == ATT_ERROR || (op & 1)) {         /* an answer */
        if (!rq.busy || rq.done || rq.handle != h)
            return;
        if (op == ATT_ERROR) {
            rq.len = n >= 5 && p[4] == 0x0A ? -CZ_ENOENT : -CZ_EIO;
        } else {
            rq.len = (int)CZ_MIN(n, sizeof(rq.buf));
            memcpy(rq.buf, p, (size_t)rq.len);
        }
        rq.done = true;
        bt_os_wake();
        return;
    }
    if (op & 0x40)
        return;                                /* a command */
    /* the device asks us: we have no attributes */
    if (op == ATT_MTU_REQ) {
        const u8 r[3] = { ATT_MTU_RSP, OUR_MTU, 0 };
        att_send(h, r, 3);
    } else {
        u8 r[5] = { ATT_ERROR, op, 0, 0, 0x0A };
        if (n >= 3)
            memcpy(r + 2, p + 1, 2);
        att_send(h, r, 5);
    }
}

/* The answer is in rq.buf; returns its length, -CZ_ENOENT (attribute not found) or an error. */
static int att(u16 h, const u8 *p, size_t n)
{
    if (BT_WAIT(!rq.busy, 10000) < 0)
        return -CZ_EBUSY;
    rq.busy = true;
    rq.handle = h;
    rq.done = false;
    int r = att_send(h, p, n);
    if (r >= 0)
        r = BT_WAIT(rq.done || !bt_conn_alive(h), 10000);
    if (r >= 0)
        r = rq.done ? rq.len : -CZ_ENOTCONN;
    rq.busy = false;
    return r;
}

static int att_range(u16 h, u8 op, u16 from, u16 to, u16 type)
{
    u8 p[7] = { op };
    bt_put16(p + 1, from);
    bt_put16(p + 3, to);
    bt_put16(p + 5, type);
    return att(h, p, op == ATT_FIND_INFO ? 5 : 7);
}

/* The whole value (long reads included). */
static int att_read(u16 h, u16 attr, u8 *out, int max)
{
    int got = 0;
    for (;;) {
        u8 p[5] = { got ? ATT_READ_BLOB : ATT_READ };
        bt_put16(p + 1, attr);
        bt_put16(p + 3, (u16)got);
        int r = att(h, p, got ? 5 : 3);
        if (r < 1)
            return got && r != -CZ_ENOTCONN && r != -CZ_ETIMEDOUT ? got : r;
        int l = CZ_MIN(r - 1, max - got);
        memcpy(out + got, rq.buf + 1, (size_t)l);
        got += l;
        if (r - 1 < 22 || got >= max)          /* shorter than the smallest MTU's answer: the end */
            return got;
    }
}

static int att_write(u16 h, u16 attr, const u8 *v, size_t n, bool answer)
{
    u8 p[3 + 32] = { answer ? ATT_WRITE : ATT_WRITE_CMD };
    if (n > 32)
        return -CZ_EINVAL;
    bt_put16(p + 1, attr);
    memcpy(p + 3, v, n);
    int r = answer ? att(h, p, n + 3) : att_send(h, p, n + 3);
    return r < 0 ? r : 0;
}

static void led_out(bt_hid_t *hid, u8 id, const u8 *rep, size_t n)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(hg); i++)
        for (int k = 0; hg[i].hid == hid && hg[i].handle != 0xFFFF && k < hg[i].nrep; k++)
            if (hg[i].rep[k].type == 2 && hg[i].rep[k].id == id) {
                att_write(hg[i].handle, hg[i].rep[k].value, rep, n, false);
                return;
            }
}

static int discover(struct hogp *g, u16 h)
{
    /* the HID service */
    u8 p[9] = { ATT_FIND_BY_TYPE, 1, 0, 0xFF, 0xFF, 0x00, 0x28, 0x12, 0x18 };
    int r = att(h, p, 9);
    if (r < 5)
        return r < 0 ? r : -CZ_EIO;
    u16 first = bt_le16(rq.buf + 1), last = bt_le16(rq.buf + 3);
    /* its characteristics: the report map and the reports, whose descriptors
     * lie between their value and the next characteristic */
    u16 map = 0, from = first;
    struct { u16 value, end; } rc[MAX_REP];
    int nrc = 0;
    bool open = false;
    while (from && from <= last) {
        r = att_range(h, ATT_READ_BY_TYPE, from, last, 0x2803);
        if (r == -CZ_ENOENT)
            break;
        if (r < 0)
            return r;
        int step = r > 1 ? rq.buf[1] : 0;
        if (step < 7 || r < 2 + step)
            return -CZ_EIO;
        for (int o = 2; o + step <= r; o += step) {
            u16 decl = bt_le16(rq.buf + o), value = bt_le16(rq.buf + o + 3);
            u16 uuid = step == 7 ? bt_le16(rq.buf + o + 5) : 0;
            if (decl < from || value <= decl || value == 0xFFFF)     /* always onwards */
                return -CZ_EIO;
            if (open)
                rc[nrc - 1].end = (u16)(decl - 1);
            open = false;
            if (uuid == 0x2A4B)
                map = value;
            if (uuid == 0x2A4D && nrc < MAX_REP) {
                rc[nrc].value = value;
                rc[nrc++].end = last;
                open = true;
            }
            from = (u16)(value + 1);
        }
    }
    if (!map)
        return -CZ_ENOENT;
    g->nrep = 0;
    for (int i = 0; i < nrc; i++) {
        report_t *rep = &g->rep[g->nrep];
        memset(rep, 0, sizeof(*rep));
        rep->value = rc[i].value;
        u16 ref = 0, at = (u16)(rc[i].value + 1);
        while (at && at <= rc[i].end) {
            r = att_range(h, ATT_FIND_INFO, at, rc[i].end, 0);
            if (r == -CZ_ENOENT)
                break;
            if (r < 6)
                return r < 0 ? r : -CZ_EIO;
            int step = rq.buf[1] == 1 ? 4 : 18;
            u16 next = at;
            for (int o = 2; o + step <= r; o += step) {
                u16 a = bt_le16(rq.buf + o), u = step == 4 ? bt_le16(rq.buf + o + 2) : 0;
                if (u == 0x2902)
                    rep->cccd = a;
                if (u == 0x2908)
                    ref = a;
                next = (u16)(a + 1);
            }
            if (next <= at)
                return -CZ_EIO;
            at = next;
        }
        u8 v[2];
        if (ref && att_read(h, ref, v, 2) == 2) {
            rep->id = v[0];
            rep->type = v[1];
            g->nrep++;
        }
    }
    u8 *d = malloc(MAP_MAX);
    if (!d)
        return -CZ_ENOMEM;
    r = att_read(h, map, d, MAP_MAX);
    if (r > 0)
        r = bt_hid_describe(g->hid, d, r);
    free(d);
    return r;
}

int bt_hogp_start(const u8 addr[6], u16 h)
{
    bt_hid_t *hid = bt_hid_slot(addr);
    struct hogp *g = NULL;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(hg); i++)
        if (hg[i].hid == hid)
            g = &hg[i];
    for (size_t i = 0; i < CZ_ARRAY_SIZE(hg) && !g; i++)
        if (!hg[i].hid || hg[i].handle == 0xFFFF || !bt_conn_alive(hg[i].handle)) {
            g = &hg[i];
            memset(g, 0, sizeof(*g));
        }
    if (!hid || !g)
        return -CZ_ENOMEM;
    g->hid = hid;
    g->handle = h;
    int r = 0;
    const u8 mtu[3] = { ATT_MTU_REQ, OUR_MTU, 0 };
    if (!bt_hid_known(hid) || !g->nrep) {
        att(h, mtu, 3);                        /* refused: 23 bytes, fine too */
        r = discover(g, h);
    }
    if (r >= 0) {
        bt_hid_allow(addr, true);
        bt_hid_attach(hid, led_out);
        /* a bonded device remembers this; written again it does no harm */
        const u8 on[2] = { 1, 0 };
        for (int i = 0; i < g->nrep && r >= 0; i++)
            if (g->rep[i].type == 1 && g->rep[i].cccd && att_write(h, g->rep[i].cccd, on, 2, true) == -CZ_ENOTCONN)
                r = -CZ_ENOTCONN;
    }
    if (r < 0) {
        g->nrep = 0;
        CZ_LOGW(BT_TAG, "LE device: no usable keyboard or mouse service (%d)", r);
    }
    return r < 0 ? r : 0;
}

void bt_hogp_forget(bt_hid_t *hid)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(hg); i++)
        if (hg[i].hid == hid)
            hg[i].nrep = 0;
}

void bt_gatt_conn_closed(u16 h)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(hg); i++)
        if (hg[i].hid && hg[i].handle == h) {
            hg[i].handle = 0xFFFF;
            bt_hid_detach(hg[i].hid);
        }
}
