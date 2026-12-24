/* Host tests: SBC encoder and the A2DP source against the simulated headphones
 * (AVDTP sink + SBC decoder in emu/sim/bt).  Also provides the HAL audio
 * dispatch the A2DP backend switches (kernel/hal/hal.c in the real system). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <cz/types.h>
#include <cz/hal.h>
#include <cz/audio_drv.h>
#include <cz/audio_util.h>
#include <cz/wireless.h>
#include <cz/bt_hci.h>
#include <cz/services.h>
#include "../../../drivers/bt/bt_internal.h"
#include "../../../drivers/bt/sbc.h"
#include "../../../emu/sim/bt/bt_sim.h"
#include "host_os.h"

void bt_test_check(int ok, const char *what, int line);
#define CHECK(c) bt_test_check(!!(c), #c, __LINE__)

int sim_sbc_decode(const unsigned char *frame, size_t len, short *pcm, int *frames,
                   int *rate, int *channels, int *bitpool, size_t *consumed);

/* ---- mini audio core: HAL calls + cz_audio_set_sink (drivers/audio/core.c) ---- */
static struct { bool open; u32 rate; int ch; u64 written; } user, local;
static const cz_audio_ops_t *sink;
static int volume = 100;
static int  local_open(u32 rate, int ch) { local.open = true; local.rate = rate; local.ch = ch; return 0; }
static int  local_write(const i16 *f, size_t n) { (void)f; local.written += n; return (int)n; }
static void local_close(void) { local.open = false; }

int cz_audio_open(u32 rate, int ch)
{
    user.open = true; user.rate = rate; user.ch = ch;
    return sink ? sink->open(rate, ch) : local_open(rate, ch);
}
int cz_audio_write(const i16 *f, size_t n)
{
    if (!user.open)
        return -CZ_EIO;
    return sink ? sink->write(f, n) : local_write(f, n);
}
void cz_audio_close(void)
{
    if (!user.open)
        return;
    user.open = false;
    if (sink) sink->close(); else local_close();
}
void cz_audio_set_volume(int p) { volume = p; if (sink && sink->set_volume) sink->set_volume(p); }
const cz_audio_ops_t *host_sink(void) { return sink; }
int cz_audio_set_sink(const cz_audio_ops_t *ops)
{
    if (ops == sink)
        return 0;
    if (user.open) {                       /* finish on the old output */
        if (sink) sink->close(); else local_close();
    }
    sink = ops;
    if (sink && sink->set_volume)
        sink->set_volume(volume);
    if (user.open) {                       /* reopen with the user's format */
        if (sink) sink->open(user.rate, user.ch); else local_open(user.rate, user.ch);
    }
    return 0;
}
static bool on_bt(void) { return sink && !strcmp(sink->name, "bt-a2dp"); }

static bt_sim_stats_t sim(void) { bt_sim_stats_t s; bt_sim_get_stats(&s); return s; }

/* best match of `ref` (mono, at 44.1 kHz) in the decoded stream: gain and SNR */
static double match(const i16 *ref, size_t n, const i16 *got, size_t gn, int ch, double *gain)
{
    double best = -1, snr = -100;
    *gain = 0;
    for (size_t lag = 0; lag < 2000 && lag + n <= gn; lag++) {
        double xy = 0, xx = 0, yy = 0;
        for (size_t i = 0; i < n; i++) {
            double x = ref[i], y = got[(i + lag) * 2 + ch];
            xy += x * y; xx += x * x; yy += y * y;
        }
        if (xy > best && xx > 0) {
            best = xy;
            double g = xy / xx, err = yy - 2 * g * xy + g * g * xx;
            *gain = g;
            snr = 10 * log10(g * g * xx / (err > 1e-9 ? err : 1e-9));
        }
    }
    return snr;
}

