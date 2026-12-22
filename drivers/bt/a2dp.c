/* A2DP source: AVDTP signalling (we initiate as INT, and answer as ACP when the
 * headphones set the stream up themselves), SBC or AAC frames in RTP media packets on
 * the AVDTP transport channel, and an audio sink (cz_audio_ops_t) that the
 * audio core routes its output to while the stream is up (cz_audio_set_sink,
 * drivers/audio), so the player, beeps and every other audio user play to the
 * headphones without knowing about Bluetooth.  Routing changes requested from
 * the RX thread (link loss, remote START/CLOSE) run in a short-lived thread:
 * the audio core may hold its lock while a writer waits for HCI credits.
 *
 * Power: after 2 s without audio the stream is SUSPENDed (no media packets,
 * the radio idles) and resumed with START on the next write. */
#include <stdio.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/audio_drv.h>
#include <cz/audio_util.h>
#include <cz/aac_enc.h>
#include <cz/services.h>
#include "bt_internal.h"
#include "sbc.h"

enum { AV_DISCOVER = 0x01, AV_GET_CAPS = 0x02, AV_SET_CONFIG = 0x03, AV_GET_CONFIG = 0x04,
       AV_RECONFIG = 0x05, AV_OPEN = 0x06, AV_START = 0x07, AV_CLOSE = 0x08, AV_SUSPEND = 0x09,
       AV_ABORT = 0x0A, AV_SECURITY = 0x0B, AV_GET_ALL_CAPS = 0x0C, AV_DELAY_REPORT = 0x0D };
enum { MSG_CMD = 0, MSG_GEN_REJECT = 1, MSG_ACCEPT = 2, MSG_REJECT = 3 };
enum { ST_IDLE = 0, ST_CONFIGURED = 1, ST_OPEN = 2, ST_STREAMING = 3 };

#define LOCAL_SEID      1         /* SBC */
#define LOCAL_SEID_AAC  2
#define CODEC_SBC       0x00      /* media codec types of A2DP */
#define CODEC_AAC       0x02
#define AAC_BITRATE     256000    /* the most we send */
#define AAC_HEAD        8         /* room for the LATM header and the length */
#define SIG_TIMEOUT_MS  3000
#define PACE_AHEAD_MS   120       /* audio queued in the headphones before we sleep */
#define SUSPEND_IDLE_MS 2000
#define SBC_SAMPLES     128       /* 16 blocks x 8 subbands */

/* our SEP capabilities: SBC, 44.1/48 kHz, all channel modes, all block lengths,
 * 8 subbands, both allocations, bitpool 2..53 */
static const u8 our_caps[] = { 0x01, 0x00, 0x07, 0x06, 0x00, 0x00, 0x3F, 0xF7, 2, 53 };
/* the second one: MPEG-2/4 AAC LC, 44.1/48 kHz, 1 or 2 channels, variable rate up to AAC_BITRATE */
static const u8 our_aac[] = { 0x01, 0x00, 0x07, 0x08, 0x00, 0x02, 0xC0, 0x01, 0x8C,
                              0x80 | (AAC_BITRATE >> 16), (AAC_BITRATE >> 8) & 0xFF, AAC_BITRATE & 0xFF };

static struct {
    u16  handle;
    u8   addr[6];
    bt_l2cap_chan_t *sig, *media;
    volatile int state;
    u8   rseid;
    u8   label;
    volatile bool rsp_ready;
    u8   rsp_type, rsp_sig;
    u8   rsp[96];
    int  rsp_len;
    u8   codec;                   /* CODEC_* */
    u8   cfg[6];                  /* its codec information: 4 bytes for SBC, 6 for AAC */
    bt_sbc_t sbc;
    cz_aac_enc_t *aac;
    u32  aac_rate;
    int  aac_ch, aac_max;         /* channels, longest frame in bytes */
    int  frame;                   /* samples per channel in a codec frame */
    /* audio sink */
    volatile bool sink_want;      /* routing requested */
    bool sink_on;                 /* routing applied */
    volatile bool sink_worker;    /* a "bt-sink" thread is applying it */
    bool opened;
    volatile bool hold, writing;  /* bt_a2dp_hold(); a thread is in bt_aud_write() */
    u32  in_rate;
    int  in_ch;
    u32  frac, step;              /* 16.16 linear resampler */
    i16  prev_s[2];
    int  gain_q16;
    int  vol;                     /* percent, as the audio core set it */
    i16  pcm[CZ_AAC_ENC_FRAME * 2];
    int  pcm_n;
    u8   pkt[1024];
    int  pkt_len, pkt_frames, max_frames;
    u16  seq;
    u32  ts;
    u64  t0, sent;                /* pacing: stream start, samples sent */
    u64  idle_since;
    u32  packets;
    u32  underruns;               /* the link fell behind real time, since boot */
} a2;

static u32 out_rate(void) { return a2.codec == CODEC_AAC ? a2.aac_rate : bt_sbc_rate(&a2.sbc); }
static int out_channels(void) { return a2.codec == CODEC_AAC ? a2.aac_ch : bt_sbc_channels(&a2.sbc); }

