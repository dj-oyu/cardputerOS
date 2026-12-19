/* Music self test, built only with -D CZ_SELFTEST_MUSIC (data prepared by
 * tests/host/music/mkselftest.sh, embedded by selftest_data.S).
 *  1. decodes MP3 / FLAC / Vorbis test vectors from memory and compares the
 *     PCM with the host references (FLAC exact, lossy by SNR),
 *  2. benchmarks decoding (x realtime and CPU load at the current clock).
 * Prints "music selftest: PASS" or "music selftest: FAIL (n)". */
#ifdef CZ_SELFTEST_MUSIC
#include <string.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/music_codec.h>
#include "../../services/player/dsp.h"

#define BLOB(x) extern const u8 x[], x##_end[];
BLOB(cz_mst_t_mp3) BLOB(cz_mst_t_mp3_ref) BLOB(cz_mst_t_flac) BLOB(cz_mst_t_flac_ref)
BLOB(cz_mst_t_ogg) BLOB(cz_mst_t_ogg_ref) BLOB(cz_mst_bench_mp3) BLOB(cz_mst_bench_flac) BLOB(cz_mst_bench_ogg)

#define TAG "mst"
static int fails;

static i16 *decode_all(const u8 *f, const u8 *fe, const char *name, long cap_frames, long *frames,
                       cz_decoder_info_t *info, u64 *us)
{
    cz_decoder_t *d;
    *frames = 0;
    u64 t0 = cz_time_us();
    int r = cz_decoder_open_mem(f, (size_t)(fe - f), name, &d, info);
    if (r < 0) {
        CZ_LOGE(TAG, "%s: open failed %d", name, r);
        return NULL;
    }
    i16 *buf = malloc((size_t)cap_frames * 2 * sizeof(i16));
    long n = 0;
    while (buf && n < cap_frames) {
        int k = cz_decoder_read(d, buf + n * info->channels, (int)CZ_MIN(4096, cap_frames - n));
        if (k <= 0)
            break;
        n += k;
    }
    *us = cz_time_us() - t0;
    cz_decoder_close(d);
    *frames = n;
    return buf;
}

/* 10*log10(sig/err) via the player's fast log2 (no libm needed) */
static int snr_db(const i16 *a, const i16 *ref, long ns)
{
    float sig = 0, err = 0;
    for (long i = 0; i < ns; i++) {
        float x = ref[i], e = (float)a[i] - x;
        sig += x * x;
        err += e * e;
    }
    if (err <= 0)
        return 200;
    return (int)(3.0103f * czp_log2f(sig / err));
}

static void check(const char *name, const u8 *f, const u8 *fe, const u8 *r, const u8 *re, int min_snr)
{
    long ref_frames = (long)(re - r) / 4;      /* stereo S16 */
    cz_decoder_info_t info;
    long n;
    u64 us;
    i16 *pcm = decode_all(f, fe, name, ref_frames + 4096, &n, &info, &us);
    if (!pcm) {
        fails++;
        return;
    }
    int snr = 0;
    if (info.channels == 2 && n == ref_frames)
        snr = snr_db(pcm, (const i16 *)(const void *)r, n * 2);
    bool ok = n == ref_frames && snr >= min_snr;
    CZ_LOGI(TAG, "%-6s %s %u Hz %d ch %ld frames (ref %ld) SNR %d dB  \"%s\" / \"%s\"", name, ok ? "ok  " : "FAIL",
            (unsigned)info.sample_rate, info.channels, n, ref_frames, snr, info.title, info.artist);
    if (!ok)
        fails++;
    free(pcm);
}

static void bench(const char *name, const u8 *f, const u8 *fe)
{
    cz_decoder_info_t info;
    long n;
    u64 us;
    i16 *pcm = decode_all(f, fe, name, 44100 * 40, &n, &info, &us);
    if (!pcm) {
        fails++;
        return;
    }
    free(pcm);
    u64 audio_us = info.sample_rate ? (u64)n * 1000000 / info.sample_rate : 0;
    u32 x10 = us ? (u32)(audio_us * 10 / us) : 0;
    u32 load_x100 = audio_us ? (u32)(us * 10000 / audio_us) : 0;    /* percent * 100 */
    CZ_LOGI(TAG, "bench %-6s %u kbps: %llu ms audio decoded in %llu ms = %u.%ux realtime, CPU %u.%02u %% at %d MHz",
            name, (unsigned)(info.sample_rate ? (u64)(fe - f) * 8 * 1000 / audio_us : 0),
            (unsigned long long)(audio_us / 1000), (unsigned long long)(us / 1000), (unsigned)(x10 / 10),
            (unsigned)(x10 % 10), (unsigned)(load_x100 / 100), (unsigned)(load_x100 % 100), cz_pm_cpu_mhz());
}

static void seek_bench(const u8 *f, const u8 *fe, const char *name)
{
    cz_decoder_t *d;
    cz_decoder_info_t info;
    if (cz_decoder_open_mem(f, (size_t)(fe - f), name, &d, &info) < 0)
        return;
    static i16 buf[1152 * 2];
    u64 t0 = cz_time_us();
    for (int i = 1; i <= 10; i++) {
        cz_decoder_seek(d, info.total_frames * (u64)i / 11);
        cz_decoder_read(d, buf, 1152);
    }
    CZ_LOGI(TAG, "%s: seek + first frame %llu us average", name, (unsigned long long)((cz_time_us() - t0) / 10));
    cz_decoder_close(d);
}

static void mst_thread(void *arg)
{
    (void)arg;
    cz_sleep_ms(300);
    CZ_LOGI(TAG, "codecs: %s", cz_decoder_extensions());
    check("mp3", cz_mst_t_mp3, cz_mst_t_mp3_end, cz_mst_t_mp3_ref, cz_mst_t_mp3_ref_end, 60);
    check("flac", cz_mst_t_flac, cz_mst_t_flac_end, cz_mst_t_flac_ref, cz_mst_t_flac_ref_end, 200);
    check("ogg", cz_mst_t_ogg, cz_mst_t_ogg_end, cz_mst_t_ogg_ref, cz_mst_t_ogg_ref_end, 40);
    bench("mp3", cz_mst_bench_mp3, cz_mst_bench_mp3_end);
    bench("flac", cz_mst_bench_flac, cz_mst_bench_flac_end);
    bench("ogg", cz_mst_bench_ogg, cz_mst_bench_ogg_end);
    seek_bench(cz_mst_bench_mp3, cz_mst_bench_mp3_end, "mp3");
    seek_bench(cz_mst_bench_flac, cz_mst_bench_flac_end, "flac");
    /* spectrum cost */
    static czp_spectrum_t sp;
    static i16 pcm[512 * 2];
    u8 bands[16];
    czp_spectrum_init(&sp);
    u64 t0 = cz_time_us();
    for (int i = 0; i < 100; i++)
        czp_spectrum_compute(&sp, pcm, 512, 2, bands);
    CZ_LOGI(TAG, "spectrum: %llu us per 512-point frame", (unsigned long long)((cz_time_us() - t0) / 100));
    if (fails)
        CZ_LOGE(TAG, "music selftest: FAIL (%d)", fails);
    else
        CZ_LOGI(TAG, "music selftest: PASS");
}

static int mst_init(void)
{
    return cz_thread_create("mst", mst_thread, NULL, 128 * 1024, CZ_PRIO_NORMAL) ? 0 : -CZ_ENOMEM;
}
CZ_INIT(mst_init, CZ_INIT_APP);
#endif
