/* Bluetooth controller simulator (see bt_sim.h). Plain C99, no deps. */
#include "bt_sim.h"
#include "sim_ble.h"
#include "sim_hfp.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

/* ------------------------------------------------------------------------- */
#define OUT_SZ      (256 * 1024)
#define MAX_CONN    4
#define MAX_TIMERS  64
#define MAX_CH      8
#define ACL_MTU     1021
#define ACL_PKTS    8
#define LE_MTU      251
#define LE_PKTS     8

#define OP(ogf, ocf) ((uint16_t)(((ogf) << 10) | (ocf)))

static void (*logger)(const char *line);

static void logf_(const char *fmt, ...)
{
    if (!logger)
        return;
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    logger(b);
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put24(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
/* display order <-> wire order */
static void put_addr(uint8_t *p, const uint8_t a[6]) { for (int i = 0; i < 6; i++) p[i] = a[5 - i]; }
static void get_addr(uint8_t a[6], const uint8_t *p) { for (int i = 0; i < 6; i++) a[i] = p[5 - i]; }

/* ---- remote devices ------------------------------------------------------ */
enum { IO_DISPLAY_ONLY = 0, IO_DISPLAY_YESNO = 1, IO_KEYBOARD_ONLY = 2, IO_NO_IO = 3 };
typedef struct {
    const char *name;
    uint8_t  addr[6];
    uint32_t cod;
    int8_t   rssi;
    int      bredr, eir, le;  /* le: 2 = random address */
    uint8_t  io;
    uint16_t appearance;
    int      a2dp_sink;
    /* dynamic */
    uint8_t  key[16];
    int      has_key;
    int      hid;             /* keyboard + mouse */
    int      leds;            /* lock lights + 1, 0: never set */
} sim_dev_t;

static sim_dev_t devs[] = {
    { "CZ Headphones", { 0x0C, 0xA6, 0x94, 0x11, 0x22, 0x33 }, 0x240404, -48, 1, 1, 0, IO_NO_IO, 0x0941, 1, {0}, 0, 0, 0 },
    { "BT Keyboard",   { 0x04, 0x52, 0xC7, 0xAA, 0xBB, 0xCC }, 0x002540, -62, 1, 0, 0, IO_KEYBOARD_ONLY, 0x03C1, 0, {0}, 0, 1, 0 },
    { "Pixel Phone",   { 0x3C, 0x28, 0x6D, 0x44, 0x55, 0x66 }, 0x5A020C, -70, 1, 1, 1, IO_DISPLAY_YESNO, 0x0040, 0, {0}, 0, 0, 0 },
    { "LE Keyboard",   { 0xF4, 0x3E, 0x9D, 0x77, 0x88, 0x99 }, 0, -55, 0, 0, 2, IO_NO_IO, 0x03C1, 0, {0}, 0, 1, 0 },
};
#define NDEV ((int)(sizeof(devs) / sizeof(devs[0])))
#define LE_KBD 3

/* Report 1: a boot-like keyboard with its lights, report 2: a mouse with a wheel. */
static const uint8_t hid_desc[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01, 0x05, 0x08,
    0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00,
    0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xC0,
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03, 0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x01, 0x05, 0x01,
    0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06, 0xC0, 0xC0,
};
static sim_ble_t ble;
static int hfp_out;                    /* the headphones opened the RFCOMM channel */
static sim_hfp_t hfp;
static uint16_t sco_handle;       /* 0: no synchronous link */
static uint32_t sco_phase, sco_tx;

/* ---- controller state ----------------------------------------------------- */
typedef struct {
    int      used;
    uint16_t scid, dcid;      /* scid: ours (sim side), dcid: host's */
    uint16_t psm;
    int      cfg;             /* bit0 our conf accepted, bit1 host conf accepted */
    int      media;           /* AVDTP media transport channel */
} sim_ch_t;

typedef struct {
    int      used;
    uint16_t handle;
    int      dev;
    int      le;
    int      up;
    int      auth, enc;
    int      pairing;          /* 1 while SSP in progress */
    int      host_initiated;   /* host sent Authentication Requested */
    uint8_t  host_io;
    uint32_t value;
    int      nocp;             /* ACL packets to acknowledge */
    sim_ch_t ch[MAX_CH];
    uint16_t next_cid;
    uint8_t  sig_ident;
    /* AVDTP sink */
    int      avdtp_state;      /* 0 idle 1 configured 2 open 3 streaming */
    uint8_t  sbc_cfg[4];
    int      aac;                       /* the AAC endpoint is configured */
    int      hp_int;           /* the headphones set the stream up: step 1.. */
    int      vol_label;        /* label of the volume registration, -1 none */
    int      status;           /* playback status the host told */
    int      hid_int;          /* the keyboard connected to us: it opens the channels */
} sim_conn_t;
static int hp_vol = 100;       /* 0..127, kept across connections */

enum { T_INQ_RESULT = 1, T_INQ_DONE, T_CONN_DONE, T_NAME_DONE, T_DISC_DONE, T_PASSKEY_TYPED,
       T_ENC_DONE, T_LE_CONN_DONE, T_REMOTE_AUTH, T_LE_ADV, T_ACCEPT_DONE, T_PAGE_FAIL, T_SCO_UP, T_SCO };
typedef struct { int used; uint64_t due; int kind; int dev; uint16_t handle; int arg; } sim_timer_t;

static struct {
    uint8_t  addr[6];
    char     name[249];
    uint32_t cod;
    uint8_t  scan_enable, ssp, inq_mode, le_host;
    uint8_t  evmask[8], le_evmask[8];
    int      inquiry;
    uint64_t inq_end;
    int      le_scan, le_active, le_adv;
    int      le_connecting;    /* device index + 1 */
    uint16_t next_handle;
    uint8_t  eir[240];
    uint8_t  page_fail_addr[6];
    uint8_t  accept[4][6];    /* LE accept list */
    int      naccept;
} c;

static sim_conn_t conns[MAX_CONN];
static sim_timer_t timers[MAX_TIMERS];
static uint64_t now;
static uint32_t rng = 0x12345678u;
static bt_sim_stats_t stats;

/* output fifo */
static uint8_t outb[OUT_SZ];
static size_t out_r, out_w;          /* free running */

/* input reassembly */
static uint8_t inb[2048];
static size_t in_len;

/* decoded audio (filled by the SBC decoder in sbc_dec.c if linked) */
#define PCM_RING (48000 * 2 * 2)
static int16_t pcm_ring[PCM_RING];
static size_t pcm_r, pcm_w;

int sim_sbc_decode(const uint8_t *frame, size_t len, int16_t *pcm, int *frames, int *rate, int *channels,
                   int *bitpool, size_t *consumed);

static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

/* ---- output helpers --------------------------------------------------------- */
static void out_put(const uint8_t *d, size_t n)
{
    if (OUT_SZ - (out_w - out_r) < n) {
        logf_("bt-sim: output overflow, dropping %u bytes", (unsigned)n);
        return;
    }
    for (size_t i = 0; i < n; i++)
        outb[(out_w + i) % OUT_SZ] = d[i];
    out_w += n;
}

static int ev_enabled(uint8_t code)
{
    if (code == 0x0E || code == 0x0F || code == 0x13)
        return 1;
    int bit = code - 1;
    if (bit < 0 || bit > 63)
        return 1;
    return (c.evmask[bit / 8] >> (bit % 8)) & 1;
}

static void evt(uint8_t code, const uint8_t *p, uint8_t len)
{
    if (!ev_enabled(code))
        return;
    uint8_t h[3] = { 0x04, code, len };
    out_put(h, 3);
    out_put(p, len);
    stats.events++;
}

static void le_evt(uint8_t sub, const uint8_t *p, uint8_t len)
{
    if (!((c.le_evmask[(sub - 1) / 8] >> ((sub - 1) % 8)) & 1))
        return;
    uint8_t b[256];
    b[0] = sub;
    memcpy(b + 1, p, len);
    evt(0x3E, b, (uint8_t)(len + 1));
}

static void cc(uint16_t op, const uint8_t *rp, uint8_t rlen)
{
    uint8_t b[256];
    b[0] = 1;
    put16(b + 1, op);
    if (rlen)
        memcpy(b + 3, rp, rlen);
    evt(0x0E, b, (uint8_t)(3 + rlen));
}

static void cc_st(uint16_t op, uint8_t st) { cc(op, &st, 1); }

static void cc_st_addr(uint16_t op, uint8_t st, const uint8_t *wire_addr)
{
    uint8_t b[7];
    b[0] = st;
    memcpy(b + 1, wire_addr, 6);
    cc(op, b, 7);
}

static void cs(uint16_t op, uint8_t st)
{
    uint8_t b[4] = { st, 1, (uint8_t)op, (uint8_t)(op >> 8) };
    evt(0x0F, b, 4);
}

static void acl_out(sim_conn_t *k, const uint8_t *l2, size_t len)
{
    /* L2CAP PDU to the host, fragmented to ACL_MTU */
    size_t off = 0;
    while (off < len) {
        size_t n = len - off > ACL_MTU ? ACL_MTU : len - off;
        uint8_t h[5];
        h[0] = 0x02;
        put16(h + 1, (uint16_t)(k->handle | ((off ? 0x1 : 0x2) << 12)));
        put16(h + 3, (uint16_t)n);
        out_put(h, 5);
        out_put(l2 + off, n);
        off += n;
        stats.acl_out++;
    }
}

/* ---- timers ------------------------------------------------------------------ */
static void timer_add(uint64_t delay, int kind, int dev, uint16_t handle, int arg)
{
    for (int i = 0; i < MAX_TIMERS; i++)
        if (!timers[i].used) {
            timers[i] = (sim_timer_t){ 1, now + delay, kind, dev, handle, arg };
            return;
        }
    logf_("bt-sim: timer table full");
}

static void timers_cancel(int kind)
{
    for (int i = 0; i < MAX_TIMERS; i++)
        if (timers[i].used && timers[i].kind == kind)
            timers[i].used = 0;
}

/* ---- lookup -------------------------------------------------------------------- */
static int dev_by_wire(const uint8_t *wire)
{
    uint8_t a[6];
    get_addr(a, wire);
    for (int i = 0; i < NDEV; i++)
        if (!memcmp(devs[i].addr, a, 6))
            return i;
    return -1;
}

static sim_conn_t *conn_by_handle(uint16_t h)
{
    for (int i = 0; i < MAX_CONN; i++)
        if (conns[i].used && conns[i].handle == h)
            return &conns[i];
    return NULL;
}

static sim_conn_t *conn_by_dev(int d)
{
    for (int i = 0; i < MAX_CONN; i++)
        if (conns[i].used && conns[i].dev == d)
            return &conns[i];
    return NULL;
}

static sim_conn_t *conn_new(int d, int le)
{
    for (int i = 0; i < MAX_CONN; i++)
        if (!conns[i].used) {
            memset(&conns[i], 0, sizeof(conns[i]));
            conns[i].used = 1;
            conns[i].dev = d;
            conns[i].le = le;
            conns[i].handle = c.next_handle++;
            conns[i].next_cid = 0x0040;
            conns[i].sig_ident = 0x80;
            conns[i].vol_label = -1;
            conns[i].status = -1;
            return &conns[i];
        }
    return NULL;
}

static void update_masks(void)
{
    stats.paired_mask = stats.connected_mask = 0;
    for (int i = 0; i < NDEV; i++)
        if (devs[i].has_key)
            stats.paired_mask |= 1u << i;
    for (int i = 0; i < MAX_CONN; i++)
        if (conns[i].used && conns[i].up)
            stats.connected_mask |= 1u << conns[i].dev;
}

/* ---- events for devices ---------------------------------------------------------- */
static void send_inquiry_result(int d)
{
    sim_dev_t *v = &devs[d];
    uint8_t b[255];
    memset(b, 0, sizeof(b));
    b[0] = 1;
    put_addr(b + 1, v->addr);
    b[7] = 0x01;                      /* page scan repetition mode R1 */
    if (c.inq_mode == 2 && v->eir) {
        b[8] = 0;
        put24(b + 9, v->cod);
        put16(b + 12, (uint16_t)(0x1000 + d * 0x111));
        b[14] = (uint8_t)(v->rssi + (int)(rnd() % 5) - 2);
        uint8_t *e = b + 15;
        size_t nl = strlen(v->name);
        e[0] = (uint8_t)(nl + 1);
        e[1] = 0x09;
        memcpy(e + 2, v->name, nl);
        e += 2 + nl;
        e[0] = 3; e[1] = 0x03;        /* 16-bit UUIDs */
        put16(e + 2, v->a2dp_sink ? 0x110B : 0x1200);
        evt(0x2F, b, 255);
    } else if (c.inq_mode >= 1) {
        b[8] = 0;
        put24(b + 9, v->cod);
        put16(b + 12, (uint16_t)(0x1000 + d * 0x111));
        b[14] = (uint8_t)(v->rssi + (int)(rnd() % 5) - 2);
        evt(0x22, b, 15);
    } else {
        b[8] = 0; b[9] = 0;
        put24(b + 10, v->cod);
        put16(b + 13, (uint16_t)(0x1000 + d * 0x111));
        evt(0x02, b, 15);
    }
}

static void send_le_adv(int d)
{
    sim_dev_t *v = &devs[d];
    uint8_t b[64], *ad;
    /* ADV_IND: flags, appearance, 16-bit service UUID */
    memset(b, 0, sizeof(b));
    b[0] = 1;                         /* num reports */
    b[1] = 0x00;                      /* ADV_IND */
    b[2] = v->le == 2;                /* public / random address */
    put_addr(b + 3, v->addr);
    ad = b + 10;
    uint8_t n = 0;
    ad[n++] = 2; ad[n++] = 0x01; ad[n++] = 0x1A;
    ad[n++] = 3; ad[n++] = 0x19; put16(ad + n, v->appearance); n += 2;
    ad[n++] = 3; ad[n++] = 0x03; put16(ad + n, v->hid ? 0x1812 : 0xFE9F); n += 2;
    b[9] = n;
    b[10 + n] = (uint8_t)(v->rssi - 3 + (int)(rnd() % 5) - 2);
    le_evt(0x02, b, (uint8_t)(11 + n));
    if (c.le_active) {               /* SCAN_RSP with the complete name */
        b[1] = 0x04;
        size_t nl = strlen(v->name);
        ad[0] = (uint8_t)(nl + 1);
        ad[1] = 0x09;
        memcpy(ad + 2, v->name, nl);
        n = (uint8_t)(nl + 2);
        b[9] = n;
        b[10 + n] = (uint8_t)(v->rssi - 3);
        le_evt(0x02, b, (uint8_t)(11 + n));
    }
}

static void conn_complete(sim_conn_t *k, uint8_t st, const uint8_t addr[6])
{
    uint8_t b[11];
    b[0] = st;
    put16(b + 1, k ? k->handle : 0);
    put_addr(b + 3, addr);
    b[9] = 0x01;
    b[10] = 0;
    evt(0x03, b, 11);
}

static void disc_complete(sim_conn_t *k, uint8_t reason)
{
    uint8_t b[4];
    b[0] = 0;
    put16(b + 1, k->handle);
    b[3] = reason;
    evt(0x05, b, 4);
    if (k->avdtp_state)
        stats.a2dp_state = 0;
    if (k->dev == 0)
        sco_handle = 0;
    logf_("bt-sim: %s disconnected (0x%02x)", devs[k->dev].name, reason);
    k->used = 0;
    update_masks();
}

static void auth_complete(sim_conn_t *k, uint8_t st)
{
    uint8_t b[3];
    b[0] = st;
    put16(b + 1, k->handle);
    evt(0x06, b, 3);
}

static void enc_change(sim_conn_t *k)
{
    uint8_t b[4];
    b[0] = 0;
    put16(b + 1, k->handle);
    b[3] = 1;
    k->enc = 1;
    evt(0x08, b, 4);
}

static void addr_event(uint8_t code, int d)
{
    uint8_t b[6];
    put_addr(b, devs[d].addr);
    evt(code, b, 6);
}

static void new_key(sim_conn_t *k, uint8_t type)
{
    sim_dev_t *v = &devs[k->dev];
    for (int i = 0; i < 16; i++)
        v->key[i] = (uint8_t)rnd();
    v->has_key = 1;
    uint8_t b[23];
    put_addr(b, v->addr);
    memcpy(b + 6, v->key, 16);
    b[22] = type;
    evt(0x18, b, 23);
    update_masks();
}

static void pairing_done(sim_conn_t *k, uint8_t st)
{
    sim_dev_t *v = &devs[k->dev];
    uint8_t b[7];
    b[0] = st;
    put_addr(b + 1, v->addr);
    evt(0x36, b, 7);                  /* Simple Pairing Complete */
    k->pairing = 0;
    if (st == 0) {
        int authenticated = (v->io == IO_KEYBOARD_ONLY) ||
                            (v->io == IO_DISPLAY_YESNO && k->host_io == IO_DISPLAY_YESNO);
        new_key(k, authenticated ? 5 : 4);
        k->auth = 1;
        logf_("bt-sim: %s paired", v->name);
    }
    if (k->host_initiated)
        auth_complete(k, st);
    else if (st == 0)
        timer_add(30, T_ENC_DONE, k->dev, k->handle, 0);
    k->host_initiated = 0;
}

/* After the host answered the IO capability request: pick the association model. */
static void ssp_stage1(sim_conn_t *k)
{
    sim_dev_t *v = &devs[k->dev];
    uint8_t b[10];
    put_addr(b, v->addr);
    b[6] = v->io;
    b[7] = 0;
    b[8] = 0x03;
    evt(0x32, b, 9);                  /* IO Capability Response (remote) */
    k->value = rnd() % 1000000u;
    put32(b + 6, k->value);
    if (v->io == IO_KEYBOARD_ONLY && (k->host_io == IO_DISPLAY_ONLY || k->host_io == IO_DISPLAY_YESNO)) {
        evt(0x3B, b, 10);             /* User Passkey Notification: user types it on the keyboard */
        timer_add(400, T_PASSKEY_TYPED, k->dev, k->handle, 0);
    } else if (k->host_io == IO_KEYBOARD_ONLY && (v->io == IO_DISPLAY_ONLY || v->io == IO_DISPLAY_YESNO)) {
        evt(0x34, b, 6);              /* User Passkey Request */
    } else {
        evt(0x33, b, 10);             /* User Confirmation Request (numeric / just works) */
    }
}

/* ---- L2CAP + AVDTP sink (CZ Headphones) ----------------------------------------- */
static void l2_send(sim_conn_t *k, uint16_t cid, const uint8_t *d, size_t n)
{
    uint8_t b[1100];
    if (n + 4 > sizeof(b))
        return;
    put16(b, (uint16_t)n);
    put16(b + 2, cid);
    memcpy(b + 4, d, n);
    acl_out(k, b, n + 4);
}

static void sig_send(sim_conn_t *k, uint8_t code, uint8_t id, const uint8_t *d, uint16_t n)
{
    uint8_t b[64];
    b[0] = code;
    b[1] = id;
    put16(b + 2, n);
    memcpy(b + 4, d, n);
    l2_send(k, 0x0001, b, (size_t)n + 4);
}

static sim_ch_t *ch_by_scid(sim_conn_t *k, uint16_t scid)
{
    for (int i = 0; i < MAX_CH; i++)
        if (k->ch[i].used && k->ch[i].scid == scid)
            return &k->ch[i];
    return NULL;
}

static void avdtp_send(sim_conn_t *k, sim_ch_t *ch, uint8_t label, uint8_t msgtype, uint8_t sig,
                       const uint8_t *d, size_t n)
{
    uint8_t b[64];
    b[0] = (uint8_t)((label << 4) | msgtype);   /* single packet */
    b[1] = sig;
    if (n)
        memcpy(b + 2, d, n);
    l2_send(k, ch->dcid, b, n + 2);
}

static sim_ch_t *ch_by_psm(sim_conn_t *k, uint16_t psm, int media)
{
    for (int i = 0; i < MAX_CH; i++)
        if (k->ch[i].used && k->ch[i].psm == psm && k->ch[i].media == media)
            return &k->ch[i];
    return NULL;
}

/* ---- the headphones as initiator: signalling, SET_CONFIGURATION, OPEN, media, START ---- */
static void open_channel(sim_conn_t *k, uint16_t psm, int media)
{
    for (int i = 0; i < MAX_CH; i++)
        if (!k->ch[i].used) {
            sim_ch_t *ch = &k->ch[i];
            memset(ch, 0, sizeof(*ch));
            ch->used = 1;
            ch->scid = k->next_cid++;
            ch->psm = psm;
            ch->media = media;
            uint8_t d[4];
            put16(d, ch->psm);
            put16(d + 2, ch->scid);
            sig_send(k, 0x02, k->sig_ident++, d, 4);
            return;
        }
}

static void rnd_bytes(uint8_t *p, size_t n) { while (n--) *p++ = (uint8_t)rnd(); }

static void ble_send(void *ctx, uint16_t cid, const uint8_t *p, size_t n)
{
    (void)ctx;
    sim_conn_t *k = conn_by_dev(LE_KBD);
    if (k && k->up)
        l2_send(k, cid, p, n);
}

static void hfp_send(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx;
    sim_conn_t *k = conn_by_dev(0);
    sim_ch_t *ch = k ? ch_by_psm(k, 0x0003, 0) : NULL;
    if (ch)
        l2_send(k, ch->dcid, p, n);
}

/* 10 ms of the headphones' microphone: 600 Hz (a triangle: no libm needed) at 8 kHz */
static void sco_packet(void)
{
    uint8_t b[4 + 160] = { 0x03, 0, 0, 160 };
    put16(b + 1, sco_handle);
    for (int i = 0; i < 80; i++) {
        sco_phase = (sco_phase + 600) % 8000;
        int t = (int)sco_phase;
        put16(b + 4 + 2 * i, (uint16_t)(int16_t)(t < 4000 ? t * 4 - 8000 : 24000 - t * 4));
    }
    out_put(b, sizeof(b));
}

/* The keyboard's service record: one attribute (0x0206), in pieces of 60 bytes. */
static void on_sdp(sim_conn_t *k, sim_ch_t *ch, const uint8_t *p, size_t n)
{
    uint8_t rec[160], r[80];
    size_t l = sizeof(hid_desc), o = 0, from = 0;
    if (n < 18 || p[0] != 0x06)
        return;
    if (p[8] == 0x11 && p[9] == 0x24 && p[15] == 0x02 && p[16] == 0x06) {
        const uint8_t h[] = { 0x35, (uint8_t)(l + 13), 0x35, (uint8_t)(l + 11), 0x09, 0x02, 0x06,
                              0x35, (uint8_t)(l + 6), 0x35, (uint8_t)(l + 4), 0x08, 0x22, 0x25, (uint8_t)l };
        memcpy(rec, h, sizeof(h));
        memcpy(rec + sizeof(h), hid_desc, l);
        o = sizeof(h) + l;
    } else if (p[8] == 0x11 && p[9] == 0x1E && p[15] == 0 && p[16] == 4 && devs[k->dev].a2dp_sink) {
        const uint8_t h[] = { 0x35, 19, 0x35, 17, 0x09, 0x00, 0x04, 0x35, 12, 0x35, 3, 0x19, 0x01, 0x00,
                              0x35, 5, 0x19, 0x00, 0x03, 0x08, SIM_HFP_CHANNEL };
        memcpy(rec, h, sizeof(h));
        o = sizeof(h);
    } else {
        rec[0] = 0x35;
        rec[1] = 0;
        o = 2;
    }
    if (p[17] == 1)
        from = p[18];
    size_t part = o - from > 60 ? 60 : o - from;
    r[0] = 0x07;
    r[1] = p[1];
    r[2] = p[2];
    r[5] = 0;
    r[6] = (uint8_t)part;
    memcpy(r + 7, rec + from, part);
    r[7 + part] = from + part < o;
    r[8 + part] = (uint8_t)(from + part);
    r[3] = 0;
    r[4] = (uint8_t)(3 + part + r[7 + part]);
    l2_send(k, ch->dcid, r, 8 + part + r[7 + part]);
}

static int hp_start;
static bt_sim_aac_t aac_dec;
void bt_sim_set_aac(bt_sim_aac_t dec) { aac_dec = dec; }

static void hp_step(sim_conn_t *k)
{
    static const uint8_t cfg[] = { 1 << 2, 1 << 2, 0x01, 0x00, 0x07, 0x06, 0x00, 0x00, 0x21, 0x15, 2, 35 };
    static const uint8_t seid[] = { 1 << 2 };
    sim_ch_t *s = ch_by_psm(k, 0x0019, 0);
    switch (k->hp_int) {
    case 1: k->hp_int = 2; memcpy(k->sbc_cfg, cfg + 8, 4); avdtp_send(k, s, 1, 0, 0x03, cfg, sizeof(cfg)); break;
    case 2: k->hp_int = 3; avdtp_send(k, s, 2, 0, 0x06, seid, 1); break;
    case 3: k->hp_int = 4; k->avdtp_state = 2; open_channel(k, 0x0019, 1); break;
    case 4:
        if (!hp_start) {
            k->hp_int = 0;
            break;
        }
        k->hp_int = 5; avdtp_send(k, s, 3, 0, 0x07, seid, 1); break;
    case 5: k->hp_int = 0; k->avdtp_state = 3; stats.a2dp_state = 3; break;
    default: break;
    }
}

/* ---- AVRCP: volume target, and what the buttons send ---- */
static void avrcp_send(sim_conn_t *k, uint8_t label, int rsp, const uint8_t *avc, size_t n)
{
    sim_ch_t *ch = ch_by_psm(k, 0x0017, 0);
    uint8_t b[64] = { (uint8_t)(label << 4 | (rsp ? 2 : 0)), 0x11, 0x0E };
    if (!ch)
        return;
    memcpy(b + 3, avc, n);
    l2_send(k, ch->dcid, b, n + 3);
}

static void avrcp_vendor(sim_conn_t *k, uint8_t label, int rsp, uint8_t ctype, uint8_t pdu, const uint8_t *d, size_t n)
{
    uint8_t b[32] = { ctype, 0x48, 0x00, 0x00, 0x19, 0x58, pdu, 0, 0, (uint8_t)n };
    memcpy(b + 10, d, n);
    avrcp_send(k, label, rsp, b, n + 10);
}

static void hp_register_status(sim_conn_t *k)
{
    const uint8_t d[5] = { 0x01 };
    avrcp_vendor(k, 9, 0, 0x03, 0x31, d, 5);
}

static void on_avrcp(sim_conn_t *k, const uint8_t *p, size_t n)
{
    if (n < 6)
        return;
    uint8_t label = p[0] >> 4, r[2];
    const uint8_t *a = p + 3;
    if (a[2] != 0x00 || n < 13)
        return;
    if (p[0] & 2) {                    /* response: the playback status we registered for */
        if (a[6] == 0x31 && n >= 15 && a[10] == 0x01) {
            k->status = a[11];
            if ((a[0] & 0x0F) == 0x0D)
                hp_register_status(k);
        }
        return;
    }
    if (a[6] == 0x31 && n >= 14 && a[10] == 0x0D) {        /* register: volume changed */
        k->vol_label = label;
        r[0] = 0x0D;
        r[1] = (uint8_t)hp_vol;
        avrcp_vendor(k, label, 1, 0x0F, 0x31, r, 2);
    } else if (a[6] == 0x50 && n >= 14) {                  /* set absolute volume */
        hp_vol = a[10] & 0x7F;
        r[0] = (uint8_t)hp_vol;
        avrcp_vendor(k, label, 1, 0x09, 0x50, r, 1);
        logf_("bt-sim: absolute volume %d", hp_vol);
    }
}

static void channel_ready(sim_conn_t *k, sim_ch_t *ch)
{
    if (ch->cfg != 3)
        return;
    ch->cfg |= 4;
    if (ch->psm == 0x0003) {
        sim_hfp_open(&hfp);
        if (hfp_out)
            sim_hfp_start(&hfp);
        hfp_out = 0;
    }
    if (ch->psm == 0x0011 && k->hid_int)
        open_channel(k, 0x0013, 0);
    else if (ch->psm == 0x0017)
        hp_register_status(k);
    else if (k->hp_int == 1 || (k->hp_int == 4 && ch->media))
        hp_step(k);
}

static void on_avdtp(sim_conn_t *k, sim_ch_t *ch, const uint8_t *p, size_t n)
{
    if (n < 2)
        return;
    if ((p[0] & 3) == 2 && k->hp_int) {        /* accepted: the next step of our set-up */
        hp_step(k);
        return;
    }
    uint8_t label = p[0] >> 4, ptype = (p[0] >> 2) & 3, mtype = p[0] & 3, sig = p[1] & 0x3F;
    if (ptype != 0 || mtype != 0)      /* only single-packet commands expected */
        return;
    uint8_t r[32];
    switch (sig) {
    case 0x01:                         /* DISCOVER: one SBC sink SEP, seid 1 */
        r[0] = (uint8_t)(1 << 2 | (k->avdtp_state ? 2 : 0));
        r[1] = (uint8_t)(0 << 4 | 1 << 3);
        r[2] = (uint8_t)(2 << 2 | (r[0] & 2));        /* and an AAC one, if there is a decoder */
        r[3] = 1 << 3;
        avdtp_send(k, ch, label, 2, sig, r, aac_dec ? 4 : 2);
        break;
    case 0x02:                         /* GET_CAPABILITIES */
    case 0x0C: {                       /* GET_ALL_CAPABILITIES */
        uint8_t caps[] = { 0x01, 0x00,                       /* media transport */
                           0x07, 0x06, 0x00, 0x00,           /* media codec: audio, SBC */
                           0xFF, 0xFF, 2, 53 };              /* all modes, bitpool 2..53 */
        static const uint8_t aac[] = { 0x01, 0x00, 0x07, 0x08, 0x00, 0x02, 0x80, 0x01, 0x04, 0x84, 0xE2, 0x00 };
        if (n > 2 && p[2] >> 2 == 2)                  /* MPEG-2 LC, 44.1 kHz stereo, VBR, 320 kbit/s */
            avdtp_send(k, ch, label, 2, sig, aac, sizeof(aac));
        else
            avdtp_send(k, ch, label, 2, sig, caps, sizeof(caps));
        break;
    }
    case 0x03: {                       /* SET_CONFIGURATION: acp seid, int seid, caps */
        size_t o = 4;
        k->aac = p[2] >> 2 == 2;
        while (o + 2 <= n) {
            uint8_t cat = p[o], l = p[o + 1];
            if (o + 2 + l > n)
                break;
            if (cat == 0x07 && l >= 6)
                memcpy(k->sbc_cfg, p + o + 4, 4);
            o += 2u + l;
        }
        k->avdtp_state = 1;
        stats.a2dp_state = 1;
        if (k->aac && (k->sbc_cfg[0] != 0x80 || k->sbc_cfg[1] != 0x01 || k->sbc_cfg[2] != 0x04)) {
            k->avdtp_state = 0;
            stats.a2dp_state = 0;
            r[0] = 0x07;
            r[1] = 0x29;
            avdtp_send(k, ch, label, 3, sig, r, 2);
            break;
        }
        if (k->aac)
            logf_("bt-sim: A2DP configured AAC");
        else
            logf_("bt-sim: A2DP configured SBC %02x %02x bitpool %u..%u", k->sbc_cfg[0], k->sbc_cfg[1],
              k->sbc_cfg[2], k->sbc_cfg[3]);
        avdtp_send(k, ch, label, 2, sig, NULL, 0);
        break;
    }
    case 0x06:                         /* OPEN */
        k->avdtp_state = 2;
        stats.a2dp_state = 2;
        avdtp_send(k, ch, label, 2, sig, NULL, 0);
        break;
    case 0x07:                         /* START */
        k->avdtp_state = 3;
        stats.a2dp_state = 3;
        logf_("bt-sim: A2DP streaming");
        avdtp_send(k, ch, label, 2, sig, NULL, 0);
        break;
    case 0x09:                         /* SUSPEND */
        k->avdtp_state = 2;
        stats.a2dp_state = 2;
        avdtp_send(k, ch, label, 2, sig, NULL, 0);
        break;
    case 0x08:                         /* CLOSE */
    case 0x0A:                         /* ABORT */
        k->avdtp_state = 0;
        stats.a2dp_state = 0;
        avdtp_send(k, ch, label, 2, sig, NULL, 0);
        break;
    default:
        avdtp_send(k, ch, label, 1, sig, NULL, 0);   /* general reject */
        break;
    }
}

static uint32_t bits_(const uint8_t *p, size_t *pos, int n)
{
    uint32_t v = 0;
    for (; n > 0; n--, (*pos)++)
        v = v << 1 | (p[*pos >> 3] >> (7 - (*pos & 7)) & 1);
    return v;
}

/* RTP payload: one AudioMuxElement(1) with a StreamMuxConfig, version 0 */
static int on_aac(const uint8_t *p, size_t n)
{
    uint8_t raw[1536];
    int16_t pcm[2048];
    size_t pos = 0, len = 0, b;
    if (n < 8 || bits_(p, &pos, 1) || bits_(p, &pos, 1) || !bits_(p, &pos, 1) || bits_(p, &pos, 13))
        return -1;
    uint32_t aot = bits_(p, &pos, 5), sfi = bits_(p, &pos, 4), ch = bits_(p, &pos, 4), ga = bits_(p, &pos, 3);
    if (aot != 2 || sfi != 4 || ch != 2 || ga || bits_(p, &pos, 3) || bits_(p, &pos, 8) != 0xFF || bits_(p, &pos, 2))
        return -1;
    do {
        if (pos / 8 + 1 >= n)
            return -1;
        b = bits_(p, &pos, 8);
        len += b;
    } while (b == 255);
    if (len > sizeof(raw) || (pos + 8 * len + 7) / 8 != n)
        return -1;
    for (size_t i = 0; i < len; i++)
        raw[i] = (uint8_t)bits_(p, &pos, 8);
    if (aac_dec(raw, (int)len, pcm) != 1024)
        return -1;
    stats.a2dp_frames++;
    stats.sbc_rate = 44100;
    stats.sbc_channels = 2;
    stats.sbc_bitpool = 0;
    for (int i = 0; i < 2048; i++) {
        if (pcm_w - pcm_r >= PCM_RING)
            pcm_r++;
        pcm_ring[pcm_w++ % PCM_RING] = pcm[i];
    }
    stats.pcm_frames += 1024;
    return 0;
}

static void on_media(sim_conn_t *k, const uint8_t *p, size_t n)
{
    stats.a2dp_packets++;
    stats.a2dp_bytes += (uint32_t)n;
    if (k->avdtp_state != 3 || n < 13 || (p[0] >> 6) != 2) {
        stats.a2dp_bad++;
        return;
    }
    size_t o = 12 + (size_t)(p[0] & 0x0F) * 4;   /* RTP header + CSRCs */
    if (o >= n) {
        stats.a2dp_bad++;
        return;
    }
    if (k->aac) {
        if (!(p[1] & 0x80) || on_aac(p + o, n - o) < 0) {
            stats.a2dp_bad++;
            logf_("bt-sim: bad AAC packet (%u bytes)", (unsigned)n);
        }
        return;
    }
    int nframes = p[o] & 0x0F;
    o++;
    for (int f = 0; f < nframes && o < n; f++) {
        if (p[o] != 0x9C) {
            stats.a2dp_bad++;
            return;
        }
        int16_t pcm[128 * 2];
        int frames = 0, rate = 0, chans = 0, bitpool = 0;
        size_t used = 0;
        if (sim_sbc_decode(p + o, n - o, pcm, &frames, &rate, &chans, &bitpool, &used) < 0 || !used) {
            stats.a2dp_bad++;
            return;
        }
        stats.a2dp_frames++;
        stats.sbc_rate = (uint32_t)rate;
        stats.sbc_channels = (uint32_t)chans;
        stats.sbc_bitpool = (uint32_t)bitpool;
        for (int i = 0; i < frames * chans; i++) {
            if (pcm_w - pcm_r >= PCM_RING)
                pcm_r++;                  /* overwrite oldest */
            pcm_ring[pcm_w++ % PCM_RING] = pcm[i];
        }
        stats.pcm_frames += (uint32_t)frames;
        o += used;
    }
}

static void on_signal(sim_conn_t *k, uint8_t code, uint8_t id, const uint8_t *d, uint16_t n)
{
    uint8_t r[16];
    sim_ch_t *ch;
    switch (code) {
    case 0x02: {                       /* connection request */
        uint16_t psm = le16(d), hcid = le16(d + 2);
        int ok = devs[k->dev].a2dp_sink && (psm == 0x0019 || psm == 0x0017 || psm == 0x0001 || psm == 0x0003);
        ok |= devs[k->dev].hid && (psm == 0x0001 || psm == 0x0011 || psm == 0x0013) && (k->enc || psm == 0x0001);
        ch = NULL;
        for (int i = 0; ok && i < MAX_CH; i++)
            if (!k->ch[i].used) {
                ch = &k->ch[i];
                break;
            }
        if (ch) {
            memset(ch, 0, sizeof(*ch));
            ch->used = 1;
            ch->scid = k->next_cid++;
            ch->dcid = hcid;
            ch->psm = psm;
            /* first AVDTP channel = signalling, second = media transport */
            int sigs = 0;
            for (int i = 0; i < MAX_CH; i++)
                if (k->ch[i].used && k->ch[i].psm == 0x0019 && &k->ch[i] != ch)
                    sigs++;
            ch->media = psm == 0x0019 && sigs > 0 && k->avdtp_state >= 2;
        }
        put16(r, ch ? ch->scid : 0);
        put16(r + 2, hcid);
        put16(r + 4, ch ? 0 : 0x0002);
        put16(r + 6, 0);
        sig_send(k, 0x03, id, r, 8);
        if (ch) {                      /* our configuration request */
            put16(r, ch->dcid);
            put16(r + 2, 0);
            r[4] = 0x01; r[5] = 2;
            put16(r + 6, 895);
            sig_send(k, 0x04, k->sig_ident++, r, 8);
        }
        break;
    }
    case 0x03:                         /* connection response (headphones as initiator) */
        ch = ch_by_scid(k, le16(d + 2));
        if (!ch || le16(d + 4) == 1)
            break;
        if (le16(d + 4)) {
            ch->used = 0;
            break;
        }
        ch->dcid = le16(d);
        put16(r, ch->dcid);
        put16(r + 2, 0);
        r[4] = 0x01; r[5] = 2;
        put16(r + 6, 895);
        sig_send(k, 0x04, k->sig_ident++, r, 8);
        break;
    case 0x04: {                       /* configuration request from host */
        ch = ch_by_scid(k, le16(d));
        put16(r, ch ? ch->dcid : 0);
        put16(r + 2, 0);
        put16(r + 4, ch ? 0 : 0x0002);
        sig_send(k, 0x05, id, r, 6);
        if (ch) {
            ch->cfg |= 2;
            channel_ready(k, ch);
        }
        break;
    }
    case 0x05:                         /* configuration response */
        ch = ch_by_scid(k, le16(d));
        if (ch && le16(d + 4) == 0) {
            ch->cfg |= 1;
            channel_ready(k, ch);
        }
        break;
    case 0x06: {                       /* disconnection request */
        uint16_t dcid = le16(d), scid = le16(d + 2);
        put16(r, dcid);
        put16(r + 2, scid);
        sig_send(k, 0x07, id, r, 4);
        ch = ch_by_scid(k, dcid);
        if (ch) {
            if (!ch->media && ch->psm == 0x0019) {
                k->avdtp_state = 0;
                stats.a2dp_state = 0;
            }
            ch->used = 0;
        }
        break;
    }
    case 0x0A:                         /* information request: not supported */
        put16(r, le16(d));
        put16(r + 2, 1);
        sig_send(k, 0x0B, id, r, 4);
        break;
    case 0x08:                         /* echo */
        sig_send(k, 0x09, id, d, n > 32 ? 32 : n);
        break;
    default:
        break;
    }
}

static void on_acl(const uint8_t *p, size_t n)
{
    uint16_t hf = le16(p), len = le16(p + 2);
    sim_conn_t *k = conn_by_handle(hf & 0x0FFF);
    stats.acl_in++;
    if (!k || !k->up)
        return;
    k->nocp++;
    if ((size_t)len + 4 > n || len < 4)
        return;
    const uint8_t *l2 = p + 4;
    uint16_t plen = le16(l2), cid = le16(l2 + 2);
    if ((hf >> 12 & 3) == 1 || (size_t)plen + 4 > len)
        return;                       /* the host never needs to fragment towards us here */
    l2 += 4;
    if (cid == 0x0001) {
        size_t o = 0;
        while (o + 4 <= plen) {
            uint16_t cl = le16(l2 + o + 2);
            if (o + 4 + cl > plen)
                break;
            on_signal(k, l2[o], l2[o + 1], l2 + o + 4, cl);
            o += 4u + cl;
        }
        return;
    }
    if (cid < 0x40) {
        if (k->dev == LE_KBD)
            sim_ble_rx(&ble, cid, l2, plen);
        return;
    }
    sim_ch_t *ch = ch_by_scid(k, cid);
    if (!ch)
        return;
    if (ch->psm == 0x0001)
        on_sdp(k, ch, l2, plen);
    else if (ch->psm == 0x0003)
        sim_hfp_rx(&hfp, l2, plen);
    else if (ch->psm == 0x0013) {
        if (plen == 3 && l2[0] == 0xA2 && l2[1] == 1)
            devs[k->dev].leds = l2[2] + 1;
    } else if (ch->psm == 0x0011)
        ;
    else if (ch->psm == 0x0017)
        on_avrcp(k, l2, plen);
    else if (ch->media)
        on_media(k, l2, plen);
    else
        on_avdtp(k, ch, l2, plen);
}

/* ---- commands ---------------------------------------------------------------------- */
static void controller_reset(void)
{
    memset(c.evmask, 0, sizeof(c.evmask));
    c.evmask[0] = c.evmask[1] = c.evmask[2] = c.evmask[3] = c.evmask[4] = 0xFF;
    c.evmask[5] = 0x1F;                       /* spec default 0x00001FFFFFFFFFFF */
    memset(c.le_evmask, 0, sizeof(c.le_evmask));
    c.le_evmask[0] = 0x1F;
    c.scan_enable = 0;
    c.ssp = 0;
    c.inq_mode = 0;
    c.le_host = 0;
    c.inquiry = 0;
    c.le_scan = 0;
    c.le_adv = 0;
    c.le_connecting = 0;
    c.naccept = 0;
    sco_handle = 0;
    memset(conns, 0, sizeof(conns));
    memset(timers, 0, sizeof(timers));
    update_masks();
}

static void on_command(uint16_t op, const uint8_t *p, uint8_t plen)
{
    uint8_t r[256];
    int d;
    sim_conn_t *k;
    stats.cmds++;
    memset(r, 0, sizeof(r));
    switch (op) {
    /* ---------------- link control ---------------- */
    case OP(1, 0x0001):                               /* Inquiry */
        if (c.inquiry) {
            cs(op, 0x0C);
            break;
        }
        cs(op, 0);
        c.inquiry = 1;
        for (int i = 0; i < NDEV; i++)
            if (devs[i].bredr)
                timer_add(300 + (uint64_t)i * 450, T_INQ_RESULT, i, 0, 0);
        timer_add((uint64_t)(plen >= 4 ? p[3] : 1) * 1280, T_INQ_DONE, -1, 0, 0);
        break;
    case OP(1, 0x0002):                               /* Inquiry Cancel */
        cc_st(op, c.inquiry ? 0 : 0x0C);
        c.inquiry = 0;
        timers_cancel(T_INQ_RESULT);
        timers_cancel(T_INQ_DONE);
        break;
    case OP(1, 0x0005):                               /* Create Connection */
        d = dev_by_wire(p);
        if (d >= 0 && conn_by_dev(d)) {
            cs(op, 0x0B);
            break;
        }
        cs(op, 0);
        if (d >= 0 && devs[d].bredr) {
            k = conn_new(d, 0);
            timer_add(120, T_CONN_DONE, d, k ? k->handle : 0, k ? 0 : 0x09);
        } else {                                      /* nobody answers the page */
            get_addr(c.page_fail_addr, p);
            timers_cancel(T_PAGE_FAIL);
            timer_add(800, T_PAGE_FAIL, -1, 0, 0x04);
        }
        break;
    case OP(1, 0x0008):                               /* Create Connection Cancel */
        d = dev_by_wire(p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (d < 0) {
            uint8_t a[6];
            get_addr(a, p);
            int pending = 0;
            for (int i = 0; i < MAX_TIMERS; i++)
                if (timers[i].used && timers[i].kind == T_PAGE_FAIL && !memcmp(a, c.page_fail_addr, 6)) {
                    timers[i].used = 0;
                    pending = 1;
                }
            cc_st_addr(op, pending ? 0 : 0x0C, p);
            if (pending)
                conn_complete(NULL, 0x02, a);
        } else if (k && !k->up) {
            cc_st_addr(op, 0, p);
            for (int i = 0; i < MAX_TIMERS; i++)
                if (timers[i].used && timers[i].kind == T_CONN_DONE && timers[i].dev == d)
                    timers[i].used = 0;
            conn_complete(k, 0x02, devs[d].addr);
            k->used = 0;
        } else {
            cc_st_addr(op, 0x0C, p);
        }
        break;
    case OP(1, 0x0028):                               /* Setup Synchronous Connection */
        k = conn_by_handle(le16(p) & 0x0FFF);
        cs(op, k && k->up && plen == 17 ? 0 : 0x02);
        if (k && k->up)                               /* headphones open their microphone in a call only */
            timer_add(80, T_SCO_UP, k->dev, 0, k->dev == 0 && hfp.call ? 0 : 0x0D);
        break;
    case OP(1, 0x0006):                               /* Disconnect */
        if (sco_handle && (le16(p) & 0x0FFF) == sco_handle) {
            uint8_t e[4] = { 0, p[0], p[1], 0x16 };
            cs(op, 0);
            sco_handle = 0;
            evt(0x05, e, 4);
            break;
        }
        k = conn_by_handle(le16(p) & 0x0FFF);
        if (!k || !k->up) {
            cs(op, 0x02);
            break;
        }
        cs(op, 0);
        timer_add(40, T_DISC_DONE, k->dev, k->handle, 0x16);
        break;
    case OP(1, 0x0009):                               /* Accept Connection Request */
        d = dev_by_wire(p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (!k || k->up) {
            cs(op, 0x02);
            break;
        }
        cs(op, 0);
        timer_add(60, T_ACCEPT_DONE, d, k->handle, 0);
        break;
    case OP(1, 0x000A):                               /* Reject Connection Request */
        d = dev_by_wire(p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (!k || k->up) {
            cs(op, 0x02);
            break;
        }
        cs(op, 0);
        conn_complete(NULL, plen >= 7 ? p[6] : 0x0F, devs[d].addr);
        k->used = 0;
        break;
    case OP(1, 0x000B):                               /* Link Key Request Reply */
        d = dev_by_wire(p);
        cc_st_addr(op, 0, p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (!k)
            break;
        if (devs[d].has_key && !memcmp(devs[d].key, p + 6, 16)) {
            k->auth = 1;
            if (k->host_initiated)
                auth_complete(k, 0);
            else
                timer_add(30, T_ENC_DONE, d, k->handle, 0);
        } else {
            /* remote lost the bond: authentication fails, it drops the link */
            if (k->host_initiated)
                auth_complete(k, 0x06);
            timer_add(50, T_DISC_DONE, d, k->handle, 0x05);
        }
        k->host_initiated = 0;
        break;
    case OP(1, 0x000C):                               /* Link Key Request Negative Reply */
        d = dev_by_wire(p);
        cc_st_addr(op, 0, p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (!k)
            break;
        k->pairing = 1;
        if (c.ssp)
            addr_event(0x31, d);                      /* IO Capability Request */
        else
            addr_event(0x16, d);                      /* PIN Code Request */
        break;
    case OP(1, 0x000D):                               /* PIN Code Request Reply */
        d = dev_by_wire(p);
        cc_st_addr(op, 0, p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (k) {
            new_key(k, 0);
            k->auth = 1;
            k->pairing = 0;
            if (k->host_initiated)
                auth_complete(k, 0);
            k->host_initiated = 0;
        }
        break;
    case OP(1, 0x000E):                               /* PIN Code Request Negative Reply */
        d = dev_by_wire(p);
        cc_st_addr(op, 0, p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (k && k->host_initiated) {
            auth_complete(k, 0x06);
            k->host_initiated = 0;
        }
        break;
    case OP(1, 0x0011):                               /* Authentication Requested */
        k = conn_by_handle(le16(p) & 0x0FFF);
        if (!k || !k->up) {
            cs(op, 0x02);
            break;
        }
        cs(op, 0);
        k->host_initiated = 1;
        addr_event(0x17, k->dev);                     /* Link Key Request */
        break;
    case OP(1, 0x0013):                               /* Set Connection Encryption */
        k = conn_by_handle(le16(p) & 0x0FFF);
        if (!k || !k->up) {
            cs(op, 0x02);
            break;
        }
        if (!k->auth) {
            cs(op, 0x0C);
            break;
        }
        cs(op, 0);
        timer_add(30, T_ENC_DONE, k->dev, k->handle, 0);
        break;
    case OP(1, 0x0019):                               /* Remote Name Request */
        cs(op, 0);
        d = dev_by_wire(p);
        if (d >= 0)
            timer_add(150, T_NAME_DONE, d, 0, 0);
        else {
            r[0] = 0x04;
            memcpy(r + 1, p, 6);
            evt(0x07, r, 255);
        }
        break;
    case OP(1, 0x001A):                               /* Remote Name Request Cancel */
        cc_st_addr(op, 0, p);
        d = dev_by_wire(p);
        for (int i = 0; i < MAX_TIMERS; i++)
            if (timers[i].used && timers[i].kind == T_NAME_DONE && timers[i].dev == d)
                timers[i].used = 0;
        r[0] = 0x02;
        memcpy(r + 1, p, 6);
        evt(0x07, r, 255);
        break;
    case OP(1, 0x002B):                               /* IO Capability Request Reply */
        d = dev_by_wire(p);
        cc_st_addr(op, 0, p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (k) {
            k->host_io = p[6];
            ssp_stage1(k);
        }
        break;
    case OP(1, 0x0034):                               /* IO Capability Request Negative Reply */
        d = dev_by_wire(p);
        cc_st_addr(op, 0, p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (k)
            pairing_done(k, plen >= 7 ? p[6] : 0x18);
        break;
    case OP(1, 0x002C):                               /* User Confirmation Request Reply */
    case OP(1, 0x002E):                               /* User Passkey Request Reply */
        d = dev_by_wire(p);
        cc_st_addr(op, 0, p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (k && k->pairing) {
            int ok = op == OP(1, 0x002C) || (plen >= 10 && (uint32_t)(p[6] | p[7] << 8 | p[8] << 16 | (uint32_t)p[9] << 24) == k->value);
            pairing_done(k, ok ? 0 : 0x05);
        }
        break;
    case OP(1, 0x002D):                               /* User Confirmation Negative Reply */
    case OP(1, 0x002F):                               /* User Passkey Negative Reply */
        d = dev_by_wire(p);
        cc_st_addr(op, 0, p);
        k = d >= 0 ? conn_by_dev(d) : NULL;
        if (k && k->pairing)
            pairing_done(k, 0x05);
        break;
    /* ---------------- link policy ---------------- */
    case OP(2, 0x000F):                               /* Write Default Link Policy */
        cc_st(op, 0);
        break;
    case OP(2, 0x000D):                               /* Write Link Policy */
        r[0] = 0;
        put16(r + 1, le16(p));
        cc(op, r, 3);
        break;
    case OP(2, 0x0003):                               /* Sniff Mode */
    case OP(2, 0x0004):                               /* Exit Sniff Mode */
        cs(op, conn_by_handle(le16(p) & 0x0FFF) ? 0 : 0x02);
        break;
    /* ---------------- controller & baseband ---------------- */
    case OP(3, 0x0001):                               /* Set Event Mask */
        memcpy(c.evmask, p, 8);
        cc_st(op, 0);
        break;
    case OP(3, 0x0003):                               /* Reset */
        controller_reset();
        cc_st(op, 0);
        break;
    case OP(3, 0x0013):                               /* Write Local Name */
        memcpy(c.name, p, plen < 248 ? plen : 248);
        c.name[248] = 0;
        cc_st(op, 0);
        break;
    case OP(3, 0x0014):                               /* Read Local Name */
        r[0] = 0;
        memcpy(r + 1, c.name, 248);
        cc(op, r, 249);
        break;
    case OP(3, 0x0018):                               /* Write Page Timeout */
    case OP(3, 0x001C):                               /* Write Page Scan Activity */
    case OP(3, 0x001E):                               /* Write Inquiry Scan Activity */
    case OP(3, 0x0047):                               /* Write Page Scan Type */
    case OP(3, 0x0043):                               /* Write Inquiry Scan Type */
        cc_st(op, 0);
        break;
    case OP(3, 0x0019):                               /* Read Scan Enable */
        r[0] = 0;
        r[1] = c.scan_enable;
        cc(op, r, 2);
        break;
    case OP(3, 0x001A):                               /* Write Scan Enable */
        c.scan_enable = p[0];
        cc_st(op, 0);
        break;
    case OP(3, 0x0026):                               /* Write Voice Setting */
        cc_st(op, 0);
        break;
    case OP(3, 0x0023):                               /* Read Class of Device */
        r[0] = 0;
        put24(r + 1, c.cod);
        cc(op, r, 4);
        break;
    case OP(3, 0x0024):                               /* Write Class of Device */
        c.cod = (uint32_t)(p[0] | p[1] << 8 | p[2] << 16);
        cc_st(op, 0);
        break;
    case OP(3, 0x0045):                               /* Write Inquiry Mode */
        c.inq_mode = p[0];
        cc_st(op, p[0] > 2 ? 0x12 : 0);
        break;
    case OP(3, 0x0052):                               /* Write Extended Inquiry Response */
        memcpy(c.eir, p + 1, plen > 1 ? (plen - 1 < 240 ? plen - 1 : 240) : 0);
        cc_st(op, 0);
        break;
    case OP(3, 0x0056):                               /* Write Simple Pairing Mode */
        c.ssp = p[0];
        cc_st(op, 0);
        break;
    case OP(3, 0x006D):                               /* Write LE Host Supported */
        c.le_host = p[0];
        cc_st(op, 0);
        break;
    /* ---------------- informational ---------------- */
    case OP(4, 0x0001):                               /* Read Local Version */
        r[0] = 0;
        r[1] = 0x08;                                  /* Bluetooth 4.2 */
        put16(r + 2, 0x0000);
        r[4] = 0x08;
        put16(r + 5, 0x000F);                         /* Broadcom */
        put16(r + 7, 0x410C);                         /* BCM43430B0 (CYW43436) */
        cc(op, r, 9);
        break;
    case OP(4, 0x0002):                               /* Read Local Supported Commands */
        r[0] = 0;
        memset(r + 1, 0xFF, 64);
        cc(op, r, 65);
        break;
    case OP(4, 0x0003): {                             /* Read Local Supported Features */
        static const uint8_t f[8] = { 0xBF, 0xFE, 0xCF, 0xFE, 0xDB, 0xFF, 0x7B, 0x87 };
        r[0] = 0;
        memcpy(r + 1, f, 8);
        cc(op, r, 9);
        break;
    }
    case OP(4, 0x0005):                               /* Read Buffer Size */
        r[0] = 0;
        put16(r + 1, ACL_MTU);
        r[3] = 64;
        put16(r + 4, ACL_PKTS);
        put16(r + 6, 1);
        cc(op, r, 8);
        break;
    case OP(4, 0x0009):                               /* Read BD_ADDR */
        r[0] = 0;
        put_addr(r + 1, c.addr);
        cc(op, r, 7);
        break;
    /* ---------------- status ---------------- */
    case OP(5, 0x0005):                               /* Read RSSI */
        k = conn_by_handle(le16(p) & 0x0FFF);
        r[0] = k ? 0 : 0x02;
        put16(r + 1, le16(p));
        r[3] = (uint8_t)(k ? devs[k->dev].rssi + 10 : 0);
        cc(op, r, 4);
        break;
    case OP(5, 0x0003):                               /* Read Link Quality */
        r[0] = conn_by_handle(le16(p) & 0x0FFF) ? 0 : 0x02;
        put16(r + 1, le16(p));
        r[3] = 250;
        cc(op, r, 4);
        break;
    /* ---------------- LE ---------------- */
    case OP(8, 0x0001):                               /* LE Set Event Mask */
        memcpy(c.le_evmask, p, 8);
        cc_st(op, 0);
        break;
    case OP(8, 0x0002):                               /* LE Read Buffer Size */
        r[0] = 0;
        put16(r + 1, LE_MTU);
        r[3] = LE_PKTS;
        cc(op, r, 4);
        break;
    case OP(8, 0x0003):                               /* LE Read Local Supported Features */
        r[0] = 0;
        r[1] = 0x01;
        cc(op, r, 9);
        break;
    case OP(8, 0x0005):                               /* LE Set Random Address */
    case OP(8, 0x0006):                               /* LE Set Advertising Parameters */
    case OP(8, 0x0008):                               /* LE Set Advertising Data */
    case OP(8, 0x0009):                               /* LE Set Scan Response Data */
    case OP(8, 0x000B):                               /* LE Set Scan Parameters */
        if (op == OP(8, 0x000B))
            c.le_active = p[0];
        cc_st(op, 0);
        break;
    case OP(8, 0x000A):                               /* LE Set Advertise Enable */
        c.le_adv = p[0];
        cc_st(op, 0);
        break;
    case OP(8, 0x000C):                               /* LE Set Scan Enable */
        if (!c.le_host) {
            cc_st(op, 0x0C);
            break;
        }
        c.le_scan = p[0];
        cc_st(op, 0);
        timers_cancel(T_LE_ADV);
        if (c.le_scan)
            for (int i = 0; i < NDEV; i++)
                if (devs[i].le)
                    timer_add(100 + (uint64_t)i * 50, T_LE_ADV, i, 0, 0);
        break;
    case OP(8, 0x000D):                               /* LE Create Connection */
        d = p[4] ? -1 : dev_by_wire(p + 6);
        if (d >= 0 && p[5] != (devs[d].le == 2))
            d = -1;
        if (c.le_connecting || c.le_scan) {
            cs(op, 0x0C);
            break;
        }
        cs(op, 0);
        c.le_connecting = d >= 0 ? d + 1 : 100;
        if (d >= 0 && devs[d].le)
            timer_add(100, T_LE_CONN_DONE, d, 0, 0);
        break;
    case OP(8, 0x000E):                               /* LE Create Connection Cancel */
        if (!c.le_connecting) {
            cc_st(op, 0x0C);
            break;
        }
        cc_st(op, 0);
        timers_cancel(T_LE_CONN_DONE);
        memset(r, 0, 19);
        r[0] = 0x02;
        le_evt(0x01, r, 18);
        c.le_connecting = 0;
        break;
    case OP(8, 0x0010):                               /* LE Clear Accept List */
    case OP(8, 0x0011):                               /* LE Add Device To Accept List */
        if (c.le_connecting) {
            cc_st(op, 0x0C);
            break;
        }
        if (op == OP(8, 0x0010))
            c.naccept = 0;
        else if (c.naccept < 4 && (d = dev_by_wire(p + 1)) >= 0 && p[0] == (devs[d].le == 2))
            get_addr(c.accept[c.naccept++], p + 1);
        cc_st(op, 0);
        break;
    case OP(8, 0x0013):                               /* LE Connection Update */
        cs(op, 0);
        break;
    case OP(8, 0x0019): {                             /* LE Start Encryption */
        k = conn_by_handle(le16(p) & 0x0FFF);
        cs(op, k && k->le ? 0 : 0x02);
        if (!k || !k->le)
            break;
        int st = k->dev == LE_KBD ? sim_ble_encrypt(&ble, p + 2, p + 10, p + 12) : 0x06;
        if (!st) {
            timer_add(30, T_ENC_DONE, k->dev, k->handle, 0);
        } else {
            uint8_t e[4] = { (uint8_t)st, p[0], p[1], 0 };
            evt(0x08, e, 4);
        }
        break;
    }
    case OP(8, 0x0018):                               /* LE Rand */
        r[0] = 0;
        for (int i = 1; i <= 8; i++)
            r[i] = (uint8_t)rnd();
        cc(op, r, 9);
        break;
    case OP(8, 0x001C):                               /* LE Read Supported States */
        r[0] = 0;
        memset(r + 1, 0xFF, 8);
        cc(op, r, 9);
        break;
    /* ---------------- Broadcom vendor ---------------- */
    case OP(0x3F, 0x0001):                            /* Write BD_ADDR */
        get_addr(c.addr, p);
        cc_st(op, 0);
        break;
    case OP(0x3F, 0x001C):                            /* Write SCO PCM int param */
    case OP(0x3F, 0x0018):                            /* Update UART baud rate */
    case OP(0x3F, 0x0027):                            /* Write Sleep Mode */
    case OP(0x3F, 0x002E):                            /* Download Minidriver */
    case OP(0x3F, 0x0045):                            /* Write UART clock */
    case OP(0x3F, 0x004C):                            /* Write RAM */
    case OP(0x3F, 0x004E):                            /* Launch RAM */
        cc_st(op, 0);
        break;
    default:
        stats.unknown_cmds++;
        logf_("bt-sim: unknown command %04x (ogf %u ocf %03x)", op, op >> 10, op & 0x3FF);
        cc_st(op, 0x01);
        break;
    }
}

/* ---- timers ---------------------------------------------------------------------- */
static void run_timer(sim_timer_t *t)
{
    sim_conn_t *k;
    uint8_t b[255];
    switch (t->kind) {
    case T_INQ_RESULT:
        if (c.inquiry)
            send_inquiry_result(t->dev);
        break;
    case T_INQ_DONE:
        if (c.inquiry) {
            c.inquiry = 0;
            b[0] = 0;
            evt(0x01, b, 1);
        }
        break;
    case T_CONN_DONE:
        k = conn_by_handle(t->handle);
        if (t->arg || !k) {
            if (t->dev >= 0)
                conn_complete(NULL, (uint8_t)(t->arg ? t->arg : 0x04), devs[t->dev].addr);
            if (k)
                k->used = 0;
            break;
        }
        k->up = 1;
        conn_complete(k, 0, devs[k->dev].addr);
        update_masks();
        logf_("bt-sim: %s connected (handle %u)", devs[k->dev].name, k->handle);
        break;
    case T_PAGE_FAIL:
        conn_complete(NULL, (uint8_t)t->arg, c.page_fail_addr);
        break;
    case T_ACCEPT_DONE:
        k = conn_by_handle(t->handle);
        if (!k)
            break;
        k->up = 1;
        conn_complete(k, 0, devs[k->dev].addr);
        update_masks();
        logf_("bt-sim: %s connected to us (handle %u)", devs[k->dev].name, k->handle);
        timer_add(200, T_REMOTE_AUTH, k->dev, k->handle, 0);
        k->hid_int = devs[k->dev].hid;
        break;
    case T_REMOTE_AUTH:                     /* remote device authenticates the link */
        k = conn_by_handle(t->handle);
        if (k && k->up && !k->auth)
            addr_event(0x17, k->dev);       /* our controller asks the host for the key */
        break;
    case T_NAME_DONE:
        memset(b, 0, sizeof(b));
        b[0] = 0;
        put_addr(b + 1, devs[t->dev].addr);
        memcpy(b + 7, devs[t->dev].name, strlen(devs[t->dev].name));
        evt(0x07, b, 255);
        break;
    case T_DISC_DONE:
        k = conn_by_handle(t->handle);
        if (k)
            disc_complete(k, (uint8_t)t->arg);
        break;
    case T_PASSKEY_TYPED:
        k = conn_by_handle(t->handle);
        if (k && k->pairing)
            pairing_done(k, 0);
        break;
    case T_ENC_DONE:
        k = conn_by_handle(t->handle);
        if (k && k->up)
            enc_change(k);
        if (k && k->up && k->le && k->dev == LE_KBD)
            sim_ble_encrypted(&ble);
        else if (k && k->up && k->hid_int)
            open_channel(k, 0x0011, 0);
        break;
    case T_LE_CONN_DONE:
        if (!c.le_connecting)
            break;
        c.le_connecting = 0;
        k = conn_new(t->dev, 1);
        memset(b, 0, 18);
        b[0] = k ? 0 : 0x09;
        put16(b + 1, k ? k->handle : 0);
        b[3] = 0;                           /* we are central */
        b[4] = devs[t->dev].le == 2;
        put_addr(b + 5, devs[t->dev].addr);
        if (k && t->dev == LE_KBD)
            sim_ble_link(&ble);
        put16(b + 11, 0x0028);
        put16(b + 13, 0);
        put16(b + 15, 0x01F4);
        b[17] = 0;
        if (k)
            k->up = 1;
        le_evt(0x01, b, 18);
        update_masks();
        break;
    case T_SCO_UP:
        memset(b, 0, 17);
        b[0] = (uint8_t)t->arg;
        if (!t->arg) {
            sco_handle = 0x0E00;
            sco_phase = 0;
            timer_add(10, T_SCO, 0, 0, 0);
        }
        put16(b + 1, sco_handle);
        put_addr(b + 3, devs[t->dev].addr);
        b[9] = 2;                           /* eSCO */
        b[10] = 6;
        b[16] = 2;                          /* CVSD */
        evt(0x2C, b, 17);
        break;
    case T_SCO:
        if (sco_handle) {
            sco_packet();
            timer_add(10, T_SCO, 0, 0, 0);
        }
        break;
    case T_LE_ADV:
        if (c.le_scan) {
            send_le_adv(t->dev);
            timer_add(250, T_LE_ADV, t->dev, 0, 0);
        }
        break;
    default:
        break;
    }
}

/* ---- public API --------------------------------------------------------------------- */
static void init_once(void)
{
    static int done;
    if (done)
        return;
    done = 1;
    static const uint8_t a[6] = { 0xB8, 0x27, 0xEB, 0xC2, 0x0B, 0x07 };
    memcpy(c.addr, a, 6);
    hfp.send = hfp_send;
    ble.send = ble_send;
    ble.rnd = rnd_bytes;
    ble.map = hid_desc;
    ble.map_len = sizeof(hid_desc);
    ble.io = IO_NO_IO;
    memcpy(ble.own, devs[LE_KBD].addr, 6);
    memcpy(ble.peer, a, 6);
    ble.own_type = 1;
    rnd_bytes(ble.irk, 16);
}

void bt_sim_reset(void)
{
    init_once();
    controller_reset();
    out_r = out_w = 0;
    in_len = 0;
    c.cod = 0;
    memset(c.name, 0, sizeof(c.name));
    strcpy(c.name, "BCM43430B0 26MHz");
    c.next_handle = 0x0001;
    pcm_r = pcm_w = 0;
    uint32_t pm = stats.paired_mask;
    memset(&stats, 0, sizeof(stats));
    stats.paired_mask = pm;
    update_masks();
}

void bt_sim_factory_reset(void)
{
    for (int i = 0; i < NDEV; i++) {
        devs[i].has_key = 0;
        memset(devs[i].key, 0, 16);
        devs[i].leds = 0;
    }
    ble.bonded = 0;
    ble.leds = 0;
    memset(ble.notify, 0, 2);
    bt_sim_reset();
}

void bt_sim_input(const uint8_t *h4, size_t n)
{
    init_once();
    for (size_t i = 0; i < n; i++) {
        if (in_len >= sizeof(inb)) {
            in_len = 0;                       /* garbage: resync */
        }
        inb[in_len++] = h4[i];
        uint8_t t = inb[0];
        if (t != 0x01 && t != 0x02 && t != 0x03) {
            in_len = 0;
            continue;
        }
        size_t need = t == 0x02 ? 5 : 4;
        if (in_len < need)
            continue;
        size_t total = t == 0x02 ? 5u + le16(inb + 3) : 4u + inb[3];
        if (total > sizeof(inb)) {
            in_len = 0;
            continue;
        }
        if (in_len < total)
            continue;
        if (t == 0x01)
            on_command(le16(inb + 1), inb + 4, inb[3]);
        else if (t == 0x02)
            on_acl(inb + 1, total - 1);
        else if (sco_handle && (le16(inb + 1) & 0x0FFF) == sco_handle)
            sco_tx += inb[3];
        in_len = 0;
    }
}

size_t bt_sim_output(uint8_t *out, size_t max)
{
    size_t n = out_w - out_r;
    if (n > max)
        n = max;
    for (size_t i = 0; i < n; i++)
        out[i] = outb[(out_r + i) % OUT_SZ];
    out_r += n;
    return n;
}

size_t bt_sim_pending(void) { return out_w - out_r; }

void bt_sim_tick(uint64_t now_ms)
{
    init_once();
    if (now_ms > now)
        now = now_ms;
    /* due timers, in deadline order */
    for (;;) {
        sim_timer_t *best = NULL;
        for (int i = 0; i < MAX_TIMERS; i++)
            if (timers[i].used && timers[i].due <= now && (!best || timers[i].due < best->due))
                best = &timers[i];
        if (!best)
            break;
        sim_timer_t t = *best;
        best->used = 0;
        run_timer(&t);
    }
    /* acknowledge received ACL packets */
    uint8_t b[1 + 4 * MAX_CONN];
    int nh = 0;
    for (int i = 0; i < MAX_CONN; i++)
        if (conns[i].used && conns[i].nocp) {
            put16(b + 1 + 4 * nh, conns[i].handle);
            put16(b + 3 + 4 * nh, (uint16_t)conns[i].nocp);
            conns[i].nocp = 0;
            nh++;
        }
    if (nh) {
        b[0] = (uint8_t)nh;
        evt(0x13, b, (uint8_t)(1 + 4 * nh));
    }
}

void bt_sim_set_logger(void (*fn)(const char *line)) { logger = fn; }
int bt_sim_device_count(void) { return NDEV; }
const char *bt_sim_device_name(int i) { return i >= 0 && i < NDEV ? devs[i].name : NULL; }

int bt_sim_remote_connect(const char *name)
{
    init_once();
    size_t nl = strlen(name);
    for (int d = 0; d < NDEV; d++) {
        if (strncmp(devs[d].name, name, nl) || (!devs[d].bredr && !devs[d].le))
            continue;
        if (!devs[d].bredr) {                    /* it advertises: does the host wait for it? */
            for (int i = 0; c.le_connecting == 100 && i < c.naccept; i++)
                if (!memcmp(c.accept[i], devs[d].addr, 6)) {
                    timer_add(50, T_LE_CONN_DONE, d, 0, 0);
                    return 0;
                }
            return -1;
        }
        if (!(c.scan_enable & 0x02) || conn_by_dev(d))
            return -1;
        sim_conn_t *k = conn_new(d, 0);
        if (!k)
            return -1;
        uint8_t b[10];
        put_addr(b, devs[d].addr);
        put24(b + 6, devs[d].cod);
        b[9] = 0x01;
        evt(0x04, b, 10);                    /* Connection Request */
        return 0;
    }
    return -1;
}

/* The headphones open the hands-free connection themselves, like most do after connecting. */
int bt_sim_hfp_connect(void)
{
    sim_conn_t *k = conn_by_dev(0);
    if (!k || !k->up || ch_by_psm(k, 0x0003, 0))
        return -1;
    hfp_out = 1;
    open_channel(k, 0x0003, 0);
    return 0;
}

int bt_sim_hfp_state(int *call, uint32_t *tx_bytes)
{
    *call = hfp.call;
    *tx_bytes = sco_tx;
    return hfp.errors;
}

static int dev_by_name(const char *name)
{
    for (int d = 0; d < NDEV; d++)
        if (!strncmp(devs[d].name, name, strlen(name)))
            return d;
    return -1;
}

int bt_sim_hid_report(const char *name, const uint8_t *rep, size_t n)
{
    int d = dev_by_name(name);
    sim_conn_t *k = d >= 0 ? conn_by_dev(d) : NULL;
    uint8_t b[32] = { 0xA1 };
    if (!k || !k->up || n > sizeof(b) - 1)
        return -1;
    if (d == LE_KBD)
        return sim_ble_report(&ble, rep, n);
    sim_ch_t *ch = ch_by_psm(k, 0x0013, 0);
    if (!ch || (ch->cfg & 3) != 3)
        return -1;
    memcpy(b + 1, rep, n);
    l2_send(k, ch->dcid, b, n + 1);
    return 0;
}

int bt_sim_hid_leds(const char *name)
{
    int d = dev_by_name(name);
    return d == LE_KBD ? ble.leds : d >= 0 ? devs[d].leds - 1 : -1;
}

int bt_sim_link_drop(const char *name, int reason)
{
    int d = dev_by_name(name);
    sim_conn_t *k = d >= 0 ? conn_by_dev(d) : NULL;
    if (!k || !k->up)
        return -1;
    disc_complete(k, (uint8_t)reason);
    return 0;
}

void bt_sim_le_mode(int passkey, int secure)
{
    init_once();
    devs[LE_KBD].io = ble.io = passkey ? IO_KEYBOARD_ONLY : IO_NO_IO;
    ble.want_sc = (uint8_t)secure;
}
void bt_sim_le_passkey(uint32_t pk) { sim_ble_passkey(&ble, pk); }
void bt_sim_set_ec(int (*keygen)(uint8_t *, uint8_t *), int (*dh)(const uint8_t *, const uint8_t *, uint8_t *))
{
    ble.ec_keygen = keygen;
    ble.ec_dh = dh;
}

static sim_conn_t *hp_conn(void)
{
    sim_conn_t *k = conn_by_dev(0);
    return k && k->up ? k : NULL;
}

int bt_sim_hp_setup(int start)
{
    sim_conn_t *k = hp_conn();
    if (!k || k->hp_int || k->avdtp_state)
        return -1;
    hp_start = start;
    k->hp_int = 1;
    open_channel(k, 0x0019, 0);
    return 0;
}

int bt_sim_hp_drop(void)
{
    sim_conn_t *k = hp_conn();
    if (!k)
        return -1;
    stats.a2dp_state = 0;
    disc_complete(k, 0x08);
    return 0;
}

int bt_sim_hp_key(int op)
{
    sim_conn_t *k = hp_conn();
    if (!k || !ch_by_psm(k, 0x0017, 0))
        return -1;
    uint8_t b[5] = { 0x00, 0x48, 0x7C, (uint8_t)op, 0 };
    avrcp_send(k, 5, 0, b, 5);
    b[3] |= 0x80;
    avrcp_send(k, 6, 0, b, 5);
    return 0;
}

int bt_sim_hp_volume(int v)
{
    sim_conn_t *k = hp_conn();
    hp_vol = v & 0x7F;
    if (!k || k->vol_label < 0)
        return -1;
    uint8_t r[2] = { 0x0D, (uint8_t)hp_vol };
    int label = k->vol_label;
    k->vol_label = -1;
    avrcp_vendor(k, (uint8_t)label, 1, 0x0D, 0x31, r, 2);
    return 0;
}

void bt_sim_hp_state(int *volume, int *status)
{
    sim_conn_t *k = hp_conn();
    *volume = hp_vol;
    *status = k ? k->status : -1;
}

void bt_sim_get_stats(bt_sim_stats_t *st)
{
    update_masks();
    *st = stats;
}

size_t bt_sim_audio_read(int16_t *pcm, size_t max_frames)
{
    size_t ch = stats.sbc_channels ? stats.sbc_channels : 2;
    size_t avail = (pcm_w - pcm_r) / ch;
    if (avail > max_frames)
        avail = max_frames;
    for (size_t i = 0; i < avail * ch; i++)
        pcm[i] = pcm_ring[pcm_r++ % PCM_RING];
    return avail;
}
