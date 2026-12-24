/* Recorder service: microphone -> WAV file, and the `mic` shell command.
 *
 * A thread reads 100 ms at a time; blocks of 32 KiB go to the card, so it
 * wakes ten times a second and the card sleeps in between.  The header is
 * rewritten every ten seconds: after a power cut the file plays up to there. */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/tty.h>
#include <cz/audio_in.h>
#include <cz/recorder.h>
#include <cz/services.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG        "rec"
#define BLOCK      32768u
#define HDR_BYTES  44u
#define SYNC_MS    10000u
#define MAX_BYTES  0x7FFF0000u       /* a WAV header counts in 32 bits */

static struct {
    cz_rec_status_t st;
    volatile bool stop, running;
    cz_file_t *f;
    u8  *buf;
    cz_waitq_t wq;
    bool inited;
} R;

static void le32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static void wav_header(u8 h[HDR_BYTES], u32 rate, u32 data)
{
    memcpy(h, "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0", 24);
    le32(h + 4, data + 36);
    le32(h + 24, rate);
    le32(h + 28, rate * 2);
    memcpy(h + 32, "\x02\0\x10\0data", 8);
    le32(h + 40, data);
}

static int put(const void *p, size_t n)
{
    ssize_t r = cz_write(R.f, p, n);
    return r < 0 ? (int)r : (size_t)r < n ? -CZ_ENOSPC : 0;
}

static int header_update(u32 data)
{
    u8 h[HDR_BYTES];
    wav_header(h, R.st.rate, data);
    i64 r = cz_seek(R.f, 0, CZ_SEEK_SET);
    if (r >= 0)
        r = put(h, sizeof(h));
    if (r >= 0)
        r = cz_seek(R.f, 0, CZ_SEEK_END);
    if (r >= 0)
        r = cz_fsync(R.f);
    return r < 0 ? (int)r : 0;
}

static void rec_thread(void *arg)
{
    (void)arg;
    u32 data = 0, fill = 0, chunk = R.st.rate / 10;
    u64 synced = cz_time_ms();
    int r = 0;
    while (!R.stop) {
        u32 n = CZ_MIN(chunk, (BLOCK - fill) / 2);
        r = cz_mic_read((i16 *)(void *)(R.buf + fill), n, 1000);
        if (r <= 0) {
            if (r == 0)
                r = -CZ_ETIMEDOUT;               /* a microphone that runs gives samples */
            break;
        }
        int peak = 0;
        const i16 *s = (const i16 *)(const void *)(R.buf + fill);
        for (int i = 0; i < r; i++)
            peak = CZ_MAX(peak, s[i] < 0 ? -(int)s[i] : (int)s[i]);
        R.st.peak = CZ_MIN(peak, 32767);
        fill += (u32)r * 2;
        R.st.ms = (u32)((u64)(data + fill) / 2 * 1000 / R.st.rate);
        R.st.bytes = HDR_BYTES + data + fill;
        r = 0;
        if (fill == BLOCK) {
            if ((r = put(R.buf, fill)) < 0)
                break;
            data += fill;
            fill = 0;
            if (cz_time_ms() - synced >= SYNC_MS) {
                if ((r = header_update(data)) < 0)
                    break;
                synced = cz_time_ms();
            }
            if (data >= MAX_BYTES)
                break;
        }
    }
    cz_mic_close();
    int e = fill ? put(R.buf, fill) : 0;
    if (e == 0)
        data += fill;
    int h = header_update(data);
    int c = cz_close(R.f);
    if (r >= 0)
        r = e < 0 ? e : h < 0 ? h : c;
    free(R.buf);
    R.buf = NULL;
    R.f = NULL;
    R.st.error = r < 0 ? r : 0;
    R.st.active = false;
    if (r < 0)
        CZ_LOGW(TAG, "recording ended: %d", r);
    CZ_LOGI(TAG, "%s: %u ms", R.st.path, (unsigned)R.st.ms);
    R.running = false;
    cz_waitq_wake_all(&R.wq);
}