/* ============================ signalling ===================================== */
static int sig_send(u8 label, u8 type, u8 sig, const u8 *d, size_t n)
{
    u8 b[64];
    if (!a2.sig || n + 2 > sizeof(b))
        return -CZ_ENOTCONN;
    b[0] = (u8)(label << 4 | type);
    b[1] = sig;
    if (n)
        memcpy(b + 2, d, n);
    return bt_l2cap_send(a2.sig, b, n + 2);
}

static int av_cmd(u8 sig, const u8 *d, size_t n)
{
    a2.label = (u8)((a2.label + 1) & 0x0F);
    a2.rsp_ready = false;
    int r = sig_send(a2.label, MSG_CMD, sig, d, n);
    if (r < 0)
        return r;
    r = BT_WAIT(a2.rsp_ready || !a2.sig, SIG_TIMEOUT_MS);
    if (!a2.sig)
        return -CZ_ENOTCONN;
    if (r < 0) {
        CZ_LOGW(BT_TAG, "avdtp signal %u: no response", sig);
        return r;
    }
    if (a2.rsp_type != MSG_ACCEPT) {
        CZ_LOGW(BT_TAG, "avdtp signal %u rejected (error 0x%02x)", sig,
                a2.rsp_len > 0 ? a2.rsp[a2.rsp_len - 1] : 0);
        return -CZ_EPROTO;
    }
    return a2.rsp_len;
}

static void set_backend(bool on);
static int setup_encoder(void);
static void stream_reset(void);

/* The media codec capability of `type`: its codec information, or NULL. */
static const u8 *find_codec(const u8 *caps, size_t n, u8 type)
{
    const u8 *found = NULL;
    size_t o = 0;
    while (o + 2 <= n) {
        u8 cat = caps[o], l = caps[o + 1];
        if (o + 2u + l > n)
            break;
        if (cat == 0x07 && l >= (type == CODEC_AAC ? 8 : 6) && caps[o + 2] >> 4 == 0 && caps[o + 3] == type)
            found = caps + o + 4;
        o += 2u + l;
    }
    return found;
}

static bool aac_rate_ok(const u8 *c) { return (c[1] == 0x01 && !(c[2] & 0xF0)) || (c[1] == 0 && (c[2] & 0xF0) == 0x80); }

/* A configuration the headphones chose for one of our endpoints. */
static bool parse_config(u8 seid, const u8 *caps, size_t n)
{
    u8 type = seid == LOCAL_SEID_AAC ? CODEC_AAC : CODEC_SBC;
    const u8 *c = find_codec(caps, n, type);
    if (!c || (type == CODEC_AAC && !((c[0] == 0x80 || c[0] == 0x40) && aac_rate_ok(c) &&
                                     ((c[2] & 0x0C) == 0x04 || (c[2] & 0x0C) == 0x08))))
        return false;
    a2.codec = type;
    memcpy(a2.cfg, c, type == CODEC_AAC ? 6 : 4);
    return true;
}

/* Setting bt.codec: "auto" (AAC when the headphones have it) or "sbc". */
static bool use_aac(void) { return strcmp(cz_setting_get("bt.codec", "auto"), "sbc") != 0; }

/* Remote (headphones) commands: we are ACP for our two source endpoints. */
static void acp_command(u8 label, u8 sig, const u8 *p, size_t n)
{
    u8 r[16];
    switch (sig) {
    case AV_DISCOVER:
        r[0] = (u8)(LOCAL_SEID << 2 | (a2.state != ST_IDLE ? 2 : 0));
        r[1] = 0x00;                         /* audio, TSEP = source */
        r[2] = (u8)(LOCAL_SEID_AAC << 2 | (r[0] & 2));
        r[3] = 0x00;
        sig_send(label, MSG_ACCEPT, sig, r, use_aac() ? 4 : 2);
        break;
    case AV_GET_CAPS:
    case AV_GET_ALL_CAPS:
        if (n && p[0] >> 2 == LOCAL_SEID_AAC)
            sig_send(label, MSG_ACCEPT, sig, our_aac, sizeof(our_aac));
        else
            sig_send(label, MSG_ACCEPT, sig, our_caps, sizeof(our_caps));
        break;
    case AV_SET_CONFIG:
        if (n < 2 || a2.state != ST_IDLE) {
            r[0] = 0x00;
            r[1] = 0x13;                     /* SEP in use */
            sig_send(label, MSG_REJECT, sig, r, 2);
            break;
        }
        if (!parse_config(p[0] >> 2, p + 2, n - 2)) {
            r[0] = 0x07;
            r[1] = 0x29;                     /* unsupported configuration */
            sig_send(label, MSG_REJECT, sig, r, 2);
            break;
        }
        a2.rseid = p[1] >> 2;
        a2.state = ST_CONFIGURED;
        sig_send(label, MSG_ACCEPT, sig, NULL, 0);
        break;
    case AV_GET_CONFIG: {
        u8 k = a2.codec == CODEC_AAC ? 6 : 4, c[12] = { 0x01, 0x00, 0x07, (u8)(k + 2), 0x00, a2.codec };
        memcpy(c + 6, a2.cfg, k);
        sig_send(label, MSG_ACCEPT, sig, c, 6u + k);
        break;
    }
    case AV_OPEN:
        a2.state = ST_OPEN;                  /* the remote opens the media channel next */
        sig_send(label, MSG_ACCEPT, sig, NULL, 0);
        break;
    case AV_START:
        sig_send(label, MSG_ACCEPT, sig, NULL, 0);
        if (a2.media) {
            if (!a2.sink_want) {             /* they set the stream up, not we */
                if (setup_encoder() < 0)
                    break;
                stream_reset();
                a2.idle_since = bt_os_ms();
            }
            a2.state = ST_STREAMING;
            set_backend(true);
        }
        break;
    case AV_SUSPEND:
        if (a2.state == ST_STREAMING)
            a2.state = ST_OPEN;
        sig_send(label, MSG_ACCEPT, sig, NULL, 0);
        break;
    case AV_CLOSE:
    case AV_ABORT:
        a2.state = ST_IDLE;
        sig_send(label, MSG_ACCEPT, sig, NULL, 0);
        break;
    case AV_DELAY_REPORT:
        sig_send(label, MSG_ACCEPT, sig, NULL, 0);
        break;
    default:
        sig_send(label, MSG_GEN_REJECT, sig, NULL, 0);
        break;
    }
}

