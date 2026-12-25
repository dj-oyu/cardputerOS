/* The microphone of Bluetooth headphones: Hands-Free Profile, we are the
 * "phone" (audio gateway).  Bluetooth music (A2DP) goes one way only, so the
 * microphone comes over a second profile: an RFCOMM connection to the
 * headphones' hands-free service, a few AT commands, and then a synchronous
 * (SCO / eSCO) link with speech at 8 kHz (CVSD on the air, the controller
 * converts it to 16-bit samples).  Headphones open the microphone only during
 * a call: they are told that one is active while we record.
 *
 * Everything starts with cz_mic_open() (drivers/audio/mic.c) and the
 * synchronous link ends with cz_mic_close(); the RFCOMM connection stays, idle,
 * as long as the headphones are connected.
 *
 * RFCOMM here carries one channel: ours to their service, or theirs to our
 * gateway (SDP record in sdp.c), whoever comes first.                       */
#include <stdio.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/audio_in.h>
#include <cz/services.h>
#include "bt_internal.h"

#define PSM_RFCOMM  0x0003
#define F_SABM 0x3F
#define F_UA   0x73
#define F_DM   0x1F
#define F_DISC 0x53
#define F_UIH  0xEF
#define F_UIHC 0xFF                    /* UIH with a credit byte */
#define MTU    127                     /* one length byte is enough */
#define RING   16384u                  /* samples: 2 s */
#define NO_HANDLE 0xFFFF

static struct {
    u8   addr[6];
    u8   channel;                      /* of addr, 0: not looked up; 0xFF: it has no hands-free service */
    bt_l2cap_chan_t *ch;
    bool init;                         /* we opened the multiplexer */
    volatile bool mux, pn, dlc, slc, refused;
    u8   dlci;
    u16  mtu;
    volatile int credits;              /* frames we may send */
    char q[320];                       /* lines waiting for a credit, each with its 0 */
    u16  qn;
    char line[160];
    u8   ll;
    volatile u16 sco;
    volatile int sco_status;           /* -1 pending, HCI status */
    i16  ring[RING];
    volatile u32 w, r;
    u32  lost;
    bool on;
} h = { .sco = NO_HANDLE };

/* ---- RFCOMM ---- */
static u8 fcs(const u8 *p, size_t n)
{
    u8 c = 0xFF;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++)
            c = (u8)(c & 1 ? c >> 1 ^ 0xE0 : c >> 1);
    }
    return (u8)(0xFF - c);
}

/* cr: 1 a command, 0 a response (the C/R bit depends on who opened the multiplexer); credits >= 0: a frame that also gives credits */
static int frame(u8 dlci, int cr, u8 ctrl, int credits, const void *d, size_t n)
{
    u8 b[4 + MTU + 1];
    size_t o = 0;
    if (n > MTU)
        return -CZ_EINVAL;
    b[o++] = (u8)(dlci << 2 | (!cr != h.init ? 2 : 0) | 1);
    b[o++] = credits >= 0 ? F_UIHC : ctrl;
    b[o++] = (u8)(n << 1 | 1);
    if (credits >= 0)
        b[o++] = (u8)credits;
    memcpy(b + o, d, n);
    o += n;
    b[o] = fcs(b, ctrl == F_UIH ? 2 : 3);
    return bt_l2cap_send(h.ch, b, o + 1);
}

static int mcc(u8 type, int cmd, const u8 *d, u8 n)          /* multiplexer command */
{
    u8 b[2 + 16] = { (u8)(type << 2 | (cmd ? 2 : 0) | 1), (u8)(n << 1 | 1) };
    memcpy(b + 2, d, n);
    return frame(0, 1, F_UIH, -1, b, n + 2u);
}

/* Result lines to the headphones: one frame each, kept until they give a credit. */
static void flush(void)
{
    while (h.dlc && h.qn && h.credits > 0) {
        u16 n = (u16)strlen(h.q) + 1u;
        char b[MTU + 1];
        int l = snprintf(b, sizeof(b), "\r\n%s\r\n", h.q);
        memmove(h.q, h.q + n, h.qn - n);
        h.qn = (u16)(h.qn - n);
        h.credits--;
        frame(h.dlci, 1, F_UIH, -1, b, (size_t)l);
    }
}

static void say(const char *s)
{
    size_t n = strlen(s) + 1;
    CZ_LOGD(BT_TAG, "hfp > %s", s);
    if (!h.dlc || n + 3 > h.mtu || h.qn + n > sizeof(h.q)) {
        CZ_LOGW(BT_TAG, "hfp: not sent");
        return;
    }
    memcpy(h.q + h.qn, s, n);
    h.qn = (u16)(h.qn + n);
    flush();
}

static bool starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