static void test_sbc_roundtrip(void)
{
    static i16 in[128 * 200 * 2], out[128 * 200 * 2];
    for (int mode = 0; mode < 4; mode++) {
        bt_sbc_t s;
        bt_sbc_init(&s, SBC_FREQ_44K1, mode, 16, SBC_ALLOC_LOUDNESS, mode == SBC_MODE_DUAL ? 31 : 53);
        int nch = bt_sbc_channels(&s);
        for (int i = 0; i < 128 * 200; i++)
            for (int c = 0; c < nch; c++)
                in[i * nch + c] = (i16)(9000 * sin(2 * M_PI * (c ? 440 : 1000) * i / 44100.0));
        size_t o = 0;
        int bad = 0;
        for (int f = 0; f < 200; f++) {
            u8 fr[512];
            int n = bt_sbc_encode(&s, in + f * 128 * nch, fr);
            int frames, rate, chs, bp;
            size_t used;
            if (n != (int)bt_sbc_frame_len(&s) ||
                sim_sbc_decode(fr, (size_t)n, out + o * nch, &frames, &rate, &chs, &bp, &used) < 0 ||
                used != (size_t)n || rate != 44100 || chs != nch)
                bad++;
            else
                o += (size_t)frames;
        }
        CHECK(bad == 0);
        CHECK(o == 128 * 200);
        /* decoder delay is 73 samples for 8 subbands */
        double num = 0, den = 0;
        for (size_t i = 1000; i < o - 200; i++) {
            double x = in[(i - 73) * nch], y = out[i * nch];
            num += x * x;
            den += (x - y) * (x - y);
        }
        double snr = 10 * log10(num / (den > 1 ? den : 1));
        if (snr < 50)
            fprintf(stderr, "sbc mode %d: snr %.1f dB\n", mode, snr);
        CHECK(snr > 50);
    }
}

static void tone(i16 *buf, size_t n, int ch, double hz, u32 rate, int amp, size_t *phase)
{
    for (size_t i = 0; i < n; i++, (*phase)++)
        for (int c = 0; c < ch; c++)
            buf[i * ch + c] = (i16)(amp * sin(2 * M_PI * hz * (double)*phase / rate));
}

static const u8 HP[6] = { 0x0C, 0xA6, 0x94, 0x11, 0x22, 0x33 };
static const u8 KBD[6] = { 0x04, 0x52, 0xC7, 0xAA, 0xBB, 0xCC };

/* buttons, playback status and absolute volume, on the connected headphones */
static void test_avrcp(void)
{
    int vol, st;
    host_advance(300);
    CHECK(cz_bt_audio_volume_linked());               /* accepted: they scale, not we */
    bt_sim_hp_state(&vol, &st);
    CHECK(vol == 127 && st == 0);                     /* our 100 %, nothing playing */
    CHECK(bt_sim_hp_key(0x44) == 0);
    host_advance(50);
    CHECK(host_media_key == BT_MEDIA_PLAY);
    host_media.state = 1;
    host_advance(600);
    bt_sim_hp_state(&vol, &st);
    CHECK(st == 1);
    host_media.state = 2;                             /* registered again after the change */
    host_advance(600);
    bt_sim_hp_state(&vol, &st);
    CHECK(st == 2);
    static const int keys[][2] = { { 0x46, BT_MEDIA_PAUSE }, { 0x4B, BT_MEDIA_NEXT }, { 0x4C, BT_MEDIA_PREV } };
    for (int i = 0; i < 3; i++) {
        bt_sim_hp_key(keys[i][0]);
        host_advance(50);
        CHECK(host_media_key == keys[i][1]);
    }
    host_media_key = 0;
    bt_sim_hp_key(0x35);                              /* a key we do not have */
    host_advance(50);
    CHECK(host_media_key == 0);

    cz_audio_set_volume(40);                          /* ours -> theirs */
    host_advance(50);
    bt_sim_hp_state(&vol, &st);
    CHECK(vol == 51 && host_volume == -1);
    CHECK(bt_sim_hp_volume(64) == 0);                 /* theirs -> ours, more than once */
    host_advance(50);
    CHECK(host_volume == 50);
    cz_audio_set_volume(50);                          /* what bt_os_volume does: no echo */
    host_advance(50);
    bt_sim_hp_state(&vol, &st);
    CHECK(vol == 64);
    host_volume = -1;
    CHECK(bt_sim_hp_volume(62) == 0);                 /* only rounded: left alone */
    host_advance(50);
    CHECK(host_volume == -1);
    CHECK(bt_sim_hp_volume(100) == 0);
    host_advance(50);
    CHECK(host_volume == 79);
    host_volume = -1;
    host_media.state = 0;
    cz_audio_set_volume(100);
    host_advance(600);
}

