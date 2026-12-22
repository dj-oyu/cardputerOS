/* Audio self test, built only with -D CZ_SELFTEST_AUDIO.
 *
 * Plays a 1 kHz sine for 1 s through the HAL (S16 stereo 48 kHz, or the
 * format in CZ_AUDIOTEST_RATE / CZ_AUDIOTEST_CH) written in random
 * chunk sizes, then checks the API contract (queued, reopen, beep, close).
 * Record with: czrun.py ... --audio out.wav, check with
 * tests/host/audio/check_wav.py out.wav --freq 1000 --seconds 1          */
#ifdef CZ_SELFTEST_AUDIO
#include <cz/kernel.h>
#include <string.h>
#include <cz/hal.h>
#include <cz/audio_util.h>
#include <cz/audio_drv.h>
#include <cz/audio_stream.h>
#include "audio_priv.h"

#ifndef CZ_AUDIOTEST_RATE
#define CZ_AUDIOTEST_RATE 48000
#endif
#ifndef CZ_AUDIOTEST_CH
#define CZ_AUDIOTEST_CH 2
#endif
#ifndef CZ_AUDIOTEST_FREQ
#define CZ_AUDIOTEST_FREQ 1000
#endif
#ifndef CZ_AUDIOTEST_MS
#define CZ_AUDIOTEST_MS 1000
#endif

#define TAG "audiotest"

/* fake external sink (cz_audio_set_sink) */
static struct { int opens, closes, vol; u32 rate; int ch; u64 frames; } ts;
static int  ts_open(u32 rate, int ch) { ts.opens++; ts.rate = rate; ts.ch = ch; return 0; }
static int  ts_write(const i16 *f, size_t n) { ts.frames += n; cz_sleep_ms(1); return (int)n; }
static size_t ts_queued(void) { return 0; }
static void ts_close(void) { ts.closes++; }
static void ts_volume(int p) { ts.vol = p; }
static const cz_audio_ops_t test_sink = {
    .name = "test-sink", .open = ts_open, .write = ts_write, .queued = ts_queued,
    .close = ts_close, .set_volume = ts_volume,
};

#ifdef CZ_AUDIOTEST_STREAMS
/* another program: cz_audio_open() from its own thread, 0.5 s of 1 kHz at 32 kHz mono */
static volatile int other_r = 1;
static void other_app(void *arg)
{
    static i16 b[320];
    cz_tone_t t;
    int r = cz_audio_open(32000, 1);
    cz_tone_init(&t, 1000, 32000, 16000, 4000, 160);
    size_t n;
    while (r >= 0 && (n = cz_tone_render(&t, b, 320, 1, false)) > 0)
        r = cz_audio_write(b, n);
    if (r >= 0 && cz_audio_queued() == 0)
        r = -100;
    cz_audio_close();
    other_r = r < 0 ? r : 0;
}
#endif