static void at_command(const char *s)
{
    CZ_LOGD(BT_TAG, "hfp < %s", s);
    if (starts(s, "AT+BRSF=")) {
        say("+BRSF: 0");                       /* no codec negotiation: CVSD */
    } else if (starts(s, "AT+CIND=?")) {
        say("+CIND: (\"service\",(0,1)),(\"call\",(0,1)),(\"callsetup\",(0-3)),(\"callheld\",(0-2))");
    } else if (starts(s, "AT+CIND?")) {
        say(h.on ? "+CIND: 1,1,0,0" : "+CIND: 1,0,0,0");
    } else if (starts(s, "AT+CHLD=?")) {
        say("+CHLD: (0,1,2)");
    } else if (starts(s, "AT+COPS?")) {
        say("+COPS: 0,0,\"CardputerOS\"");
    } else if (starts(s, "ATD") || starts(s, "AT+BLDN") || starts(s, "AT+BVRA") || starts(s, "AT+BINP")) {
        say("ERROR");                          /* there is no telephone */
        return;
    }
    say("OK");
    if (starts(s, "AT+CMER=")) {               /* the last step of the connection */
        h.slc = true;
        bt_os_wake();
    }
}

static void on_data(const u8 *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] == '\r') {
            h.line[h.ll] = 0;
            if (h.ll)
                at_command(h.line);
            h.ll = 0;
        } else if (p[i] >= ' ' && h.ll < sizeof(h.line) - 1) {
            h.line[h.ll++] = (char)p[i];
        }
    }
}

static void on_mcc(const u8 *p, size_t n)
{
    if (n < 2 || (size_t)(p[1] >> 1) + 2 > n)
        return;
    u8 type = p[0] >> 2, l = p[1] >> 1;
    bool cmd = p[0] & 2;
    const u8 *d = p + 2;
    if (type == 0x20 && l >= 8 && !cmd) {      /* PN answer: frame size, initial credits */
        h.mtu = CZ_MIN(bt_le16(d + 4), MTU);
        h.credits = (d[1] >> 4) == 0xE ? d[7] & 7 : 0;
        h.pn = true;
        bt_os_wake();
    } else if (type == 0x20 && l == 8) {       /* they ask */
        u8 r[8];
        memcpy(r, d, 8);
        h.mtu = CZ_MIN(bt_le16(d + 4), MTU);
        h.credits = (d[1] >> 4) == 0xF ? d[7] & 7 : 0;
        r[1] = (u8)((d[1] >> 4) == 0xF ? 0xE0 : 0);
        bt_put16(r + 4, h.mtu);
        r[7] = 7;
        mcc(0x20, 0, r, 8);
    } else if (cmd && l <= 16) {
        if (type == 0x38 || type == 0x24 || type == 0x14 || type == 0x08 || type == 0x28 || type == 0x18)
            mcc(type, 0, d, l);                /* modem status, port settings, line status, test, flow: agreed */
        else
            mcc(0x04, 0, p, 1);                /* not supported */
    }
}

static void rfcomm_recv(bt_l2cap_chan_t *c, const u8 *p, size_t n)
{
    if (n < 4)
        return;
    u8 dlci = p[0] >> 2, ctrl = p[1];
    size_t o = 3, l = p[2] >> 1;
    if (!(p[2] & 1)) {
        l |= (size_t)p[3] << 7;
        o = 4;
    }
    bool data = (ctrl & 0xEF) == F_UIH;
    if (ctrl == F_UIHC && dlci)
        l++;                                   /* the credit byte is not counted */
    if (o + l + 1 > n || fcs(p, data ? 2 : o) != p[o + l])
        return;
    if (ctrl == F_UA) {
        if (!dlci)
            h.mux = true;
        else
            h.dlc = true;
    } else if (ctrl == F_DM || ctrl == F_DISC) {
        if (ctrl == F_DISC)
            frame(dlci, 0, F_UA, -1, NULL, 0);
        h.refused = true;
        h.dlc = h.slc = false;
    } else if (ctrl == F_SABM) {
        bool ours = !h.init && (!dlci || dlci == BT_HFP_AG_CHANNEL << 1);
        frame(dlci, 0, ours ? F_UA : F_DM, -1, NULL, 0);
        if (ours && dlci) {
            const u8 msc[2] = { (u8)(dlci << 2 | 3), 0x8D };
            h.dlci = dlci;
            h.dlc = true;
            mcc(0x38, 1, msc, 2);
        }
    } else if (data && !dlci) {
        on_mcc(p + o, l);
    } else if (data && dlci == h.dlci) {
        if (ctrl == F_UIHC) {
            h.credits += p[o++];
            l--;
            flush();
        }
        if (l) {
            frame(h.dlci, 1, F_UIH, 1, NULL, 0);      /* it may send another */
            on_data(p + o, l);
        }
    }
    bt_os_wake();
}

