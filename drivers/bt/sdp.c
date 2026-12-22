/* SDP: a client for one attribute (bt_sdp_query) and a minimal server that
 * tells headphones that we are an A2DP source and an AVRCP target / controller
 * (their buttons and absolute volume depend on it).  The server answers the
 * three requests of the protocol from constant records; one PDU in, one PDU
 * out, no state (the continuation state is the byte offset).                */
#include <stdlib.h>
#include <string.h>
#include "bt_internal.h"

enum { SDP_ERROR = 0x01, SDP_SEARCH_REQ = 0x02, SDP_SEARCH_RSP = 0x03, SDP_ATTR_REQ = 0x04, SDP_ATTR_RSP = 0x05,
       SDP_SEARCH_ATTR_REQ = 0x06, SDP_SEARCH_ATTR_RSP = 0x07 };

typedef struct { u16 id; u8 len; u8 v[23]; } sdp_attr_t;      /* v: one data element */
typedef struct { u32 handle; u16 uuids[8]; const sdp_attr_t *attrs; int nattrs; } sdp_rec_t;

#define A_HANDLE(n)    { 0x0000, 5, { 0x0A, 0x00, 0x01, 0x00, (n) } }
#define A_CLASS1(u)    { 0x0001, 5, { 0x35, 3, 0x19, 0x11, (u) } }
#define A_CLASS2(u, w) { 0x0001, 8, { 0x35, 6, 0x19, 0x11, (u), 0x19, 0x11, (w) } }
/* L2CAP with this PSM, then the protocol on top (UUID = PSM here) and its version */
#define A_PROTO(psm, ver) { 0x0004, 18, { 0x35, 16, 0x35, 6, 0x19, 0x01, 0x00, 0x09, 0x00, (psm), \
                                          0x35, 6, 0x19, 0x00, (psm), 0x09, (ver) >> 8, (ver) & 0xFF } }
#define A_BROWSE       { 0x0005, 5, { 0x35, 3, 0x19, 0x10, 0x02 } }
#define A_PROFILE(u, ver) { 0x0009, 10, { 0x35, 8, 0x35, 6, 0x19, 0x11, (u), 0x09, (ver) >> 8, (ver) & 0xFF } }
#define A_FEATURES(f)  { 0x0311, 3, { 0x09, 0x00, (f) } }

static const sdp_attr_t a2dp_src[] = { A_HANDLE(1), A_CLASS1(0x0A), A_PROTO(0x19, 0x0103), A_BROWSE,
                                       A_PROFILE(0x0D, 0x0103), A_FEATURES(0x01) };
static const sdp_attr_t avrcp_tg[] = { A_HANDLE(2), A_CLASS1(0x0C), A_PROTO(0x17, 0x0104), A_BROWSE,
                                       A_PROFILE(0x0E, 0x0104), A_FEATURES(0x01) };       /* category 1: player */
static const sdp_attr_t avrcp_ct[] = { A_HANDLE(3), A_CLASS2(0x0E, 0x0F), A_PROTO(0x17, 0x0104), A_BROWSE,
                                       A_PROFILE(0x0E, 0x0104), A_FEATURES(0x02) };       /* category 2: volume */
/* hands-free audio gateway: headphones look for it before they talk to hfp.c */
static const sdp_attr_t hfp_ag[] = {
    A_HANDLE(4), { 0x0001, 8, { 0x35, 6, 0x19, 0x11, 0x1F, 0x19, 0x12, 0x03 } },
    { 0x0004, 14, { 0x35, 12, 0x35, 3, 0x19, 0x01, 0x00, 0x35, 5, 0x19, 0x00, 0x03, 0x08, BT_HFP_AG_CHANNEL } },
    A_BROWSE, A_PROFILE(0x1E, 0x0106), { 0x0301, 2, { 0x08, 0x00 } }, A_FEATURES(0x00) };
static const sdp_rec_t recs[] = {
    { 0x00010001, { 0x110A, 0x0100, 0x0019, 0x1002, 0x110D }, a2dp_src, CZ_ARRAY_SIZE(a2dp_src) },
    { 0x00010002, { 0x110C, 0x0100, 0x0017, 0x1002, 0x110E }, avrcp_tg, CZ_ARRAY_SIZE(avrcp_tg) },
    { 0x00010003, { 0x110E, 0x110F, 0x0100, 0x0017, 0x1002 }, avrcp_ct, CZ_ARRAY_SIZE(avrcp_ct) },
    { 0x00010004, { 0x111F, 0x1203, 0x0100, 0x0003, 0x1002, 0x111E }, hfp_ag, CZ_ARRAY_SIZE(hfp_ag) },
};

static u16 be16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }
static u32 be32(const u8 *p) { return (u32)be16(p) << 16 | be16(p + 2); }
static void put_be16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }

