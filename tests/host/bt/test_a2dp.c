/* Host tests: SBC encoder and the A2DP source against the simulated headphones
 * (AVDTP sink + SBC decoder in emu/sim/bt).  Also provides the HAL audio
 * dispatch the A2DP backend switches (kernel/hal/hal.c in the real system). */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <cz/types.h>
#include <cz/hal.h>
#include <cz/audio_drv.h>
#include <cz/audio_util.h>
#include <cz/wireless.h>
#include <cz/bt_hci.h>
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

    /* idle -> SUSPEND, next write -> START */
    host_advance(2600);
    CHECK(sim().a2dp_state == 2);
    /* 22.05 kHz mono through the resampler, at half volume */
    cz_audio_set_volume(50);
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

    /* power off tears everything down */
    CHECK(cz_bt_power(false) == 0);
    CHECK(!cz_bt_audio_active());
    CHECK(sink == NULL);
    CHECK(sim().a2dp_bad == 0);
}
