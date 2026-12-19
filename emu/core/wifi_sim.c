/* Simulated WiFi radio behind the PV wifi mailbox (struct czpv_wifi).
 *
 * Access points:
 *   CardputerNet  WPA2  password "cardputer"   -48 dBm  ch 6
 *   CafeFree      open                         -63 dBm  ch 11
 *   Neighbor-5G   WPA2  password "neighbor5g"  -84 dBm  ch 36 (weak)
 * Commands complete asynchronously (realistic delays); done_seq = cmd_seq
 * when finished.  CONNECTED raises czpv_net.link_up (frames then flow through
 * libslirp), DISCONNECT/failed connect lowers it.
 * czemu_wifi_set_ap() takes an AP off the air (and back): it disappears from
 * scans, connects to it fail with -CZ_ENOENT, and a station associated with
 * it loses the link (state CONNECTED -> IDLE, link_up 0). */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

/* error codes from include/cz/types.h (kept local: host build) */
#define E_NOENT 2
#define E_INVAL 22
#define E_NOSYS 38
#define E_AUTH 201

struct sim_ap {
    const char *ssid;
    uint8_t bssid[6];
    int8_t rssi;
    uint8_t channel;
    uint8_t security;
    const char *pass;
};

static const struct sim_ap aps[] = {
    {"CardputerNet", {0x02, 0x43, 0x5a, 0xa0, 0x00, 0x01}, -48, 6, CZPV_SEC_WPA2, "cardputer"},
    {"CafeFree", {0x02, 0x43, 0x5a, 0xa0, 0x00, 0x02}, -63, 11, CZPV_SEC_OPEN, NULL},
    {"Neighbor-5G", {0x02, 0x43, 0x5a, 0xa0, 0x00, 0x03}, -84, 36, CZPV_SEC_WPA2, "neighbor5g"},
};
#define NAPS ((int)(sizeof(aps) / sizeof(aps[0])))

enum { OP_NONE, OP_SCAN, OP_CONNECT };

struct czemu_wifi {
    volatile struct czpv_wifi *w;
    volatile struct czpv_net *net;
    uint32_t seen_seq;
    int op;                 /* pending asynchronous op */
    uint32_t op_seq;
    uint64_t op_done_ms;
    int op_status;
    int op_ap;              /* CONNECT target (-1 none) */
    uint32_t state_after;   /* SCAN: state to restore */
    int cur_ap;             /* associated AP or -1 */
    uint64_t next_rssi_ms;
    unsigned rnd;
    int down[8];            /* AP off the air (applied in poll) */
    int req[8];             /* pending set_ap request: 0 none, 1 up, 2 down (atomic) */
};

static int jitter(czemu_wifi_t *s, int span)
{
    s->rnd = s->rnd * 1103515245u + 12345u;
    return (int)((s->rnd >> 16) % (unsigned)(2 * span + 1)) - span;
}

czemu_wifi_t *czemu_wifi_new(volatile struct czpv_wifi *w, volatile struct czpv_net *net)
{
    czemu_wifi_t *s = calloc(1, sizeof(*s));
    s->w = w;
    s->net = net;
    s->rnd = 0xC2u;
    czemu_wifi_reset(s, 0);
    return s;
}

void czemu_wifi_free(czemu_wifi_t *s) { free(s); }

void czemu_wifi_reset(czemu_wifi_t *s, int link_up)
{
    volatile struct czpv_wifi *w = s->w;
    s->op = OP_NONE;
    s->cur_ap = -1;
    s->seen_seq = RD32(&w->cmd_seq);
    WR32(&w->done_seq, s->seen_seq);
    WR32(&w->status, 0);
    WR32(&w->state, CZPV_WIFI_IDLE);
    WR32(&w->rssi, 0);
    WR32(&w->scan_count, 0);
    WR32(&s->net->link_up, link_up ? 1 : 0);
}

static int ap_index(const char *name)
{
    for (int i = 0; i < NAPS; i++)
        if (!strcmp(name, aps[i].ssid))
            return i;
    return -1;
}

static int find_ap(const volatile char *ssid)
{
    char name[33];
    for (int i = 0; i < 32; i++)
        name[i] = ssid[i];
    name[32] = 0;
    return ap_index(name);
}

int czemu_wifi_set_ap(czemu_wifi_t *s, const char *ssid, int up)
{
    int i = ssid ? ap_index(ssid) : -1;
    if (i < 0)
        return -1;
    __atomic_store_n(&s->req[i], up ? 1 : 2, __ATOMIC_RELEASE);
    return 0;
}

const char *czemu_wifi_ap_name(int i) { return i >= 0 && i < NAPS ? aps[i].ssid : NULL; }

/* apply pending set_ap requests (service thread) */
static void apply_ap_requests(czemu_wifi_t *s)
{
    for (int i = 0; i < NAPS; i++) {
        int r = __atomic_exchange_n(&s->req[i], 0, __ATOMIC_ACQ_REL);
        if (!r)
            continue;
        s->down[i] = r == 2;
        if (s->down[i] && s->cur_ap == i) {     /* beacon loss: station drops off */
            s->cur_ap = -1;
            WR32(&s->net->link_up, 0);
            WR32(&s->w->rssi, 0);
            if (s->op == OP_SCAN)
                s->state_after = CZPV_WIFI_IDLE;
            else
                WR32(&s->w->state, CZPV_WIFI_IDLE);
        }
    }
}