static void rfcomm_closed(bt_l2cap_chan_t *c)
{
    h.ch = NULL;
    h.mux = h.pn = h.dlc = h.slc = false;
    h.sco = NO_HANDLE;
    bt_os_wake();
}

static bool rfcomm_accept(bt_l2cap_chan_t *c)
{
    if (h.ch || !bt_conn_encrypted(c->handle))
        return false;
    h.ch = c;
    h.init = false;
    h.mux = h.pn = h.dlc = h.slc = h.refused = false;
    h.ll = h.qn = 0;
    c->recv = rfcomm_recv;
    c->closed = rfcomm_closed;
    return true;
}

/* The hands-free service's RFCOMM channel: (UUID RFCOMM, uint8 channel) in the
 * protocol list of its SDP record. */
static int find_channel(u16 handle)
{
    u8 b[256];
    int n = bt_sdp_query(handle, 0x111E, 0x0004, b, sizeof(b));
    if (n < 0)
        return n;
    for (int i = 0; i + 5 <= n; i++)
        if (b[i] == 0x19 && b[i + 1] == 0 && b[i + 2] == 3 && b[i + 3] == 0x08 && b[i + 4] >= 1 && b[i + 4] <= 30)
            return b[i + 4];
    return -CZ_ENOENT;
}

static int slc_open(u16 handle)
{
    if (h.ch && !h.init && h.ch->handle == handle)          /* they are connecting */
        BT_WAIT(h.slc || h.refused || !h.ch, 5000);
    if (h.ch && h.slc && h.ch->handle == handle)
        return 0;
    if (h.ch)
        bt_l2cap_disconnect(h.ch, 1000);
    if (!h.channel) {
        int c = find_channel(handle);
        if (c == -CZ_ENOENT)
            h.channel = 0xFF;
        if (c < 0)
            return c == -CZ_ENOENT ? -CZ_ENODEV : c;
        h.channel = (u8)c;
    }
    h.refused = false;
    h.ll = h.qn = 0;
    h.init = true;
    h.dlci = (u8)(h.channel << 1);
    int r = bt_l2cap_open_priv(handle, PSM_RFCOMM, rfcomm_recv, rfcomm_closed, &h, &h.ch, 5000);
    if (r < 0)
        return r;
#define STEP(flag, ms) \
    if (BT_WAIT(h.flag || h.refused || !h.ch, ms) < 0 || !h.flag) goto fail
    frame(0, 1, F_SABM, -1, NULL, 0);
    STEP(mux, 5000);
    const u8 pn[8] = { h.dlci, 0xF0, 7, 0, MTU, 0, 0, 7 };
    mcc(0x20, 1, pn, 8);
    STEP(pn, 5000);
    frame(h.dlci, 1, F_SABM, -1, NULL, 0);
    STEP(dlc, 10000);
    const u8 msc[2] = { (u8)(h.dlci << 2 | 3), 0x8D };
    mcc(0x38, 1, msc, 2);
    STEP(slc, 10000);                          /* the headphones talk first */
    CZ_LOGI(BT_TAG, "hands-free service connected");
    return 0;
fail:
    CZ_LOGW(BT_TAG, "hands-free service: no answer (%s)", !h.mux ? "mux" : !h.pn ? "pn" : !h.dlc ? "channel" : "AT");
    if (h.ch)
        bt_l2cap_disconnect(h.ch, 1000);
    return -CZ_EIO;
}

/* ---- the synchronous link ---- */
void bt_hfp_on_sync(int status, u16 handle)
{
    h.sco = status ? NO_HANDLE : handle;
    h.sco_status = status;
}

bool bt_hfp_on_disconnect(u16 handle)
{
    if (handle != h.sco)
        return false;
    h.sco = NO_HANDLE;
    return true;
}

/* H4 SCO packet: handle + status, length, samples.  What we send paces the
 * link the other way: silence, as much as came. */
void bt_hfp_sco_rx(const u8 *p, size_t n)
{
    if (n < 4 || (bt_le16(p + 1) & 0x0FFF) != h.sco || (size_t)p[3] + 4 > n)
        return;
    u8 l = p[3], b[4 + 255] = { H4_SCO, (u8)h.sco, (u8)(h.sco >> 8), l };
    bt_sco_send(b, 4u + l);
    if (!h.on)
        return;
    for (u8 i = 0; i + 1 < l; i += 2) {
        if (h.w - h.r >= RING) {
            h.lost++;
            break;
        }
        h.ring[h.w % RING] = (i16)bt_le16(p + 4 + i);
        h.w++;
    }
}