static void test_sdp(void)
{
    u8 r[400];
    /* AVRCP targets: search + all attributes, as headphones ask */
    static const u8 q[] = { 0x06, 0, 7, 0, 15, 0x35, 3, 0x19, 0x11, 0x0C, 0x02, 0x00, 0x35, 5, 0x0A, 0, 0, 0xFF, 0xFF, 0 };
    size_t n = bt_sdp_handle(q, sizeof(q), r, sizeof(r));
    CHECK(n > 40 && r[0] == 0x07 && r[2] == 7 && n == 5u + (size_t)(r[3] << 8 | r[4]) && r[n - 1] == 0);
    CHECK(r[7] == 0x36 && r[10] == 0x35 && r[11] == n - 13);
    static const u8 psm[] = { 0x19, 0x01, 0x00, 0x09, 0x00, 0x17 };
    bool found = false;
    for (size_t i = 0; i + sizeof(psm) <= n; i++)
        found |= !memcmp(r + i, psm, sizeof(psm));
    CHECK(found);
    /* the same in small parts gives the same bytes */
    u8 all[400], c[24];
    size_t got = 0, cl = 0;
    int rounds = 0;
    u8 p[48];
    do {
        memcpy(p, q, sizeof(q) - 1);
        p[10] = 0; p[11] = 30;
        p[sizeof(q) - 1] = (u8)cl;
        memcpy(p + sizeof(q), c, cl);
        p[4] = (u8)(15 + cl);
        u8 s[64];
        size_t m = bt_sdp_handle(p, sizeof(q) + cl, s, sizeof(s));
        CHECK(m > 8 && s[0] == 0x07);
        if (m <= 8 || s[0] != 0x07)
            break;
        size_t part = (size_t)(s[5] << 8 | s[6]);
        CHECK(part <= 30);
        memcpy(all + got, s + 7, part);
        got += part;
        cl = s[7 + part];
        memcpy(c, s + 8 + part, cl);
    } while (cl && ++rounds < 20);
    CHECK(rounds >= 2 && got == n - 8 && !memcmp(all, r + 7, got));
    /* a service we do not have: an empty list; ServiceSearch L2CAP: all four; junk: errors, no overrun */
    static const u8 none[] = { 0x06, 0, 1, 0, 13, 0x35, 3, 0x19, 0x11, 0x24, 0x02, 0x00, 0x35, 3, 0x09, 0, 1, 0 };
    n = bt_sdp_handle(none, sizeof(none), r, sizeof(r));
    CHECK(n == 11 && r[0] == 0x07 && r[7] == 0x36 && r[8] == 0 && r[9] == 0);
    static const u8 srch[] = { 0x02, 0, 2, 0, 8, 0x35, 3, 0x19, 0x01, 0x00, 0, 10, 0 };
    n = bt_sdp_handle(srch, sizeof(srch), r, sizeof(r));
    CHECK(n == 26 && r[0] == 0x03 && r[6] == 4);
    for (size_t cut = 0; cut < sizeof(q); cut++) {
        u8 *h = malloc(cut ? cut : 1);                /* ASan sees reads past the end */
        memcpy(h, q, cut);
        bt_sdp_handle(h, cut, r, sizeof(r));
        if (cut >= 5) {
            h[4] = (u8)(cut - 5);
            CHECK(bt_sdp_handle(h, cut, r, sizeof(r)) >= 7);
        }
        free(h);
    }
}

