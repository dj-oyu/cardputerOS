/* AVRCP over AVCTP with the A2DP headphones, both roles on one channel:
 *  - target: their buttons (PASS THROUGH) drive the player, and they are told
 *    when playback starts, stops or changes track, so that one button can
 *    toggle;
 *  - controller: absolute volume.  Once the headphones accept it, they set the
 *    level (the stream goes out at full scale) and report their own volume
 *    keys; until then, and without it, the volume stays a software gain.
 * Everything runs in the RX thread or in bt_avrcp_housekeeping(); a volume set
 * by the headphones is applied by bt_os_volume() in a thread, because the
 * audio core may hold its lock while a writer waits for HCI credits.        */
#include <string.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include "bt_internal.h"

#define PID_AVRCP 0x110E
enum { CT_CONTROL = 0x0, CT_STATUS = 0x1, CT_NOTIFY = 0x3, RSP_NOT_IMPL = 0x8, RSP_ACCEPTED = 0x9,
       RSP_REJECTED = 0xA, RSP_STABLE = 0xC, RSP_CHANGED = 0xD, RSP_INTERIM = 0xF };
enum { OP_VENDOR = 0x00, OP_UNIT_INFO = 0x30, OP_SUBUNIT_INFO = 0x31, OP_PASS = 0x7C };
enum { PDU_GET_CAPS = 0x10, PDU_GET_ATTRS = 0x20, PDU_PLAY_STATUS = 0x30, PDU_REGISTER = 0x31, PDU_SET_VOLUME = 0x50 };
enum { EV_STATUS = 0x01, EV_TRACK = 0x02, EV_VOLUME = 0x0D };
#define PANEL 0x48                    /* AV/C subunit: panel, id 0 */

static struct {
    bt_l2cap_chan_t *ch;
    u8   label;                       /* of our commands */
    bool asked;                       /* registered for their volume */
    volatile bool absvol;             /* they accepted absolute volume */
    int  remote_vol;                  /* 0..127, -1 unknown */
    int  want;                        /* our volume in percent */
    bool reg_status, reg_track;       /* they wait for a change */
    u8   lb_status, lb_track;
    int  status, track;               /* as last told */
    u64  next_poll;
} av;