static void default_path(char *out, size_t n)
{
    /* civil date from the wall clock (days -> y/m/d, H. Hinnant's algorithm) */
    i64 t = cz_wallclock() + (i64)cz_setting_get_int("time.tz_offset_min", cz_setting_get_int("time.tz_min", 0)) * 60;
    i64 days = t / 86400, sec = t % 86400;
    i64 z = days + 719468, era = z / 146097;
    u32 doe = (u32)(z - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    u32 d = doy - (153 * mp + 2) / 5 + 1, mo = mp < 10 ? mp + 3 : mp - 9;
    u32 y = (u32)(yoe + era * 400) + (mo <= 2);
    snprintf(out, n, CZ_REC_DIR "/REC_%04u%02u%02u_%02u%02u%02u.wav", (unsigned)y, (unsigned)mo, (unsigned)d,
             (unsigned)(sec / 3600), (unsigned)(sec / 60 % 60), (unsigned)(sec % 60));
}

int cz_rec_start(const char *path, u32 rate, int source)
{
    if (R.running)
        return -CZ_EBUSY;
    if (!R.inited) {
        cz_waitq_init(&R.wq);
        R.inited = true;
    }
    memset(&R.st, 0, sizeof(R.st));
    if (path) {
        strlcpy(R.st.path, path, sizeof(R.st.path));
    } else {
        cz_mkdir_p(CZ_REC_DIR);
        default_path(R.st.path, sizeof(R.st.path));
    }
    R.buf = malloc(BLOCK);
    if (!R.buf)
        return -CZ_ENOMEM;
    int r = cz_open(R.st.path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &R.f);
    if (r < 0)
        goto fail;
    u8 h[HDR_BYTES];
    wav_header(h, rate, 0);
    if ((r = put(h, sizeof(h))) < 0 || (r = cz_mic_open(rate, source)) < 0) {
        cz_close(R.f);
        cz_unlink(R.st.path);
        goto fail;
    }
    cz_mic_status_t ms;
    cz_mic_status(&ms);
    R.st.source = ms.source;
    R.st.rate = rate;
    R.st.active = true;
    R.stop = false;
    R.running = true;
    if (!cz_thread_create("recorder", rec_thread, NULL, 16 * 1024, CZ_PRIO_HIGH)) {
        R.running = R.st.active = false;
        cz_mic_close();
        cz_close(R.f);
        cz_unlink(R.st.path);
        r = -CZ_ENOMEM;
        goto fail;
    }
    return 0;
fail:
    free(R.buf);
    R.buf = NULL;
    R.f = NULL;
    return r;
}

int cz_rec_stop(void)
{
    if (R.running) {
        R.stop = true;
        cz_wait_event(&R.wq, !R.running, 10000);
    }
    return R.st.error;
}

void cz_rec_status(cz_rec_status_t *st) { *st = R.st; }

/* ---- shell: mic ---------------------------------------------------------------------- */
static int source_arg(const char *s)
{
    for (int i = CZ_MIC_AUTO; i <= CZ_MIC_BLUETOOTH; i++)
        if (!strncmp(s, cz_mic_source_name(i), strlen(s)))
            return i;
    return -1;
}

/* Level of the microphone: rms and peak in dBFS, and the strongest pitch by zero crossings. */
static int mic_level(cz_tty_t *t, int source, int seconds)
{
    int r = cz_mic_open(16000, source);
    if (r < 0) {
        cz_tty_printf(t, "mic: cannot open: %s\n", strerror(-r));
        return 1;
    }
    cz_mic_status_t ms;
    cz_mic_status(&ms);
    cz_tty_printf(t, "%s, ADC at %u Hz, gain %d dB\n", cz_mic_source_name(ms.source), (unsigned)ms.hw_rate,
                  cz_mic_get_gain(ms.source));
    i16 *b = malloc(8000 * sizeof(i16));
    for (int k = 0; b && k < seconds * 2 && !cz_shell_interrupted(t); k++) {
        int n = cz_mic_read(b, 8000, 2000);
        if (n <= 0) {
            cz_tty_printf(t, "mic: no samples (%d)\n", n);
            r = -1;
            break;
        }
        i64 sum = 0;
        double sq = 0;
        int peak = 0, zc = 0;
        for (int i = 0; i < n; i++)
            sum += b[i];
        int dc = (int)(sum / n);
        for (int i = 0; i < n; i++) {
            int v = b[i] - dc;
            sq += (double)v * v;
            peak = CZ_MAX(peak, abs(v));
            zc += i && (b[i - 1] - dc < 0) != (v < 0);
        }
        cz_tty_printf(t, "rms %6.1f dBFS  peak %6.1f dBFS  dc %d  ~%d Hz\n",
                      20 * log10(sqrt(sq / n) / 32768 + 1e-6), 20 * log10(peak / 32768.0 + 1e-6), dc,
                      (int)((i64)zc * 16000 / n / 2));
    }
    free(b);
    cz_mic_close();
    return r < 0;
}

static int cmd_mic(cz_tty_t *t, int argc, char **argv)
{
    const char *op = argc > 1 ? argv[1] : "status";
    if (!strcmp(op, "level")) {
        int src = argc > 3 ? source_arg(argv[3]) : CZ_MIC_AUTO;
        if (src >= 0)
            return mic_level(t, src, argc > 2 ? CZ_CLAMP(atoi(argv[2]), 1, 600) : 3);
    } else if (!strcmp(op, "rec") && argc > 2) {
        int src = argc > 4 ? source_arg(argv[4]) : CZ_MIC_AUTO, sec = argc > 3 ? atoi(argv[3]) : 0;
        if (src >= 0) {
            int r = cz_rec_start(argv[2], 48000, src);
            cz_rec_status_t st = { 0 };
            if (r == 0) {
                cz_rec_status(&st);
                cz_tty_printf(t, "recording from the %s microphone%s\n", cz_mic_source_name(st.source),
                              sec > 0 ? "" : ", Ctrl+C stops");
                do {
                    cz_sleep_ms(100);
                    cz_rec_status(&st);
                } while (st.active && !cz_shell_interrupted(t) && (sec <= 0 || st.ms < (u32)sec * 1000));
                r = cz_rec_stop();
                cz_rec_status(&st);
            }
            if (r < 0) {
                cz_tty_printf(t, "mic: %s\n", strerror(-r));
                return 1;
            }
            cz_tty_printf(t, "%s: %u.%u s, %llu bytes\n", argv[2], (unsigned)(st.ms / 1000),
                          (unsigned)(st.ms / 100 % 10), (unsigned long long)st.bytes);
            return 0;
        }
    } else if (!strcmp(op, "gain") && argc > 2) {
        int src = argc > 3 ? source_arg(argv[3]) : CZ_MIC_AUTO;
        if (src >= 0 && cz_mic_set_gain(src, atoi(argv[2])) == 0)
            return 0;
    } else if (!strcmp(op, "status")) {
        for (int i = CZ_MIC_BUILTIN; i <= CZ_MIC_BLUETOOTH; i++) {
            cz_tty_printf(t, "%-10s %s", cz_mic_source_name(i), cz_mic_available(i) ? "available" : "-");
            cz_tty_printf(t, i == CZ_MIC_BLUETOOTH ? "\n" : ", gain %d dB\n", cz_mic_get_gain(i));
        }
        cz_mic_status_t ms;
        cz_mic_status(&ms);
        if (ms.open)
            cz_tty_printf(t, "in use: %s, %u -> %u Hz, %llu samples, overruns %u\n", cz_mic_source_name(ms.source),
                          (unsigned)ms.hw_rate, (unsigned)ms.rate, (unsigned long long)ms.samples,
                          (unsigned)ms.overruns);
        return 0;
    }
    cz_tty_printf(t, "usage: mic [status | level [s] [source] | rec FILE.wav [s] [source] | gain DB [source]]\n"
                     "sources: auto built-in headset bluetooth\n");
    return 1;
}
CZ_SHELL_CMD(mic, "mic [status|level|rec|gain] - microphones: level, record a WAV file", cmd_mic);