/* the last headphones come back: after a lost link, power on, and when they connect */
static void test_reconnect(void)
{
    static i16 buf[512 * 2];
    CHECK(!strcmp(cz_setting_get("bt.audio_dev", ""), "0C:A6:94:11:22:33"));
    CHECK(bt_sim_hp_drop() == 0);
    host_advance(500);
    CHECK(!cz_bt_audio_active() && sink == NULL && !host_run_thread());   /* 3 s first */
    host_advance(3500);
    CHECK(host_run_thread() && cz_bt_audio_active() && on_bt());
    host_advance(5000);
    CHECK(!host_run_thread());                        /* done: nothing more to do */

    CHECK(cz_bt_power(false) == 0 && cz_bt_power(true) == 0);
    host_advance(1500);
    CHECK(host_run_thread() && cz_bt_audio_active());

    /* a normal disconnect (they were switched off) is left alone */
    CHECK(cz_bt_disconnect(HP) == 0);
    host_advance(60000);
    CHECK(!host_run_thread() && !cz_bt_audio_active());

    /* they connect and set the stream up themselves */
    CHECK(bt_sim_remote_connect("CZ") == 0);
    host_advance(600);
    cz_audio_set_volume(40);
    CHECK(bt_sim_hp_setup(0) == 0);
    host_advance(500);                                /* set up, but starting it is left to us */
    CHECK(cz_bt_audio_active() && !on_bt() && !cz_bt_audio_volume_linked());
    host_advance(1500);
    CHECK(host_run_thread() && on_bt());
    host_advance(600);
    int vol, st;
    bt_sim_hp_state(&vol, &st);
    CHECK(cz_bt_audio_volume_linked() && vol == 51);  /* our 40 %, not a default */
    cz_audio_set_volume(100);
    char fmt[48];
    CHECK(cz_bt_audio_format(fmt, sizeof(fmt)) == 0 && !strcmp(fmt, "SBC 44.1 kHz joint, bitpool 35"));
    u32 f = sim().a2dp_frames, bad = sim().a2dp_bad;
    CHECK(cz_audio_open(44100, 2) == 0);
    for (int k = 0; k < 40; k++)
        CHECK(cz_audio_write(buf, 512) == 512);
    cz_audio_close();
    host_advance(100);
    CHECK(sim().a2dp_frames - f == 160 && sim().a2dp_bad == bad);

    /* the same with headphones that also start it */
    CHECK(cz_bt_disconnect(HP) == 0);
    CHECK(bt_sim_remote_connect("CZ") == 0);
    host_advance(600);
    CHECK(bt_sim_hp_setup(1) == 0);
    host_advance(500);
    CHECK(cz_bt_audio_active() && on_bt());
    host_advance(2000);
    CHECK(host_run_thread() && cz_bt_audio_active());  /* adds the remote control */
    host_advance(300);
    CHECK(cz_bt_audio_volume_linked());

    /* they connect and leave the audio to us */
    CHECK(cz_bt_disconnect(HP) == 0);
    CHECK(bt_sim_remote_connect("CZ") == 0);
    host_advance(3500);
    CHECK(!cz_bt_audio_active() && host_run_thread() && cz_bt_audio_active());

    /* the ones used last were forgotten: the other paired headphones take over */
    cz_setting_set("bt.audio_dev", "02:00:00:00:00:01");
    CHECK(cz_bt_power(false) == 0 && cz_bt_power(true) == 0);
    host_advance(1500);
    CHECK(host_run_thread() && cz_bt_audio_active());
    CHECK(!strcmp(cz_setting_get("bt.audio_dev", ""), "0C:A6:94:11:22:33"));

    /* the user chose the speaker: nothing reconnects any more */
    CHECK(cz_bt_audio_disconnect() == 0);
    CHECK(cz_bt_power(false) == 0 && cz_bt_power(true) == 0);
    host_advance(5000);
    CHECK(!host_run_thread());
    CHECK(cz_bt_audio_connect(HP) == 0);
    host_advance(100);
}