static void audio_selftest(void *arg)
{
    int fails = 0;
#define CHECK(c) do { if (!(c)) { fails++; CZ_LOGE(TAG, "FAIL %s:%d %s", __FILE__, __LINE__, #c); } } while (0)
    cz_sleep_ms(300);
#ifdef CZ_AUDIOTEST_PAUSE
    {
        /* 1 kHz tone, 1.0 s in 10 ms writes, paused for 500 ms after 400 ms:
         * the capture must hold exactly 1.0 s of continuous tone (held frames
         * replayed, nothing lost or doubled).  Then 50 ms of silence and a
         * 300 ms 440 Hz tone flushed right after writing: its capture must be
         * clearly shorter than 300 ms. */
        static i16 b[480 * 2];
        cz_tone_t t;
        cz_audio_status_t st;
        cz_tone_init(&t, 1000, 48000, 48000, 16384, 0);
        CHECK(cz_audio_open(48000, 2) == 0);
        for (int i = 0; i < 100; i++) {
            if (i == 40) {
                u64 t0 = cz_time_ms();
                CHECK(cz_audio_pause(true) == 0);
                CHECK(cz_time_ms() - t0 < 20);
                size_t q = cz_audio_queued();
                cz_audio_status(&st);
                CHECK(st.paused && q > 2400);              /* > 50 ms held */
                CHECK(cz_audio_write(b, 480) == -CZ_EAGAIN);
                CHECK(cz_audio_pause(true) == 0);         /* idempotent */
                cz_sleep_ms(500);
                CHECK(cz_audio_queued() == q);            /* nothing played */
                CHECK(cz_audio_pause(false) == 0);
                CZ_LOGI(TAG, "pause held %u frames", (unsigned)q);
            }
            cz_tone_render(&t, b, 480, 2, false);
            CHECK(cz_audio_write(b, 480) == 480);
        }
        memset(b, 0, sizeof(b));
        for (int i = 0; i < 5; i++)
            CHECK(cz_audio_write(b, 480) == 480);
        cz_tone_init(&t, 440, 48000, 48000 * 3 / 10, 16384, 0);
        size_t n;
        while ((n = cz_tone_render(&t, b, 480, 2, false)) > 0)
            CHECK(cz_audio_write(b, n) == (int)n);
        u64 t0 = cz_time_ms();
        CHECK(cz_audio_flush() == 0);
        CHECK(cz_time_ms() - t0 < 20);
        CHECK(cz_audio_queued() == 0);
        cz_audio_close();
        CHECK(cz_audio_pause(true) == -CZ_EINVAL);       /* nothing open */
        CHECK(cz_audio_flush() == 0);
        CZ_LOGI(TAG, "audio selftest %s (%d failures)", fails ? "FAILED" : "passed", fails);
        return;
    }
#endif
#ifdef CZ_AUDIOTEST_STREAMS
    {
        /* 3 s of 440 Hz through cz_audio_*, meanwhile: a second program that opens
         * the audio, a client that stalls, one that pauses, all slots taken.  None of
         * it may hold up the 440 Hz or stop its samples (checked in the capture). */
        static i16 b[480 * 2], z[2400 * 2];
        cz_audio_stream_t *lazy = NULL, *held = NULL, *more[8] = { 0 };
        cz_audio_stream_info_t v[8];
        cz_tone_t t;
        u32 worst = 0;
        cz_tone_init(&t, 440, 48000, 3 * 48000, 16384, 0);
        CHECK(cz_audio_open(48000, 2) == 0);
        u64 t0 = cz_time_ms();
        for (int i = 0; i < 300; i++) {
            if (i == 50)
                cz_thread_create("other", other_app, NULL, 0, CZ_PRIO_NORMAL);
            if (i == 70) {
                CHECK(cz_audio_stream_list(v, 8) == 2);
                CHECK(cz_audio_queued() > 0);
            }
            if (i == 130) {                    /* 50 ms of sound, then nothing more */
                CHECK(other_r == 0);
                CHECK(cz_audio_stream_open(&lazy, "lazy", 48000, 2, 0) == 0);
                CHECK(cz_audio_stream_write(lazy, z, 2400) == 2400);
            }
            if (i == 190) {
                CHECK(cz_audio_stream_open(&held, "held", 44100, 2, 0) == 0);
                CHECK(cz_audio_stream_write(held, z, 2400) == 2400);
                CHECK(cz_audio_stream_pause(held, true) == 0);
                CHECK(cz_audio_stream_write(held, z, 10) == -CZ_EAGAIN);
            }
            if (i == 200) {
                int n = 0;
                while (n < 8 && cz_audio_stream_open(&more[n], "more", 8000, 1, 0) == 0)
                    n++;
                CHECK(n == 5);
                CHECK(cz_audio_stream_open(&more[7], "more", 8000, 1, 0) == -CZ_EBUSY && !more[7]);
                for (int k = 0; k < n; k++)
                    cz_audio_stream_close(more[k]);
                CHECK(cz_audio_stream_close_thread(NULL) == 0);
            }
            u64 w0 = cz_time_ms();
            cz_tone_render(&t, b, 480, 2, false);
            CHECK(cz_audio_write(b, 480) == 480);
            worst = CZ_MAX(worst, (u32)(cz_time_ms() - w0));
        }
        CHECK(cz_audio_stream_list(v, 8) == 3 && v[1].late >= 1 && v[2].paused && v[2].queued > 0);
        cz_audio_close();                      /* the tone's end; two are still open */
        u32 total = (u32)(cz_time_ms() - t0);
        CHECK(total >= 2950 && total < 3200);
        CHECK(cz_audio_is_open());
        CHECK(cz_audio_stream_close_thread(cz_thread_self()) == 2);
        CHECK(!cz_audio_is_open());
        cz_audio_status_t st;
        cz_audio_status(&st);
        CHECK(st.out_rate == 0 && st.power == CZ_AUDIO_PWR_OFF);
        CZ_LOGI(TAG, "streams: %u ms for 3000, longest write %u ms, lazy late %u", (unsigned)total, (unsigned)worst,
                (unsigned)v[1].late);
        CZ_LOGI(TAG, "audio selftest %s (%d failures)", fails ? "FAILED" : "passed", fails);
        return;
    }
#endif
#ifdef CZ_AUDIOTEST_BEEPMIX
    {
        /* silent stream with a 1500 Hz / 150 ms beep mixed in after 200 ms */
        static i16 sil[480 * 2];
        CHECK(cz_audio_open(48000, 2) == 0);
        for (int i = 0; i < 30; i++) {             /* 30 x 10 ms */
            if (i == 20)
                CHECK(cz_audio_beep(1500, 150) == 0);
            CHECK(cz_audio_write(sil, 480) == 480);
        }
        /* idle suspend: the backend stream stops after 3 s without writes and
         * restarts transparently on the next write */
        cz_audio_status_t st;
        cz_audio_status(&st);
        CHECK(st.power == CZ_AUDIO_PWR_ON);
        cz_sleep_ms(4500);
        cz_audio_status(&st);
        CHECK(st.open && st.power == CZ_AUDIO_PWR_OFF && st.out_rate == 0);
        CHECK(cz_audio_write(sil, 480) == 480);
        cz_audio_status(&st);
        CHECK(st.power == CZ_AUDIO_PWR_ON && st.out_rate == 48000);
        cz_audio_close();
        CZ_LOGI(TAG, "audio selftest %s (%d failures)", fails ? "FAILED" : "passed", fails);
        return;
    }
#endif
    const u32 rate = CZ_AUDIOTEST_RATE;
    const int ch = CZ_AUDIOTEST_CH;
    CHECK(cz_audio_open(rate, ch) == 0);
    CHECK(cz_audio_is_open());
    cz_tone_t t;
    /* no fade: the checker verifies phase continuity from the first sample */
    cz_tone_init(&t, CZ_AUDIOTEST_FREQ, rate, rate * CZ_AUDIOTEST_MS / 1000, 16384, 0);
    static i16 buf[2048 * 2];
    u32 seed = 1234567;
    u64 t0 = cz_time_ms();
    size_t total = 0, max_q = 0;
    for (;;) {
        seed = seed * 1103515245u + 12345u;
        size_t chunk = 1 + (seed >> 8) % 2048;
        size_t n = cz_tone_render(&t, buf, chunk, ch, false);
        if (!n)
            break;
        int r = cz_audio_write(buf, n);
        CHECK(r == (int)n);
        if (r < 0)
            break;
        total += n;
        size_t q = cz_audio_queued();
        if (q > max_q)
            max_q = q;
    }
    u64 t_write = cz_time_ms() - t0;
    cz_audio_status_t st;
    cz_audio_status(&st);
    CZ_LOGI(TAG, "wrote %u frames in %llu ms, max queued %u, backend %s %u Hz/%d%s",
            (unsigned)total, (unsigned long long)t_write, (unsigned)max_q, st.backend,
            (unsigned)st.out_rate, st.out_channels, st.resampling ? " resampling" : "");
    CHECK(max_q > 0);
    CHECK(max_q <= (size_t)rate * 300 / 1000);           /* <= 300 ms buffering */
    cz_audio_close();
    u64 t_total = cz_time_ms() - t0;
    CZ_LOGI(TAG, "close returned after %llu ms total", (unsigned long long)t_total);
    /* real-time pacing (PV/null/HW): 1 s of audio takes ~1 s */
    CHECK(t_total + 50 >= CZ_AUDIOTEST_MS);
    CHECK(!cz_audio_is_open());
    CHECK(cz_audio_write(buf, 10) < 0);                  /* write while closed */
    CHECK(cz_audio_open(1000, 2) == -CZ_EINVAL);
    CHECK(cz_audio_open(48000, 3) == -CZ_EINVAL);
    CHECK(cz_audio_beep(10, 10) == -CZ_EINVAL);
    /* reopen with another format while open (no frames written: no sound) */
    CHECK(cz_audio_open(48000, 2) == 0);
    CHECK(cz_audio_open(22050, 1) == 0);
    cz_audio_status(&st);
    CHECK(st.open && st.rate == 22050 && st.channels == 1);
    CHECK(cz_audio_queued() == 0);
    cz_audio_close();
    CHECK(!cz_audio_is_open());
    /* external sink: gets stereo at 44.1 kHz or more, beeps go there too */
    {
        const char *local = cz_audio_get_backend()->name;
        static i16 z[441];
        CHECK(cz_audio_set_sink(cz_audio_get_backend()) == -CZ_EINVAL);
        CHECK(cz_audio_open(22050, 1) == 0);           /* opened before the switch */
        CHECK(cz_audio_set_sink(&test_sink) == 0);
        CHECK(ts.vol == cz_audio_get_volume());
        cz_audio_status(&st);
        CHECK(st.backend && strcmp(st.backend, "test-sink") == 0);
        CHECK(cz_audio_write(z, 441) == 441);
        cz_audio_close();
        CHECK(ts.opens == 1 && ts.closes == 1 && ts.frames >= 881 && ts.frames <= 883);
        CHECK(ts.rate == 44100 && ts.ch == 2);
        CHECK(cz_audio_beep(1000, 20) == 0);
        for (int i = 0; i < 50 && cz_audio_status(&st) == 0 && st.beeping; i++)
            cz_sleep_ms(10);
        CHECK(ts.opens == 2 && ts.closes == 2 && ts.frames >= 881 + 960);
        CHECK(cz_audio_set_sink(NULL) == 0);
        cz_audio_status(&st);
        CHECK(st.backend && strcmp(st.backend, local) == 0);
    }
    cz_audio_status(&st);
    CZ_LOGI(TAG, "status: written %llu underruns %u power %d", (unsigned long long)st.frames_written,
            (unsigned)st.underruns, st.power);
    CZ_LOGI(TAG, "audio selftest %s (%d failures)", fails ? "FAILED" : "passed", fails);
}

static int audio_selftest_init(void)
{
    cz_thread_create("audiotest", audio_selftest, NULL, 0, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(audio_selftest_init, CZ_INIT_APP);
#endif