static void sig_recv(bt_l2cap_chan_t *c, const u8 *p, size_t n)
{
    (void)c;
    if (n < 2 || ((p[0] >> 2) & 3) != 0)    /* fragmented signalling not supported */
        return;
    u8 label = p[0] >> 4, type = p[0] & 3, sig = p[1] & 0x3F;
    if (type == MSG_CMD) {
        acp_command(label, sig, p + 2, n - 2);
        return;
    }
    if (label != a2.label || a2.rsp_ready)
        return;
    a2.rsp_type = type;
    a2.rsp_sig = sig;
    a2.rsp_len = (int)CZ_MIN(n - 2, sizeof(a2.rsp));
    memcpy(a2.rsp, p + 2, (size_t)a2.rsp_len);
    a2.rsp_ready = true;
    bt_os_wake();
}

static void media_closed(bt_l2cap_chan_t *c)
{
    (void)c;
    a2.media = NULL;
    if (a2.state >= ST_OPEN)
        a2.state = ST_IDLE;
    set_backend(false);
}

static void sig_closed(bt_l2cap_chan_t *c)
{
    (void)c;
    a2.sig = NULL;
    a2.state = ST_IDLE;
    a2.rsp_ready = true;
    bt_os_wake();
    set_backend(false);
}

static bool avdtp_accept(bt_l2cap_chan_t *c)
{
    if (!a2.sig) {
        a2.sig = c;
        a2.handle = c->handle;
        bt_addr_of_handle(c->handle, a2.addr);
        c->recv = sig_recv;
        c->closed = sig_closed;
        a2.state = ST_IDLE;
        return true;
    }
    if (!a2.media && c->handle == a2.handle && a2.state == ST_OPEN) {
        a2.media = c;
        c->recv = NULL;
        c->closed = media_closed;
        return true;
    }
    return false;
}

/* ============================ audio backend ================================== */
static void stream_reset(void)
{
    a2.pcm_n = 0;
    a2.pkt_len = 0;
    a2.pkt_frames = 0;
    a2.t0 = 0;
    a2.sent = 0;
    a2.frac = 0;
    a2.prev_s[0] = a2.prev_s[1] = 0;
    if (a2.aac)
        cz_aac_enc_reset(a2.aac);
}

static void pkt_begin(void)
{
    u8 *h = a2.pkt;
    h[0] = 0x80;                             /* RTP v2 */
    h[1] = 0x60;                             /* payload type 96 */
    h[2] = (u8)(a2.seq >> 8); h[3] = (u8)a2.seq;
    h[4] = (u8)(a2.ts >> 24); h[5] = (u8)(a2.ts >> 16); h[6] = (u8)(a2.ts >> 8); h[7] = (u8)a2.ts;
    h[8] = 0; h[9] = 0; h[10] = 0; h[11] = 1;   /* SSRC */
    h[12] = 0;                               /* SBC payload header: frame count */
    a2.pkt_len = a2.codec == CODEC_AAC ? 12 : 13;
    a2.pkt_frames = 0;
}

/* ms of audio sent ahead of real time; negative: the headphones ran dry */
static i64 lead_ms(void)
{
    return (i64)(a2.sent * 1000u / out_rate()) - (i64)(bt_os_ms() - a2.t0);
}

static void pace(void)
{
    u32 rate = out_rate();
    u64 now = bt_os_ms();
    if (!a2.t0)
        a2.t0 = now;
    u64 sent_ms = a2.sent * 1000u / rate;
    i64 ahead = lead_ms();
    if (ahead < -300) {                      /* writer stalled (pause): restart the clock */
        a2.t0 = now - sent_ms;
        ahead = 0;
    }
    if (ahead > PACE_AHEAD_MS)
        bt_os_sleep((u32)(ahead - PACE_AHEAD_MS + 20));
}

static int resume(void);