/* Header of the sequence at p (n bytes): its content and the bytes used, 0 on error. */
static size_t seq_open(const u8 *p, size_t n, const u8 **body, size_t *blen)
{
    if (n >= 2 && p[0] == 0x35 && 2u + p[1] <= n) {
        *body = p + 2;
        *blen = p[1];
        return 2u + p[1];
    }
    if (n >= 3 && p[0] == 0x36 && 3u + be16(p + 1) <= n) {
        *body = p + 3;
        *blen = be16(p + 1);
        return 3u + be16(p + 1);
    }
    return 0;
}

/* Every UUID of the pattern must be in the record. */
static bool rec_match(const sdp_rec_t *r, const u8 *p, size_t n)
{
    size_t o = 0;
    bool any = false;
    while (o < n) {
        size_t l = p[o] == 0x19 ? 2 : p[o] == 0x1A ? 4 : p[o] == 0x1C ? 16 : 0;
        if (!l || o + 1 + l > n)
            return false;
        static const u8 base[12] = { 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB };
        const u8 *v = p + o + 1;
        u32 u = l == 2 ? be16(v) : be32(v);
        bool hit = false;
        if (u <= 0xFFFF && u && (l != 16 || !memcmp(v + 4, base, 12)))
            for (size_t i = 0; i < CZ_ARRAY_SIZE(r->uuids); i++)
                hit |= r->uuids[i] == u;
        if (!hit)
            return false;
        any = true;
        o += 1 + l;
    }
    return any;
}

static bool attr_wanted(u16 id, const u8 *p, size_t n)
{
    size_t o = 0;
    while (o < n) {
        if (p[o] == 0x09 && o + 3 <= n) {
            if (be16(p + o + 1) == id)
                return true;
            o += 3;
        } else if (p[o] == 0x0A && o + 5 <= n) {
            if (id >= be16(p + o + 1) && id <= be16(p + o + 3))
                return true;
            o += 5;
        } else {
            return false;
        }
    }
    return false;
}

/* Attribute list of one record as a sequence (always < 256 bytes). */
static size_t put_attrs(u8 *out, const sdp_rec_t *r, const u8 *ids, size_t nids)
{
    size_t o = 2;
    for (int i = 0; i < r->nattrs; i++) {
        const sdp_attr_t *a = &r->attrs[i];
        if (!attr_wanted(a->id, ids, nids))
            continue;
        out[o] = 0x09;
        put_be16(out + o + 1, a->id);
        memcpy(out + o + 3, a->v, a->len);
        o += 3u + a->len;
    }
    out[0] = 0x35;
    out[1] = (u8)(o - 2);
    return o;
}

static size_t error_rsp(u8 *out, const u8 *req, u16 code)
{
    out[0] = SDP_ERROR;
    out[1] = req[1];
    out[2] = req[2];
    put_be16(out + 3, 2);
    put_be16(out + 5, code);
    return 7;
}

size_t bt_sdp_handle(const u8 *q, size_t n, u8 *out, size_t max)
{
    if (n < 5 || max < 32)
        return 0;
    size_t plen = be16(q + 3), o = 5;
    if (plen + 5 > n)
        return error_rsp(out, q, 0x0004);           /* invalid PDU size */
    n = plen + 5;
    const u8 *pat = NULL, *ids = NULL;
    size_t npat = 0, nids = 0, used;
    const sdp_rec_t *one = NULL;
    u8 op = q[0];

    if (op == SDP_ATTR_REQ) {
        if (n < o + 4)
            return error_rsp(out, q, 0x0003);
        for (size_t i = 0; i < CZ_ARRAY_SIZE(recs); i++)
            if (recs[i].handle == be32(q + o))
                one = &recs[i];
        if (!one)
            return error_rsp(out, q, 0x0002);       /* invalid record handle */
        o += 4;
    } else if (op == SDP_SEARCH_REQ || op == SDP_SEARCH_ATTR_REQ) {
        if (!(used = seq_open(q + o, n - o, &pat, &npat)))
            return error_rsp(out, q, 0x0003);
        o += used;
    } else {
        return error_rsp(out, q, 0x0003);           /* invalid syntax */
    }
    if (n < o + 2)
        return error_rsp(out, q, 0x0003);
    size_t limit = be16(q + o);
    o += 2;
    out[1] = q[1];
    out[2] = q[2];

    if (op == SDP_SEARCH_REQ) {
        u16 cnt = 0;
        for (size_t i = 0; i < CZ_ARRAY_SIZE(recs); i++)
            if (cnt < limit && rec_match(&recs[i], pat, npat)) {
                put_be16(out + 9 + 4 * cnt, (u16)(recs[i].handle >> 16));
                put_be16(out + 11 + 4 * cnt, (u16)recs[i].handle);
                cnt++;
            }
        out[0] = SDP_SEARCH_RSP;
        put_be16(out + 3, (u16)(5 + 4 * cnt));
        put_be16(out + 5, cnt);
        put_be16(out + 7, cnt);
        out[9 + 4 * cnt] = 0;
        return 10u + 4u * cnt;
    }

    if (!(used = seq_open(q + o, n - o, &ids, &nids)))
        return error_rsp(out, q, 0x0003);
    o += used;
    size_t from = 0;
    if (o < n && q[o]) {
        if (q[o] != 2 || o + 3 > n)
            return error_rsp(out, q, 0x0005);       /* invalid continuation state */
        from = be16(q + o + 1);
    }
    u8 all[3 * 100 + 8];
    size_t len = 0;
    if (one) {
        len = put_attrs(all, one, ids, nids);
    } else {
        len = 3;
        for (size_t i = 0; i < CZ_ARRAY_SIZE(recs); i++)
            if (rec_match(&recs[i], pat, npat))
                len += put_attrs(all + len, &recs[i], ids, nids);
        all[0] = 0x36;
        put_be16(all + 1, (u16)(len - 3));
    }
    if (from >= len)
        return error_rsp(out, q, 0x0005);
    size_t part = CZ_MIN(len - from, CZ_MIN(CZ_MAX(limit, (size_t)7), max - 10));
    bool more = from + part < len;
    out[0] = op == SDP_ATTR_REQ ? SDP_ATTR_RSP : SDP_SEARCH_ATTR_RSP;
    put_be16(out + 3, (u16)(2 + part + (more ? 3 : 1)));
    put_be16(out + 5, (u16)part);
    memcpy(out + 7, all + from, part);
    out[7 + part] = more ? 2 : 0;
    if (more)
        put_be16(out + 8 + part, (u16)(from + part));
    return 7 + part + (more ? 3 : 1);
}