static int to_pct(int v) { return (v * 100 + 63) / 127; }
static int to_abs(int pct) { return (pct * 127 + 50) / 100; }
static void put_be16(u8 *p, u32 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void put_be32(u8 *p, u32 v) { put_be16(p, v >> 16); put_be16(p + 2, v); }

static int send_avc(u8 label, bool rsp, const u8 *avc, size_t n)
{
    u8 b[320];
    if (!av.ch || n + 3 > sizeof(b))
        return -CZ_ENOTCONN;
    b[0] = (u8)(label << 4 | (rsp ? 2 : 0));
    put_be16(b + 1, PID_AVRCP);
    memcpy(b + 3, avc, n);
    return bt_l2cap_send(av.ch, b, n + 3);
}

static int send_vendor(u8 label, bool rsp, u8 ctype, u8 pdu, const u8 *d, size_t n)
{
    u8 b[300] = { ctype, PANEL, OP_VENDOR, 0x00, 0x19, 0x58, pdu, 0 };
    if (n + 10 > sizeof(b))
        return -CZ_EINVAL;
    put_be16(b + 8, (u32)n);
    memcpy(b + 10, d, n);
    return send_avc(label, rsp, b, n + 10);
}

static u8 next_label(void) { return av.label = (u8)((av.label + 1) & 0x0F); }

/* ============================ volume (we control) ============================ */
static void ask_volume(void)
{
    u8 d[5] = { EV_VOLUME };
    av.asked = true;
    send_vendor(next_label(), false, CT_NOTIFY, PDU_REGISTER, d, 5);
}

static void send_volume(int pct)
{
    u8 v = (u8)to_abs(pct);
    if (send_vendor(next_label(), false, CT_CONTROL, PDU_SET_VOLUME, &v, 1) >= 0)
        av.remote_vol = v;
}

/* The user's volume.  True: the headphones apply it, send full scale. */
bool bt_avrcp_set_volume(int pct)
{
    av.want = CZ_CLAMP(pct, 0, 100);
    if (!av.ch || !av.absvol)
        return false;
    if (av.remote_vol < 0 || to_pct(av.remote_vol) != av.want)
        send_volume(av.want);
    return true;
}

bool bt_avrcp_volume_linked(void) { return av.ch && av.absvol; }

static void on_response(u8 ctype, const u8 *p, size_t n)
{
    if (n < 10 || p[2] != OP_VENDOR)
        return;
    u8 pdu = p[6];
    const u8 *d = p + 10;
    size_t dn = n - 10;
    if (pdu == PDU_REGISTER && dn >= 2 && d[0] == EV_VOLUME) {
        int v = d[1] & 0x7F;
        av.remote_vol = v;
        if (ctype == RSP_INTERIM) {
            if (!av.absvol)
                send_volume(av.want);          /* our level, not theirs: no surprise */
        } else if (ctype == RSP_CHANGED) {
            /* their keys; a step below 4 % is only our value rounded */
            int pct = to_pct(v), diff = pct - av.want;
            if (av.absvol && (diff > 3 || diff < -3 || (v == 0 && av.want))) {
                av.want = pct;
                bt_os_volume(pct);
            }
            ask_volume();
        }
    } else if (pdu == PDU_SET_VOLUME && ctype == RSP_ACCEPTED && !av.absvol) {
        av.absvol = true;
        CZ_LOGI(BT_TAG, "volume linked with the headphones (%d%%)", av.want);
        bt_a2dp_volume_refresh();
    } else if (pdu == PDU_SET_VOLUME && ctype != RSP_ACCEPTED && av.absvol) {
        av.absvol = false;
        bt_a2dp_volume_refresh();
    }
}

/* ============================ buttons, status (they control) ================= */
static bool pass_key(u8 op, bool pressed)
{
    int k;
    switch (op) {
    case 0x44: k = BT_MEDIA_PLAY; break;
    case 0x45: k = BT_MEDIA_STOP; break;
    case 0x46: k = BT_MEDIA_PAUSE; break;
    case 0x4B: k = BT_MEDIA_NEXT; break;
    case 0x4C: k = BT_MEDIA_PREV; break;
    default: return false;
    }
    if (pressed) {
        CZ_LOGD(BT_TAG, "headphone button 0x%02x", op);
        bt_os_media(k);
    }
    return true;
}

static int status_now(int *track)
{
    bt_media_status_t st = { 0 };
    bt_os_media_status(&st);
    if (track)
        *track = st.state ? st.track : -1;
    return st.state;                           /* 0 stopped, 1 playing, 2 paused: AVRCP's own */
}

static void send_event(u8 label, u8 ctype, u8 ev)
{
    u8 d[9] = { ev };
    size_t n = 2;
    if (ev == EV_STATUS) {
        d[1] = (u8)(av.status = status_now(NULL));
    } else {
        status_now(&av.track);
        if (av.track < 0)
            memset(d + 1, 0xFF, 8);            /* no track selected */
        else
            put_be32(d + 5, 0);                /* one is; browsing is not supported */
        n = 9;
    }
    send_vendor(label, true, ctype, PDU_REGISTER, d, n);
}

static void vendor_command(u8 label, u8 ctype, const u8 *p, size_t n)
{
    if (n < 10)
        return;
    u8 pdu = p[6];
    const u8 *d = p + 10;
    size_t dn = CZ_MIN(n - 10, (size_t)(p[8] << 8 | p[9]));
    u8 r[260];
    if (pdu == PDU_GET_CAPS && dn >= 1 && d[0] == 2) {
        const u8 c[] = { 2, 1, 0x00, 0x19, 0x58 };
        send_vendor(label, true, RSP_STABLE, pdu, c, sizeof(c));
    } else if (pdu == PDU_GET_CAPS && dn >= 1 && d[0] == 3) {
        const u8 c[] = { 3, 2, EV_STATUS, EV_TRACK };
        send_vendor(label, true, RSP_STABLE, pdu, c, sizeof(c));
    } else if (pdu == PDU_PLAY_STATUS) {
        bt_media_status_t st = { 0 };
        bt_os_media_status(&st);
        put_be32(r, st.duration_ms);
        put_be32(r + 4, st.position_ms);
        r[8] = (u8)st.state;
        send_vendor(label, true, RSP_STABLE, pdu, r, 9);
    } else if (pdu == PDU_REGISTER && dn >= 1 && ctype == CT_NOTIFY && (d[0] == EV_STATUS || d[0] == EV_TRACK)) {
        send_event(label, RSP_INTERIM, d[0]);
        if (d[0] == EV_STATUS) {
            av.reg_status = true;
            av.lb_status = label;
        } else {
            av.reg_track = true;
            av.lb_track = label;
        }
    } else if (pdu == PDU_GET_ATTRS && dn >= 9) {
        bt_media_status_t st = { 0 };
        bt_os_media_status(&st);
        const char *text[4] = { NULL, st.title, st.artist, st.album };
        size_t o = 1;
        r[0] = 0;
        for (u32 id = 1; id <= 3; id++) {
            bool want = d[8] == 0;             /* 0 = all attributes */
            for (size_t i = 0; i < d[8] && 9 + 4 * i + 4 <= dn; i++)
                want |= d[9 + 4 * i + 3] == id && !d[9 + 4 * i + 2];
            size_t l = text[id] ? CZ_MIN(strlen(text[id]), (size_t)72) : 0;
            while (l && text[id][l] && (text[id][l] & 0xC0) == 0x80)
                l--;                           /* do not cut inside a UTF-8 character */
            if (!want)
                continue;
            put_be32(r + o, id);
            put_be16(r + o + 4, 106);          /* UTF-8 */
            put_be16(r + o + 6, (u32)l);
            if (l)
                memcpy(r + o + 8, text[id], l);
            o += 8 + l;
            r[0]++;
        }
        send_vendor(label, true, RSP_STABLE, pdu, r, o);
    } else {
        r[0] = 0x00;                           /* invalid command */
        send_vendor(label, true, RSP_REJECTED, pdu, r, 1);
    }
}

static void on_command(u8 label, const u8 *p, size_t n)
{
    u8 r[8];
    switch (p[2]) {
    case OP_UNIT_INFO: {
        const u8 u[] = { RSP_STABLE, 0xFF, OP_UNIT_INFO, 0x07, PANEL, 0x00, 0x19, 0x58 };
        send_avc(label, true, u, sizeof(u));
        break;
    }
    case OP_SUBUNIT_INFO: {
        const u8 u[] = { RSP_STABLE, 0xFF, OP_SUBUNIT_INFO, 0x07, PANEL, 0xFF, 0xFF, 0xFF };
        send_avc(label, true, u, sizeof(u));
        break;
    }
    case OP_PASS:
        if (n < 5)
            break;
        r[0] = pass_key(p[3] & 0x7F, !(p[3] & 0x80)) ? RSP_ACCEPTED : RSP_NOT_IMPL;
        r[1] = p[1];
        r[2] = OP_PASS;
        r[3] = p[3];
        r[4] = 0;
        send_avc(label, true, r, 5);
        break;
    case OP_VENDOR:
        vendor_command(label, p[0] & 0x0F, p, n);
        break;
    default:
        r[0] = RSP_NOT_IMPL;
        r[1] = p[1];
        r[2] = p[2];
        send_avc(label, true, r, 3);
        break;
    }
}

static void av_recv(bt_l2cap_chan_t *c, const u8 *p, size_t n)
{
    if (c != av.ch || n < 6 || ((p[0] >> 2) & 3) != 0)      /* fragments: not needed */
        return;
    u8 label = p[0] >> 4;
    bool rsp = p[0] & 2;
    if ((p[1] << 8 | p[2]) != PID_AVRCP) {
        if (!rsp) {
            u8 e[3] = { (u8)(label << 4 | 3), p[1], p[2] };  /* invalid profile */
            bt_l2cap_send(c, e, 3);
        }
        return;
    }
    if (rsp)
        on_response(p[3] & 0x0F, p + 3, n - 3);
    else
        on_command(label, p + 3, n - 3);
}

/* ============================ channel ======================================= */
static void av_closed(bt_l2cap_chan_t *c)
{
    if (c != av.ch)
        return;
    av.ch = NULL;
    av.asked = av.reg_status = av.reg_track = false;
    if (av.absvol) {
        av.absvol = false;
        bt_a2dp_volume_refresh();              /* back to the software gain */
    }
}

static void attach(bt_l2cap_chan_t *c)
{
    av.ch = c;
    av.asked = av.absvol = av.reg_status = av.reg_track = false;
    av.remote_vol = -1;
}

static bool av_accept(bt_l2cap_chan_t *c)
{
    if (av.ch || !bt_conn_encrypted(c->handle))
        return false;
    c->recv = av_recv;
    c->closed = av_closed;
    attach(c);
    return true;
}

/* Thread context, after the audio stream is up. */
void bt_avrcp_start(u16 handle)
{
    if (av.ch)
        return;
    bt_l2cap_chan_t *c = NULL;
    int r = bt_l2cap_open(handle, L2CAP_PSM_AVCTP, av_recv, av_closed, &c, 2000);
    if (r < 0) {
        if (!av.ch)
            CZ_LOGI(BT_TAG, "no remote control channel (%d)", r);
        return;
    }
    if (av.ch)
        bt_l2cap_disconnect(c, 500);           /* they opened one meanwhile */
    else
        attach(c);
}

/* RX thread, after every packet / 500 ms. */
void bt_avrcp_housekeeping(void)
{
    if (!av.ch || av.ch->state != L2CAP_ST_OPEN)
        return;
    /* only once the audio core has given us its volume */
    if (!av.asked && bt_a2dp_routed() && cz_setting_get_int("bt.absvol", 1))
        ask_volume();
    u64 now = bt_os_ms();
    if ((!av.reg_status && !av.reg_track) || now < av.next_poll)
        return;
    av.next_poll = now + 200;
    int track, st = status_now(&track);
    if (av.reg_status && st != av.status) {
        av.reg_status = false;
        send_event(av.lb_status, RSP_CHANGED, EV_STATUS);
    }
    if (av.reg_track && track != av.track) {
        av.reg_track = false;
        send_event(av.lb_track, RSP_CHANGED, EV_TRACK);
    }
}

void bt_avrcp_init(void)
{
    memset(&av, 0, sizeof(av));
    av.remote_vol = -1;
    av.want = 50;
    bt_l2cap_register_psm(L2CAP_PSM_AVCTP, av_accept);
}