static int pkt_send(void)
{
    if (a2.hold)
        a2.pkt_len = a2.pkt_frames = 0;
    if (!a2.pkt_frames)
        return 0;
    if (a2.state == ST_OPEN && resume() < 0)
        return -CZ_EIO;
    bt_l2cap_chan_t *m = a2.media;
    if (a2.state != ST_STREAMING || !m)
        return -CZ_ENOTCONN;
    if (a2.codec == CODEC_SBC)
        a2.pkt[12] = (u8)a2.pkt_frames;
    else
        a2.pkt[1] |= 0x80;                   /* marker: a whole AudioMuxElement */
    /* In time before the send, late after it: the link did not take the audio
     * fast enough.  (Late before it is a writer that paused, no underrun.) */
    bool in_time = a2.t0 && lead_ms() >= 0;
    int r = bt_l2cap_send(m, a2.pkt, (size_t)a2.pkt_len);
    if (in_time && lead_ms() < 0)
        a2.underruns++;
    a2.seq++;
    a2.ts += (u32)a2.pkt_frames * a2.frame;
    a2.sent += (u64)a2.pkt_frames * a2.frame;
    a2.packets++;
    a2.pkt_len = 0;
    a2.pkt_frames = 0;
    pace();
    return r;
}

/* One raw AAC block as a LATM AudioMuxElement (RFC 3016 / 14496-3 1.7.3) that
 * carries its configuration.  The 45 configuration bits leave the rest
 * shifted by 5 bits. */
static int latm(u8 *o, const u8 *raw, int n)
{
    /* useSameStreamMux 0, audioMuxVersion 0, allStreamsSameTimeFraming 1, numSubFrames 0 (6),
     * numProgram 0 (4), numLayer 0 (3), AudioSpecificConfig (16), frameLengthType 0 (3),
     * latmBufferFullness 0xFF (8), otherDataPresent 0, crcCheckPresent 0 */
    u32 asc = 2u << 11 | (a2.aac_rate == 48000 ? 3u : 4u) << 7 | (u32)a2.aac_ch << 3;
    u64 h = 1ull << 42 | (u64)asc << 13 | 0xFFu << 2;
    for (int i = 0; i < 5; i++)
        o[i] = (u8)(h >> (37 - 8 * i));
    int k = 5;
    u8 carry = (u8)((h & 0x1F) << 3);        /* 5 bits wait for 3 more */
#define PUT(v) do { u8 v_ = (v); o[k++] = (u8)(carry | v_ >> 5); carry = (u8)(v_ << 3); } while (0)
    int l = n;
    for (; l >= 255; l -= 255)
        PUT(255);
    PUT((u8)l);
    for (int i = 0; i < n; i++)
        PUT(raw[i]);
#undef PUT
    o[k++] = carry;
    return k;
}

static int encode(u8 *out)
{
    if (a2.codec == CODEC_SBC)
        return bt_sbc_encode(&a2.sbc, a2.pcm, out);
    if (!a2.aac)
        return 0;
    /* the raw block goes to the end of the packet buffer; latm() moves it down */
    u8 *raw = a2.pkt + sizeof(a2.pkt) - a2.aac_max;
    int n = cz_aac_enc_frame(a2.aac, a2.pcm, raw, (size_t)a2.aac_max);
    return latm(out, raw, n);
}

static void frame_done(void)
{
    if (!a2.pkt_len)
        pkt_begin();
    a2.pkt_len += encode(a2.pkt + a2.pkt_len);
    a2.pkt_frames++;
    a2.pcm_n = 0;
    if (a2.pkt_frames >= a2.max_frames)
        pkt_send();
}

static void push_frame(i16 l, i16 r)
{
    int och = out_channels();
    if (a2.gain_q16 != 65536) {
        l = (i16)(((i32)l * a2.gain_q16) >> 16);
        r = (i16)(((i32)r * a2.gain_q16) >> 16);
    }
    if (och == 1) {
        a2.pcm[a2.pcm_n] = (i16)(((i32)l + r) / 2);
    } else {
        a2.pcm[2 * a2.pcm_n] = l;
        a2.pcm[2 * a2.pcm_n + 1] = r;
    }
    if (++a2.pcm_n == a2.frame)
        frame_done();
}

static int bt_aud_open(u32 rate, int ch)
{
    a2.in_rate = rate ? rate : 44100;
    a2.in_ch = ch == 1 ? 1 : 2;
    if (a2.state < ST_OPEN)
        return -CZ_ENOTCONN;
    a2.step = (u32)(((u64)a2.in_rate << 16) / out_rate());
    a2.opened = true;
    a2.idle_since = 0;
    stream_reset();
    return a2.state == ST_OPEN && !a2.hold ? resume() : 0;
}