static int sco_open(u16 handle)
{
    /* packet types (EDR bits mean "not this one"), latency, retransmission: S3, S1, plain SCO */
    static const struct { u16 types, latency; u8 retr; } mode[] = {
        { 0x0380, 0x000A, 1 }, { 0x03C8, 0x0007, 1 }, { 0x03C5, 0xFFFF, 0xFF } };
    /* Broadcom: samples over HCI, not over the PCM pins */
    static const u8 route[5] = { 0x01, 0x02, 0x00, 0x01, 0x01 };
    static const u8 voice[2] = { 0x60, 0x00 };           /* 16 bit linear, CVSD on the air */
    bt_hci_cmd(HCI_BCM_WRITE_SCO_PCM, route, 5, NULL, 0, 1000);
    bt_hci_cmd(HCI_WRITE_VOICE_SETTING, voice, 2, NULL, 0, 1000);
    int r = -CZ_EIO;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(mode) && bt_conn_alive(handle); i++) {
        u8 b[17];
        bt_put16(b, handle);
        bt_put32(b + 2, 8000);
        bt_put32(b + 6, 8000);
        bt_put16(b + 10, mode[i].latency);
        bt_put16(b + 12, 0x0060);
        b[14] = mode[i].retr;
        bt_put16(b + 15, mode[i].types);
        h.sco_status = -1;
        r = bt_hci_cmd(HCI_SETUP_SYNC_CONN, b, 17, NULL, 0, 2000);
        if (r < 0)
            continue;
        r = BT_WAIT(h.sco_status >= 0, 6000);
        if (r < 0)
            break;                             /* the controller hangs: the other types would not help */
        if (h.sco_status == 0)
            return 0;
        r = bt_hci_err(h.sco_status);
    }
    return r;
}

/* ---- the microphone source ---- */
/* The CYW43439 of the Cardputer Zero (LMP 2310) stops answering at every
 * synchronous connection, and Bluetooth with it, unless it runs patch 0071
 * (HW run 42): not offered with the older one, unless bt.mic = 1. */
static bool sco_works(void)
{
    cz_bt_info_t i;
    bool bad = cz_bt_info(&i) == 0 && i.lmp_subversion == 0x2310 && !strstr(i.firmware, "-0071");
    return cz_setting_get_int("bt.mic", !bad);
}

static bool mic_available(void)
{
    u8 a[6];
    if (!sco_works() || !bt_a2dp_addr(a))
        return false;
    return memcmp(a, h.addr, 6) || h.channel != 0xFF;
}

static int mic_start(void)
{
    u8 a[6];
    if (bt_hci_in_rx() || !sco_works() || !bt_a2dp_addr(a))
        return -CZ_ENODEV;
    bt_os_lock();
    if (memcmp(a, h.addr, 6)) {
        memcpy(h.addr, a, 6);
        h.channel = 0;
    }
    u16 handle = bt_handle_of_addr(a);
    int r = handle == 0xFFFF ? -CZ_ENOTCONN : slc_open(handle);
    if (r == 0) {
        h.w = h.r = h.lost = 0;
        h.on = true;
        say("+CIEV: 3,2");                     /* a call: they switch the microphone on */
        say("+CIEV: 2,1");
        say("+CIEV: 3,0");
        bt_a2dp_hold(true);
        r = sco_open(handle);
        if (r < 0) {
            h.on = false;
            bt_a2dp_hold(false);
            if (h.slc)
                say("+CIEV: 2,0");
            CZ_LOGW(BT_TAG, "no voice link to the headphones: %d", r);
        }
    }
    bt_os_unlock();
    return r < 0 ? r : 8000;
}

static int mic_read(i16 *buf, size_t n, int timeout_ms)
{
    int r = BT_WAIT(h.w != h.r || h.sco == NO_HANDLE, timeout_ms < 0 ? 60000 : timeout_ms);
    if (h.w == h.r)
        return r < 0 ? 0 : -CZ_ENOTCONN;
    size_t k = 0;
    while (k < n && h.r != h.w)
        buf[k++] = h.ring[h.r++ % RING];
    return (int)k;
}

static void mic_stop(void)
{
    bt_os_lock();
    h.on = false;
    if (h.sco != NO_HANDLE) {
        u8 b[3];
        bt_put16(b, h.sco);
        b[2] = HCI_ST_REMOTE_USER_TERM;
        if (bt_hci_cmd(HCI_DISCONNECT, b, 3, NULL, 0, 2000) >= 0)
            BT_WAIT(h.sco == NO_HANDLE, 2000);
        h.sco = NO_HANDLE;
    }
    if (h.slc)
        say("+CIEV: 2,0");
    bt_a2dp_hold(false);
    bt_os_unlock();
    if (h.lost)
        CZ_LOGW(BT_TAG, "bluetooth microphone: %u packets lost", (unsigned)h.lost);
}

void bt_hfp_init(void)
{
    static const cz_mic_ops_t ops = { "bluetooth", mic_available, mic_start, mic_read, mic_stop };
    cz_mic_set_bluetooth(&ops);
    bt_l2cap_register_psm(PSM_RFCOMM, rfcomm_accept);
}