static void fill_scan(czemu_wifi_t *s)
{
    volatile struct czpv_wifi *w = s->w;
    int n = 0;
    for (int i = 0; i < NAPS && n < CZPV_WIFI_MAX_SCAN; i++) {
        if (s->down[i])
            continue;
        volatile struct czpv_wifi_ap *a = &w->scan[n++];
        memset((void *)a, 0, sizeof(*a));
        size_t l = strlen(aps[i].ssid);
        for (size_t k = 0; k < l && k < 32; k++)
            a->ssid[k] = aps[i].ssid[k];
        for (int k = 0; k < 6; k++)
            a->bssid[k] = aps[i].bssid[k];
        a->rssi = (int8_t)(aps[i].rssi + jitter(s, 3));
        a->channel = aps[i].channel;
        a->security = aps[i].security;
    }
    CZEMU_BARRIER();
    WR32(&w->scan_count, (uint32_t)n);
}

static void finish(czemu_wifi_t *s, uint32_t seq, int status)
{
    WR32(&s->w->status, (uint32_t)status);
    CZEMU_BARRIER();
    WR32(&s->w->done_seq, seq);
}

static void start_cmd(czemu_wifi_t *s, uint32_t seq, uint64_t now)
{
    volatile struct czpv_wifi *w = s->w;
    uint32_t cmd = RD32(&w->cmd);
    switch (cmd) {
    case CZPV_WIFI_CMD_SCAN:
        s->state_after = s->cur_ap >= 0 ? CZPV_WIFI_CONNECTED : CZPV_WIFI_IDLE;
        if (s->cur_ap < 0)
            WR32(&w->state, CZPV_WIFI_SCANNING);
        s->op = OP_SCAN;
        s->op_seq = seq;
        s->op_done_ms = now + 400;
        s->op_status = 0;
        break;
    case CZPV_WIFI_CMD_CONNECT: {
        int ap = find_ap(w->ssid);
        char pass[65];
        for (int i = 0; i < 64; i++)
            pass[i] = w->pass[i];
        pass[64] = 0;
        if (s->cur_ap >= 0) {           /* leave the current network first */
            WR32(&s->net->link_up, 0);
            s->cur_ap = -1;
        }
        WR32(&w->state, CZPV_WIFI_CONNECTING);
        WR32(&w->rssi, 0);
        s->op = OP_CONNECT;
        s->op_seq = seq;
        s->op_ap = ap;
        if (ap < 0 || s->down[ap]) {
            s->op_status = -E_NOENT;               /* SSID not found / AP off the air */
            s->op_done_ms = now + 1500;
        } else if (aps[ap].security != CZPV_SEC_OPEN && strcmp(pass, aps[ap].pass)) {
            s->op_status = -E_AUTH;                /* 4-way handshake fails */
            s->op_done_ms = now + 900;
        } else {
            s->op_status = 0;
            s->op_done_ms = now + (aps[ap].rssi < -80 ? 1200 : 600);
        }
        break;
    }
    case CZPV_WIFI_CMD_DISCONNECT:
        s->op = OP_NONE;
        s->cur_ap = -1;
        WR32(&s->net->link_up, 0);
        WR32(&w->state, CZPV_WIFI_IDLE);
        WR32(&w->rssi, 0);
        finish(s, seq, 0);
        break;
    case CZPV_WIFI_CMD_POWERSAVE:
        finish(s, seq, RD32(&w->powersave) <= 1 ? 0 : -E_INVAL);
        break;
    case CZPV_WIFI_CMD_NONE:
        finish(s, seq, 0);
        break;
    default:
        finish(s, seq, -E_NOSYS);
        break;
    }
}

void czemu_wifi_poll(czemu_wifi_t *s, uint64_t now)
{
    volatile struct czpv_wifi *w = s->w;
    apply_ap_requests(s);
    uint32_t seq = RD32(&w->cmd_seq);
    if (seq != s->seen_seq) {
        CZEMU_BARRIER();
        s->seen_seq = seq;
        if (s->op == OP_CONNECT) {       /* superseded: abort pending connect */
            WR32(&w->state, CZPV_WIFI_IDLE);
            s->op = OP_NONE;
        } else if (s->op == OP_SCAN) {
            fill_scan(s);
            WR32(&w->state, s->state_after);
            s->op = OP_NONE;
        }
        start_cmd(s, seq, now);
    }
    if (s->op != OP_NONE && now >= s->op_done_ms) {
        if (s->op == OP_SCAN) {
            fill_scan(s);
            WR32(&w->state, s->state_after);
        } else if (s->op == OP_CONNECT) {
            if (s->op_status == 0 && s->down[s->op_ap])
                s->op_status = -E_NOENT;           /* AP went away while associating */
            if (s->op_status == 0) {
                s->cur_ap = s->op_ap;
                fill_scan(s);        /* BSS cache: lets the guest look up channel/security */
                WR32(&w->rssi, (uint32_t)(aps[s->cur_ap].rssi + jitter(s, 2)));
                WR32(&w->state, CZPV_WIFI_CONNECTED);
                WR32(&s->net->link_up, 1);
                s->next_rssi_ms = now + 2000;
            } else {
                WR32(&w->state, CZPV_WIFI_FAILED);
            }
        }
        int st = s->op_status;
        s->op = OP_NONE;
        finish(s, s->op_seq, st);
    }
    if (s->cur_ap >= 0 && now >= s->next_rssi_ms) {
        WR32(&w->rssi, (uint32_t)(aps[s->cur_ap].rssi + jitter(s, 2)));
        s->next_rssi_ms = now + 2000;
    }
}