static int bt_aud_write(const i16 *f, size_t n)
{
    if (a2.state < ST_OPEN || a2.hold) {
        /* the microphone has the link; or: stream lost, the audio core is about to be switched back to the
         * local output: swallow the audio in real time instead of failing */
        bt_os_sleep((u32)((u64)n * 1000u / (a2.in_rate ? a2.in_rate : 44100)));
        return (int)n;
    }
    if (!a2.opened) {
        int r = bt_aud_open(a2.in_rate ? a2.in_rate : 44100, a2.in_ch ? a2.in_ch : 2);
        if (r < 0)
            return r;
    }
    a2.idle_since = 0;
    a2.writing = true;
    bool same = a2.step == 0x10000;
    for (size_t i = 0; i < n; i++) {
        i16 l = f[i * a2.in_ch], r = a2.in_ch == 2 ? f[i * 2 + 1] : l;
        if (same) {
            push_frame(l, r);
            continue;
        }
        while (a2.frac < 0x10000) {          /* linear interpolation prev -> cur */
            i32 t = (i32)(a2.frac >> 1);     /* 0..32767 */
            push_frame((i16)(a2.prev_s[0] + (((i32)(l - a2.prev_s[0]) * t) >> 15)),
                       (i16)(a2.prev_s[1] + (((i32)(r - a2.prev_s[1]) * t) >> 15)));
            a2.frac += a2.step;
        }
        a2.frac -= 0x10000;
        a2.prev_s[0] = l;
        a2.prev_s[1] = r;
    }
    a2.writing = false;
    if (a2.hold)
        bt_os_wake();
    return (int)n;
}

static size_t bt_aud_queued(void)
{
    if (!a2.t0 || !a2.in_rate || a2.state != ST_STREAMING)
        return 0;
    u32 rate = out_rate();
    i64 ahead = (i64)(a2.sent * 1000u / rate) - (i64)(bt_os_ms() - a2.t0);
    return ahead > 0 ? (size_t)((u64)ahead * a2.in_rate / 1000u) : 0;
}

static void bt_aud_close(void)
{
    while (a2.pcm_n)                         /* pad the last frame with silence */
        push_frame(0, 0);
    if (a2.codec == CODEC_AAC && a2.state >= ST_OPEN && a2.sent)
        for (int i = 0; i < CZ_AAC_ENC_DELAY; i++)
            push_frame(0, 0);                /* the end is still in the encoder */
    pkt_send();
    a2.opened = false;
    a2.idle_since = bt_os_ms();              /* suspended after SUSPEND_IDLE_MS */
}

static void bt_aud_set_volume(int pct)
{
    /* the headphones' own volume when they take it (AVRCP), else a software
     * gain on the same curve as the codec */
    a2.vol = CZ_CLAMP(pct, 0, 100);
    a2.gain_q16 = bt_avrcp_set_volume(a2.vol) ? 65536 : (int)cz_audio_volume_gain_q16(a2.vol);
}

void bt_a2dp_volume_refresh(void)
{
    if (a2.sink_on)
        bt_aud_set_volume(a2.vol);
}

bool bt_a2dp_routed(void) { return a2.sink_on && cz_bt_audio_active(); }
bool cz_bt_audio_volume_linked(void) { return cz_bt_audio_active() && bt_avrcp_volume_linked(); }

static bool bt_aud_headphones(void) { return true; }
static u32  bt_aud_underruns(void) { return a2.underruns; }

static const cz_audio_ops_t bt_audio_ops = {
    .name = "bt-a2dp",
    .open = bt_aud_open,
    .write = bt_aud_write,
    .queued = bt_aud_queued,
    .close = bt_aud_close,
    .set_volume = bt_aud_set_volume,
    .headphones = bt_aud_headphones,
    .underruns = bt_aud_underruns,
};

static void sink_apply(void)
{
    while (a2.sink_on != a2.sink_want) {
        bool on = a2.sink_want;
        if (on)
            a2.gain_q16 = 65536;
        int r = cz_audio_set_sink(on ? &bt_audio_ops : NULL);
        if (r < 0)
            CZ_LOGW(BT_TAG, "audio routing failed: %d", r);
        a2.sink_on = on;
        if (r < 0)
            continue;
        if (on && a2.codec == CODEC_AAC)
            CZ_LOGI(BT_TAG, "audio output -> bluetooth (AAC %u Hz %s, up to %u kbit/s)", (unsigned)a2.aac_rate,
                    a2.aac_ch == 1 ? "mono" : "stereo",
                    (unsigned)((u32)a2.aac_max * 8u * a2.aac_rate / CZ_AAC_ENC_FRAME / 1000u));
        else if (on)
            CZ_LOGI(BT_TAG, "audio output -> bluetooth (SBC %u Hz %s bitpool %d, %d frames/packet)",
                    (unsigned)out_rate(), a2.sbc.mode == SBC_MODE_JOINT ? "joint" :
                    a2.sbc.mode == SBC_MODE_STEREO ? "stereo" :
                    a2.sbc.mode == SBC_MODE_MONO ? "mono" : "dual", a2.sbc.bitpool, a2.max_frames);
        else
            CZ_LOGI(BT_TAG, "audio output -> local");
    }
}

static void sink_thread(void *arg)
{
    (void)arg;
    do {
        a2.sink_worker = true;
        sink_apply();
        a2.sink_worker = false;
    } while (a2.sink_on != a2.sink_want);
}