static void sdp_recv(bt_l2cap_chan_t *c, const u8 *p, size_t n)
{
    u8 rsp[400];
    size_t r = bt_sdp_handle(p, n, rsp, CZ_MIN(sizeof(rsp), (size_t)c->rmtu));
    if (r)
        bt_l2cap_send(c, rsp, r);
}

static bool sdp_accept(bt_l2cap_chan_t *c)
{
    c->recv = sdp_recv;
    return true;
}

/* ---- client ---- */
typedef struct { u8 *rsp; volatile int len; } sdp_client_t;

static void client_recv(bt_l2cap_chan_t *c, const u8 *p, size_t n)
{
    sdp_client_t *q = c->priv;
    if (!q || q->len || !n)
        return;
    q->len = (int)CZ_MIN(n, (size_t)1021);
    memcpy(q->rsp, p, (size_t)q->len);
    bt_os_wake();
}

static void client_closed(bt_l2cap_chan_t *c) { c->priv = NULL; }

int bt_sdp_query(u16 handle, u16 uuid, u16 attr, u8 *out, size_t max)
{
    sdp_client_t q = { malloc(1021), 0 };
    bt_l2cap_chan_t *c = NULL;
    u8 cont[17] = { 0 };                       /* continuation state: length, bytes */
    size_t got = 0;
    if (!q.rsp)
        return -CZ_ENOMEM;
    int r = bt_l2cap_open_priv(handle, L2CAP_PSM_SDP, client_recv, client_closed, &q, &c, 5000);
    for (u16 tid = 1; r == 0; tid++) {
        u8 p[5 + 5 + 2 + 5 + 17] = { SDP_SEARCH_ATTR_REQ, (u8)(tid >> 8), (u8)tid, 0, (u8)(12 + 1 + cont[0]),
                                     0x35, 3, 0x19, (u8)(uuid >> 8), (u8)uuid, 0x03, 0xF0,
                                     0x35, 3, 0x09, (u8)(attr >> 8), (u8)attr };
        memcpy(p + 17, cont, 1u + cont[0]);
        q.len = 0;
        r = bt_l2cap_send(c, p, 18u + cont[0]);
        if (r < 0)
            break;
        r = BT_WAIT(q.len > 0 || !c->used || c->priv != &q, 5000);
        if (r == 0 && q.len <= 0)
            r = -CZ_ENOTCONN;
        if (r < 0)
            break;
        size_t n = (size_t)q.len, part = n >= 8 ? be16(q.rsp + 5) : 0;
        if (n < 8 || q.rsp[0] != SDP_SEARCH_ATTR_RSP || 7 + part + 1 > n) {
            r = -CZ_EIO;
            break;
        }
        if (got + part > max) {
            r = -CZ_ENOSPC;
            break;
        }
        memcpy(out + got, q.rsp + 7, part);
        got += part;
        u8 cl = q.rsp[7 + part];
        if (!cl)
            break;
        if (cl > 16 || 8 + part + cl > n || !part) {
            r = -CZ_EIO;
            break;
        }
        memcpy(cont, q.rsp + 7 + part, 1u + cl);
    }
    if (c && c->used && c->priv == &q)
        bt_l2cap_disconnect(c, 1000);
    free(q.rsp);
    return r < 0 ? r : (int)got;
}

void bt_sdp_init(void) { bt_l2cap_register_psm(L2CAP_PSM_SDP, sdp_accept); }