void test_a2dp(void)
{
    test_sbc_roundtrip();

    if (cz_bt_state() == CZ_BT_OFF)
        CHECK(cz_bt_power(true) == 0);
    static i16 pcm[96000 * 2];
    static i16 src[66150], buf[512 * 2];
    while (bt_sim_audio_read(pcm, 4096) > 0) {}

    CHECK(cz_bt_audio_connect(KBD) < 0);              /* keyboard has no audio sink */
    CHECK(sink == NULL);
    /* a stream playing locally moves to the headphones when they connect */
    CHECK(cz_audio_open(32000, 1) == 0);
    CHECK(cz_audio_write(buf, 256) == 256 && local.written == 256);
    CHECK(cz_bt_audio_connect(HP) == 0);
    CHECK(cz_bt_audio_active());
    CHECK(on_bt() && !local.open);
    int rssi = 0, quality = 0;
    char fmt[48];
    CHECK(cz_bt_link_info(HP, &rssi, &quality) == 0 && rssi < 0 && rssi > -60 && quality == 250);
    CHECK(cz_bt_link_info(KBD, &rssi, &quality) == -CZ_ENOTCONN);
    CHECK(cz_bt_audio_format(fmt, sizeof(fmt)) == 0 && !strcmp(fmt, "SBC 44.1 kHz joint, bitpool 53"));
    u32 f0 = sim().a2dp_frames;
    for (int k = 0; k < 16; k++)                       /* 0.256 s at 32 kHz */
        CHECK(cz_audio_write(buf, 512) == 512);
    cz_audio_close();
    host_advance(50);
    u32 df = sim().a2dp_frames - f0;
    CHECK(df >= 85 && df <= 90);                       /* 0.256 s at 44.1 kHz / 128 */
    while (bt_sim_audio_read(pcm, 4096) > 0) {}
    bt_sim_stats_t s = sim();
    CHECK(s.a2dp_state == 3);
    CHECK(s.sbc_rate == 0 || s.sbc_rate == 44100);    /* set by the first frame */
    CHECK(cz_bt_audio_connect(HP) == 0);              /* already up: no-op */

    /* 1.5 s of 1 kHz at 44.1 kHz stereo */
    u32 f1 = sim().a2dp_frames;
    u64 t0 = bt_os_ms();
    CHECK(cz_audio_open(44100, 2) == 0);
    size_t ph = 0, total = 0;
    while (total < 66150) {
        tone(buf, 512, 2, 1000, 44100, 8000, &ph);
        for (int i = 0; i < 512 && total + i < 66150; i++)
            src[total + i] = buf[i * 2];
        CHECK(cz_audio_write(buf, 512) == 512);
        total += 512;
    }
    cz_audio_close();
    u64 took = bt_os_ms() - t0;
    host_advance(100);
    s = sim();
    CHECK(s.a2dp_bad == 0);
    CHECK(s.sbc_rate == 44100 && s.sbc_channels == 2 && s.sbc_bitpool == 53);
    CHECK(s.a2dp_frames - f1 == (total + 127) / 128);
    CHECK(took >= 1300 && took <= 1600);               /* paced in real time */
    size_t got = bt_sim_audio_read(pcm, 96000);
    CHECK(got == (s.a2dp_frames - f1) * 128);
    double gain, snr = match(src + 4000, 20000, pcm, got, 0, &gain);
    if (snr < 40 || gain < 0.95 || gain > 1.05)
        fprintf(stderr, "a2dp 44.1k: snr %.1f dB gain %.3f\n", snr, gain);
    CHECK(snr > 40 && gain > 0.95 && gain < 1.05);
    double g2, snr2 = match(src + 4000, 20000, pcm, got, 1, &g2);
    CHECK(snr2 > 40 && g2 > 0.95 && g2 < 1.05);

    /* underruns: none so far; a writer that pauses is not one, a link that
     * takes nothing for 600 ms is */
    CHECK(sink->underruns && sink->underruns() == 0);
    CHECK(cz_audio_open(44100, 2) == 0);
    for (int k = 0; k < 40; k++)
        CHECK(cz_audio_write(buf, 512) == 512);
    host_advance(1000);
    for (int k = 0; k < 40; k++)
        CHECK(cz_audio_write(buf, 512) == 512);
    CHECK(sink->underruns() == 0);
    host_stall(600);
    for (int k = 0; k < 80; k++)
        CHECK(cz_audio_write(buf, 512) == 512);
    CHECK(sink->underruns() >= 1 && sink->underruns() <= 3);
    cz_audio_close();
    host_advance(100);
    CHECK(sim().a2dp_bad == 0);
    while (bt_sim_audio_read(pcm, 4096) > 0) {}

    test_avrcp();
    test_sdp();

    /* idle -> SUSPEND, next write -> START */
    host_advance(2600);
    CHECK(sim().a2dp_state == 2);
    /* 22.05 kHz mono through the resampler, at half volume */
    cz_setting_set("bt.absvol", "0");                 /* the software gain is under test */
    CHECK(cz_bt_audio_disconnect() == 0 && cz_bt_disconnect(HP) == 0 && cz_bt_audio_connect(HP) == 0);
    while (bt_sim_audio_read(pcm, 4096) > 0) {}
    cz_audio_set_volume(50);
    host_advance(2600);
    CHECK(sim().a2dp_state == 2 && !cz_bt_audio_volume_linked());
    CHECK(cz_audio_open(22050, 1) == 0);
    CHECK(sim().a2dp_state == 3);
    ph = 0;
    for (int k = 0; k < 22; k++) {                    /* 0.5 s */
        tone(buf, 512, 1, 500, 22050, 8000, &ph);
        CHECK(cz_audio_write(buf, 512) == 512);
    }
    cz_audio_close();
    host_advance(100);
    s = sim();
    got = bt_sim_audio_read(pcm, 96000);
    CHECK(s.a2dp_bad == 0);
    CHECK(got > 22 * 512 * 2 - 256 && got < 22 * 512 * 2 + 384);
    static i16 ref[20000];
    for (int i = 0; i < 20000; i++)
        ref[i] = (i16)(8000 * sin(2 * M_PI * 500 * (i + 4000) / 44100.0));
    snr = match(ref, 15000, pcm + 2000 * 2, got - 2000, 0, &gain);
    double want = cz_audio_volume_gain_q16(50) / 65536.0;   /* codec volume curve */
    if (snr < 25 || gain < want * 0.9 || gain > want * 1.1)
        fprintf(stderr, "a2dp 22.05k mono @50%%: snr %.1f dB gain %.3f (want %.3f)\n", snr, gain, want);
    CHECK(snr > 25 && gain > want * 0.9 && gain < want * 1.1);
    cz_audio_set_volume(100);
    cz_setting_set("bt.absvol", "1");

    /* disconnect restores the local backend */
    CHECK(cz_bt_audio_disconnect() == 0);
    CHECK(!cz_bt_audio_active());
    CHECK(sink == NULL);
    host_advance(100);
    CHECK(sim().a2dp_state == 0);
    CHECK(cz_bt_audio_format(fmt, sizeof(fmt)) == -CZ_ENOTCONN);
    u64 w0 = local.written;
    CHECK(cz_audio_open(44100, 2) == 0 && cz_audio_write(buf, 16) == 16 && local.written == w0 + 16);
    cz_audio_close();

    /* link loss while streaming: backend restored, reconnect works */
    CHECK(cz_bt_audio_connect(HP) == 0);
    CHECK(on_bt());
    CHECK(cz_audio_open(48000, 2) == 0);
    CHECK(cz_audio_write(buf, 256) == 256);
    CHECK(cz_bt_disconnect(HP) == 0);
    CHECK(!cz_bt_audio_active());
    CHECK(sink == NULL && local.open && local.rate == 48000 && local.ch == 2);
    w0 = local.written;
    CHECK(cz_audio_write(buf, 256) == 256 && local.written == w0 + 256);
    cz_audio_close();
    CHECK(cz_bt_audio_connect(HP) == 0);
    CHECK(cz_bt_audio_active());
    host_advance(100);
    CHECK(sim().a2dp_state == 3);

    test_reconnect();

    /* power off tears everything down */
    CHECK(cz_bt_power(false) == 0);
    CHECK(!cz_bt_audio_active());
    CHECK(sink == NULL);
    CHECK(sim().a2dp_bad == 0);
}