static void set_backend(bool on)
{
    if (on == a2.sink_want)
        return;
    a2.sink_want = on;
    if (!on)
        a2.opened = false;
    bt_notify(CZ_BT_EV_AUDIO, a2.addr);
    if (!bt_hci_in_rx())
        sink_apply();
    else if (!a2.sink_worker) {
        a2.sink_worker = true;
        if (bt_os_thread("bt-sink", sink_thread, NULL) < 0) {
            a2.sink_worker = false;
            sink_apply();                    /* host tests: single threaded */
        }
    }
}

/* ============================ stream setup (INT) ============================== */
static int setup_encoder(void)
{
    size_t mtu = a2.media ? a2.media->rmtu : 672;
    if (mtu > sizeof(a2.pkt))
        mtu = sizeof(a2.pkt);
    cz_aac_enc_free(a2.aac);
    a2.aac = NULL;
    if (a2.codec == CODEC_AAC) {
        a2.aac_rate = a2.cfg[1] ? 44100 : 48000;
        a2.aac_ch = (a2.cfg[2] & 0x0C) == 0x08 ? 1 : 2;
        u32 bps = (u32)(a2.cfg[3] & 0x7F) << 16 | (u32)a2.cfg[4] << 8 | a2.cfg[5];
        bps = bps ? CZ_MIN(bps, AAC_BITRATE) : AAC_BITRATE;
        if (a2.aac_ch == 1)
            bps = CZ_MIN(bps, AAC_BITRATE / 2);
        /* a frame has to fit one packet */
        a2.aac_max = (int)CZ_MIN(bps / 8 * CZ_AAC_ENC_FRAME / a2.aac_rate, (u32)mtu - 12 - AAC_HEAD - 4);
        a2.frame = CZ_AAC_ENC_FRAME;
        a2.max_frames = 1;
        a2.aac = cz_aac_enc_new(a2.aac_rate, a2.aac_ch, a2.aac_max);
        return a2.aac ? 0 : -CZ_ENOMEM;
    }
    a2.frame = SBC_SAMPLES;
    u8 c0 = a2.cfg[0], c1 = a2.cfg[1];
    int freq = c0 & 0x80 ? SBC_FREQ_16K : c0 & 0x40 ? SBC_FREQ_32K : c0 & 0x20 ? SBC_FREQ_44K1 : SBC_FREQ_48K;
    int mode = c0 & 0x08 ? SBC_MODE_MONO : c0 & 0x04 ? SBC_MODE_DUAL : c0 & 0x02 ? SBC_MODE_STEREO : SBC_MODE_JOINT;
    int blocks = c1 & 0x80 ? 4 : c1 & 0x40 ? 8 : c1 & 0x20 ? 12 : 16;
    int alloc = c1 & 0x01 ? SBC_ALLOC_LOUDNESS : SBC_ALLOC_SNR;
    int bitpool = a2.cfg[3];
    bt_sbc_init(&a2.sbc, freq, mode, blocks, alloc, bitpool);
    size_t fl = bt_sbc_frame_len(&a2.sbc);
    a2.max_frames = (int)CZ_CLAMP((mtu - 13) / fl, 1, 15);
    return 0;
}

static int choose_aac(const u8 *caps, size_t n)
{
    const u8 *c = find_codec(caps, n, CODEC_AAC);
    if (!c || !(c[0] & 0xC0) || !(c[1] & 0x01 || c[2] & 0x80) || !(c[2] & 0x0C))
        return -CZ_ENOSYS;
    u32 bps = (u32)(c[3] & 0x7F) << 16 | (u32)c[4] << 8 | c[5];
    if (bps && bps < 128000)
        return -CZ_ENOSYS;                   /* SBC sounds better */
    bps = bps ? CZ_MIN(bps, AAC_BITRATE) : AAC_BITRATE;
    a2.cfg[0] = c[0] & 0x80 ? 0x80 : 0x40;   /* MPEG-2 AAC LC is the mandatory one */
    a2.cfg[1] = c[1] & 0x01;
    a2.cfg[2] = (u8)((c[1] & 0x01 ? 0 : 0x80) | (c[2] & 0x04 ? 0x04 : 0x08));
    a2.cfg[3] = (u8)((c[3] & 0x80) | bps >> 16);
    a2.cfg[4] = (u8)(bps >> 8);
    a2.cfg[5] = (u8)bps;
    a2.codec = CODEC_AAC;
    return 0;
}

static int choose_config(const u8 *caps, size_t n)
{
    const u8 *sbc = find_codec(caps, n, CODEC_SBC);
    if (!sbc || !(sbc[1] & 0x04))
        return -CZ_ENOSYS;                   /* no SBC with 8 subbands */
    u8 f = sbc[0] & 0x20 ? 0x20 : sbc[0] & 0x10 ? 0x10 : sbc[0] & 0x40 ? 0x40 : 0x80;
    u8 m = sbc[0] & 0x01 ? 0x01 : sbc[0] & 0x02 ? 0x02 : sbc[0] & 0x04 ? 0x04 : 0x08;
    u8 b = sbc[1] & 0x10 ? 0x10 : sbc[1] & 0x20 ? 0x20 : sbc[1] & 0x40 ? 0x40 : 0x80;
    u8 al = sbc[1] & 0x01 ? 0x01 : 0x02;
    int maxbp = (f == 0x10 ? 51 : 53);       /* "high quality" A2DP recommendation */
    if (m == 0x08 || m == 0x04)
        maxbp = 31;                          /* per channel */
    maxbp = CZ_MIN(maxbp, sbc[3]);
    int minbp = CZ_MAX(2, sbc[2]);
    if (maxbp < minbp)
        return -CZ_ENOSYS;
    a2.cfg[0] = (u8)(f | m);
    a2.cfg[1] = (u8)(b | 0x04 | al);
    a2.cfg[2] = (u8)minbp;
    a2.cfg[3] = (u8)maxbp;
    a2.codec = CODEC_SBC;
    return 0;
}

static int resume(void)
{
    int r = av_cmd(AV_START, (u8[]){ (u8)(a2.rseid << 2) }, 1);
    if (r < 0)
        return r;
    a2.state = ST_STREAMING;
    a2.t0 = 0;
    a2.sent = 0;
    return 0;
}

static void teardown(void)
{
    set_backend(false);
    if (a2.state >= ST_CONFIGURED && a2.sig)
        av_cmd(AV_CLOSE, (u8[]){ (u8)(a2.rseid << 2) }, 1);
    if (a2.media)
        bt_l2cap_disconnect(a2.media, 1000);
    if (a2.sig)
        bt_l2cap_disconnect(a2.sig, 1000);
    a2.media = NULL;
    a2.sig = NULL;
    a2.state = ST_IDLE;
}

static int audio_connect(const u8 addr[6], bool may_pair)
{
    int r;
    bt_os_lock();
    bool same = a2.sig && !memcmp(a2.addr, addr, 6);
    if (same && a2.state != ST_IDLE)         /* maybe they are setting it up right now */
        BT_WAIT(cz_bt_audio_active() || !a2.sig || a2.state == ST_IDLE, 3000);
    if (same && cz_bt_audio_active()) {
        r = 0;
        if (!a2.sink_want) {                 /* they set it up; starting it is up to us: */
            r = setup_encoder();             /* the first write does (pkt_send) */
            stream_reset();
            if (r == 0)
                set_backend(true);
        }
        goto out;
    }
    if (a2.sig && (!same || a2.state != ST_IDLE))
        teardown();
    cz_bt_devinfo_t di;
    bool paired = cz_bt_device_info(addr, &di) == 0 && di.d.paired;
    if (!paired && !may_pair) {
        r = -CZ_ENOENT;
        goto out;
    }
    r = paired ? cz_bt_connect(addr, 15000) : cz_bt_pair(addr, 30000);
    if (r == -CZ_EAUTH && paired && may_pair)
        r = cz_bt_pair(addr, 30000);         /* the headphones forgot us */
    if (r < 0)
        goto out;
    u16 h = bt_handle_of_addr(addr);
    if (h == 0xFFFF) {
        r = -CZ_ENOTCONN;
        goto out;
    }
    memcpy(a2.addr, addr, 6);
    a2.handle = h;
    bt_l2cap_chan_t *c = NULL;
    if (!a2.sig) {
        r = bt_l2cap_connect(h, L2CAP_PSM_AVDTP, &c, 5000);
        if (r < 0)
            goto out;
        a2.sig = c;
        c->recv = sig_recv;
        c->closed = sig_closed;
    }
    a2.state = ST_IDLE;
    /* discover the sink SEP */
    r = av_cmd(AV_DISCOVER, NULL, 0);
    if (r < 0)
        goto fail;
    u8 seids[8];
    int nseid = 0;
    for (int i = 0; i + 1 < a2.rsp_len && nseid < (int)sizeof(seids); i += 2) {
        u8 seid = a2.rsp[i] >> 2, inuse = (a2.rsp[i] >> 1) & 1;
        u8 media = a2.rsp[i + 1] >> 4, tsep = (a2.rsp[i + 1] >> 3) & 1;
        if (!inuse && media == 0 && tsep == 1)
            seids[nseid++] = seid;
    }
    if (!nseid) {
        CZ_LOGW(BT_TAG, "no free audio sink endpoint");
        r = -CZ_ENOENT;
        goto fail;
    }
    /* AAC first, SBC (every sink has it) when there is none or it is refused */
    u8 q[1];
    r = -CZ_ENOSYS;
    for (int want = use_aac() ? CODEC_AAC : CODEC_SBC; want >= 0 && r < 0; want -= CODEC_AAC) {
        for (int i = 0; i < nseid && r < 0; i++) {
            q[0] = (u8)(seids[i] << 2);
            r = av_cmd(AV_GET_CAPS, q, 1);
            if (!a2.sig)
                goto fail;
            if (r < 0)
                continue;
            r = want == CODEC_AAC ? choose_aac(a2.rsp, (size_t)a2.rsp_len) : choose_config(a2.rsp, (size_t)a2.rsp_len);
            if (r < 0)
                continue;
            u8 k = want == CODEC_AAC ? 6 : 4;
            u8 sc[14] = { q[0], (u8)((want == CODEC_AAC ? LOCAL_SEID_AAC : LOCAL_SEID) << 2), 0x01, 0x00, 0x07,
                          (u8)(k + 2), 0x00, a2.codec };
            memcpy(sc + 8, a2.cfg, k);
            r = av_cmd(AV_SET_CONFIG, sc, 8u + k);
            if (!a2.sig)
                goto fail;
        }
    }
    if (r < 0) {
        CZ_LOGW(BT_TAG, "sink has no usable SBC configuration");
        goto fail;
    }
    a2.rseid = q[0] >> 2;
    a2.state = ST_CONFIGURED;
    r = av_cmd(AV_OPEN, q, 1);
    if (r < 0)
        goto fail;
    a2.state = ST_OPEN;
    r = bt_l2cap_connect(h, L2CAP_PSM_AVDTP, &c, 5000);
    if (r < 0)
        goto fail;
    a2.media = c;
    c->recv = NULL;
    c->closed = media_closed;
    r = setup_encoder();
    if (r < 0)
        goto fail;
    stream_reset();
    r = resume();
    if (r < 0)
        goto fail;
    set_backend(true);
    a2.idle_since = bt_os_ms();              /* suspend if nobody plays */
    r = 0;
    goto out;
fail:
    CZ_LOGW(BT_TAG, "A2DP setup failed: %d", r);
    teardown();
out:
    if (r == 0)
        bt_avrcp_start(a2.handle);
    bt_os_unlock();
    return r;
}

int bt_audio_connect_paired(const u8 addr[6]) { return audio_connect(addr, false); }

int cz_bt_audio_connect(const u8 addr[6])
{
    int r = audio_connect(addr, true);
    if (r == 0)
        bt_auto_remember(addr);
    return r;
}

int cz_bt_audio_disconnect(void)
{
    bt_auto_remember(NULL);
    bt_os_lock();
    if (a2.sig)
        teardown();
    bt_os_unlock();
    return 0;
}

bool bt_a2dp_addr(u8 addr[6])
{
    if (!cz_bt_audio_active())
        return false;
    memcpy(addr, a2.addr, 6);
    return true;
}

bool cz_bt_audio_active(void) { return a2.state >= ST_OPEN && a2.media != NULL; }

int cz_bt_audio_format(char *out, size_t n)
{
    if (!cz_bt_audio_active())
        return -CZ_ENOTCONN;
    u32 rate = out_rate();
    if (a2.codec == CODEC_AAC) {
        snprintf(out, n, "AAC %u.%u kHz %s, up to %u kbit/s", (unsigned)(rate / 1000), (unsigned)(rate % 1000 / 100),
                 a2.aac_ch == 1 ? "mono" : "stereo", (unsigned)((u32)a2.aac_max * 8u * rate / CZ_AAC_ENC_FRAME / 1000u));
        return 0;
    }
    snprintf(out, n, "SBC %u.%u kHz %s, bitpool %d", (unsigned)(rate / 1000), (unsigned)(rate % 1000 / 100),
             a2.sbc.mode == SBC_MODE_JOINT ? "joint" : a2.sbc.mode == SBC_MODE_STEREO ? "stereo" :
             a2.sbc.mode == SBC_MODE_MONO ? "mono" : "dual", a2.sbc.bitpool);
    return 0;
}

/* The headphones' microphone needs the link for itself, like a call: while held
 * the stream is suspended and what is played goes on unheard.  Not from the RX
 * thread, bt_os_lock() held. */
void bt_a2dp_hold(bool on)
{
    a2.hold = on;
    if (!on)
        return;
    BT_WAIT(!a2.writing, 1000);
    if (a2.state == ST_STREAMING && a2.sig) {
        a2.state = ST_OPEN;
        a2.idle_since = 0;
        av_cmd(AV_SUSPEND, (u8[]){ (u8)(a2.rseid << 2) }, 1);
    }
}

/* RX thread, after every packet / 500 ms: suspend an idle stream (battery). */
void bt_a2dp_housekeeping(void)
{
    if (a2.state == ST_STREAMING && !a2.opened && a2.idle_since &&
        bt_os_ms() - a2.idle_since > SUSPEND_IDLE_MS && a2.sig) {
        a2.label = (u8)((a2.label + 1) & 0x0F);
        a2.rsp_ready = true;                 /* nobody waits for this response */
        if (sig_send(a2.label, MSG_CMD, AV_SUSPEND, (u8[]){ (u8)(a2.rseid << 2) }, 1) >= 0) {
            a2.state = ST_OPEN;
            CZ_LOGD(BT_TAG, "a2dp idle: stream suspended");
        }
        a2.idle_since = 0;
    }
}

void bt_a2dp_conn_closed(u16 handle)
{
    if (a2.handle == handle && (a2.sig || a2.sink_want)) {
        a2.sig = NULL;
        a2.media = NULL;
        a2.state = ST_IDLE;
        a2.rsp_ready = true;
        set_backend(false);
    }
}

void bt_a2dp_init(void)
{
    memset(&a2, 0, sizeof(a2));
    a2.gain_q16 = 65536;
    bt_l2cap_register_psm(L2CAP_PSM_AVDTP, avdtp_accept);
    bt_avrcp_init();
    bt_sdp_init();
    bt_hid_init();
    bt_hfp_init();
}

u32 bt_a2dp_packets(void) { return a2.packets; }
