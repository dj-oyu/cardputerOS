/* Host unit tests for drivers/audio/util.c (resampler, mixer, volume, tone). */
#include <cz/audio_util.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

static unsigned rng = 12345;
static unsigned rnd(unsigned n) { rng = rng * 1103515245u + 12345u; return (rng >> 8) % n; }

/* Resample `in` (frames) through r in random chunk sizes; returns frames out. */
static size_t run_resampler(cz_resampler_t *r, const int16_t *in, size_t frames, int ch,
                            int16_t *out, size_t out_cap, bool random_chunks)
{
    size_t pos = 0, n_out = 0;
    while (pos < frames) {
        size_t chunk = random_chunks ? 1 + rnd(700) : frames - pos;
        if (chunk > frames - pos)
            chunk = frames - pos;
        size_t ocap = random_chunks ? 1 + rnd(900) : out_cap - n_out;
        if (ocap > out_cap - n_out)
            ocap = out_cap - n_out;
        size_t used = chunk;
        size_t got = cz_resampler_process(r, in + pos * ch, &used, out + n_out * ch, ocap);
        if (!used && !got && ocap) {
            printf("no progress!\n");
            break;
        }
        pos += used;
        n_out += got;
    }
    for (;;) {
        size_t got = cz_resampler_flush(r, out + n_out * ch, out_cap - n_out);
        if (!got)
            break;
        n_out += got;
    }
    return n_out;
}

/* SNR in dB of out vs ideal sine(s) (per channel freq), skipping edges */
static double sine_snr(const int16_t *out, size_t frames, int ch, double rate, const double *freq, double amp)
{
    double sig = 0, err = 0;
    size_t skip = (size_t)(rate * 0.01);
    for (size_t i = skip; i + skip < frames; i++) {
        for (int c = 0; c < ch; c++) {
            double ideal = amp * sin(2 * M_PI * freq[c] * (double)i / rate);
            double d = out[i * ch + c] - ideal;
            sig += ideal * ideal;
            err += d * d;
        }
    }
    if (err == 0)
        return 200;
    return 10 * log10(sig / err);
}

static double rms(const int16_t *buf, size_t frames, int ch, size_t skip)
{
    double s = 0;
    size_t n = 0;
    for (size_t i = skip; i + skip < frames; i++)
        for (int c = 0; c < ch; c++) {
            s += (double)buf[i * ch + c] * buf[i * ch + c];
            n++;
        }
    return n ? sqrt(s / n) : 0;
}

static void test_resampler_quality(void)
{
    static const struct { unsigned in, out; } pairs[] = {
        {44100, 48000}, {48000, 44100}, {22050, 48000}, {32000, 48000}, {16000, 48000},
        {8000, 48000}, {11025, 44100}, {24000, 48000}, {96000, 48000}, {48000, 48000},
        {22050, 44100}, {12000, 48000},
    };
    static const char *qn[] = { "linear", "cubic", "sinc" };
    /* minimum SNR for a 440 Hz / 1 kHz tone (sinc limited by 16-bit output) */
    static const double min_snr[3] = { 30, 45, 70 };
    for (int q = 0; q < 3; q++) {
        for (size_t p = 0; p < sizeof(pairs) / sizeof(pairs[0]); p++) {
            for (int ch = 1; ch <= 2; ch++) {
                unsigned in_rate = pairs[p].in, out_rate = pairs[p].out;
                size_t frames = in_rate / 2;    /* 0.5 s */
                double freq[2] = { 440.0, 1000.0 };
                if (in_rate <= 8000)
                    freq[1] = 700.0;
                double amp = 20000;
                int16_t *in = malloc(frames * ch * 2);
                for (size_t i = 0; i < frames; i++)
                    for (int c = 0; c < ch; c++)
                        in[i * ch + c] = (int16_t)lrint(amp * sin(2 * M_PI * freq[c] * (double)i / in_rate));
                size_t cap = frames * out_rate / in_rate + 64;
                int16_t *out = malloc(cap * ch * 2);
                cz_resampler_t *r = cz_resampler_create(in_rate, out_rate, ch, q);
                CHECK(r != NULL, "create");
                size_t n = run_resampler(r, in, frames, ch, out, cap, true);
                size_t expect = (size_t)(((uint64_t)frames * out_rate + in_rate - 1) / in_rate);
                CHECK(n == expect, "%s %u->%u ch%d: got %zu frames, expected %zu", qn[q], in_rate, out_rate, ch, n, expect);
                /* only check up to the last full input period (fade-out of the filter tail) */
                size_t cmp = n > (size_t)(out_rate / 50) ? n - out_rate / 50 : n;
                double snr = sine_snr(out, cmp, ch, out_rate, freq, amp);
                printf("  %-6s %6u -> %6u ch%d: %zu frames, SNR %.1f dB\n", qn[q], in_rate, out_rate, ch, n, snr);
                CHECK(snr >= min_snr[q], "%s %u->%u ch%d SNR %.1f < %.1f", qn[q], in_rate, out_rate, ch, snr, min_snr[q]);
                /* streaming invariance: one-shot must equal random chunking */
                cz_resampler_reset(r);
                int16_t *out2 = malloc(cap * ch * 2);
                size_t n2 = run_resampler(r, in, frames, ch, out2, cap, false);
                CHECK(n2 == n && memcmp(out, out2, n * ch * 2) == 0, "%s %u->%u ch%d chunking changes output", qn[q], in_rate, out_rate, ch);
                cz_resampler_destroy(r);
                free(in);
                free(out);
                free(out2);
            }
        }
    }
}

static void test_resampler_alias(void)
{
    /* 96k -> 48k with a 30 kHz tone (above the output Nyquist): sinc must
     * remove it (the alias would appear at 18 kHz). */
    unsigned in_rate = 96000, out_rate = 48000;
    size_t frames = 48000;
    int16_t *in = malloc(frames * 2), *out = malloc(frames * 2 * 2);
    for (size_t i = 0; i < frames; i++)
        in[i] = (int16_t)lrint(20000 * sin(2 * M_PI * 30000.0 * (double)i / in_rate));
    cz_resampler_t *r = cz_resampler_create(in_rate, out_rate, 1, CZ_RESAMPLE_SINC);
    size_t n = run_resampler(r, in, frames, 1, out, frames * 2, true);
    double lvl = rms(out, n, 1, 200);
    double db = 20 * log10((lvl + 1e-9) / (20000 / sqrt(2)));
    printf("  alias 30k tone 96k->48k: %.1f dB\n", db);
    CHECK(db < -50, "alias rejection only %.1f dB", db);
    cz_resampler_destroy(r);
    /* 48k -> 44.1k: 25 kHz is impossible at 48k; a 20 kHz tone must pass */
    for (size_t i = 0; i < 24000; i++)
        in[i] = (int16_t)lrint(20000 * sin(2 * M_PI * 19000.0 * (double)i / 48000));
    r = cz_resampler_create(48000, 44100, 1, CZ_RESAMPLE_SINC);
    n = run_resampler(r, in, 24000, 1, out, frames * 2, true);
    db = 20 * log10(rms(out, n, 1, 300) / (20000 / sqrt(2)));
    printf("  passband 19 kHz 48k->44.1k: %.2f dB\n", db);
    CHECK(db > -1.0, "19 kHz attenuated %.2f dB", db);
    cz_resampler_destroy(r);
    /* 8k -> 48k: images of a 3 kHz tone at 5 kHz must be suppressed */
    in_rate = 8000; out_rate = 48000; frames = 8000;
    free(out);
    out = malloc(frames * 6 * 2 + 1000);
    for (size_t i = 0; i < frames; i++)
        in[i] = (int16_t)lrint(20000 * sin(2 * M_PI * 3000.0 * (double)i / in_rate));
    r = cz_resampler_create(in_rate, out_rate, 1, CZ_RESAMPLE_SINC);
    n = run_resampler(r, in, frames, 1, out, frames * 6 + 400, true);
    double f[1] = { 3000.0 };
    double snr = sine_snr(out, n - 400, 1, out_rate, f, 20000);
    printf("  image 3k tone 8k->48k: SNR %.1f dB\n", snr);
    CHECK(snr > 50, "imaging SNR %.1f", snr);
    cz_resampler_destroy(r);
    free(in);
    free(out);
}

static void test_resampler_misc(void)
{
    CHECK(cz_resampler_create(0, 48000, 2, 2) == NULL, "bad rate accepted");
    CHECK(cz_resampler_create(44100, 48000, 3, 2) == NULL, "bad channels accepted");
    cz_resampler_t *r = cz_resampler_create(44100, 48000, 2, CZ_RESAMPLE_SINC);
    CHECK(cz_resampler_in_rate(r) == 44100 && cz_resampler_out_rate(r) == 48000, "rates");
    CHECK(cz_resampler_max_out(r, 441) >= 480, "max_out %zu", cz_resampler_max_out(r, 441));
    /* identity sinc keeps samples (except rounding) */
    cz_resampler_destroy(r);
    r = cz_resampler_create(48000, 48000, 1, CZ_RESAMPLE_SINC);
    int16_t in[1000], out[1100];
    for (int i = 0; i < 1000; i++)
        in[i] = (int16_t)(rnd(60000) - 30000);
    size_t n = run_resampler(r, in, 1000, 1, out, 1100, true);
    int maxd = 0;
    for (size_t i = 0; i < n && i < 1000; i++) {
        int d = abs(out[i] - in[i]);
        if (d > maxd) maxd = d;
    }
    CHECK(n == 1000 && maxd <= 1, "identity: n=%zu maxdiff=%d", n, maxd);
    cz_resampler_destroy(r);
    /* zero output capacity must not consume everything silently */
    r = cz_resampler_create(22050, 48000, 2, CZ_RESAMPLE_CUBIC);
    size_t used = 500;
    int16_t big[2000];
    memset(big, 0, sizeof(big));
    size_t got = cz_resampler_process(r, big, &used, out, 0);
    CHECK(got == 0, "out_cap 0 produced %zu", got);
    cz_resampler_destroy(r);
}

static void test_tone(void)
{
    cz_tone_t t;
    int16_t buf[48000 * 2];
    cz_tone_init(&t, 1000, 48000, 48000, 16000, 240);
    size_t n = cz_tone_render(&t, buf, 48000, 2, false);
    CHECK(n == 48000 && cz_tone_done(&t), "tone length %zu", n);
    CHECK(buf[0] == 0 && buf[1] == 0, "fade-in starts at 0");
    CHECK(abs(buf[2 * 47999]) < 200, "fade-out ends near 0 (%d)", buf[2 * 47999]);
    double f[2] = { 1000, 1000 };
    /* SNR in steady part (between fades) */
    double snr = sine_snr(buf + 2 * 480, 47000, 2, 48000, f, 16000);
    /* phase continuity: buf+480 frames starts at phase 480*1000/48000 cycles = 10 cycles -> 0 */
    printf("  tone 1 kHz SNR %.1f dB\n", snr);
    CHECK(snr > 70, "tone SNR %.1f", snr);
    CHECK(cz_tone_render(&t, buf, 10, 2, false) == 0, "render after end");
    /* mix mode adds */
    int16_t m[4] = { 30000, 30000, -30000, -30000 };
    cz_tone_init(&t, 12000, 48000, 0, 32767, 0);   /* endless, phase 0, 90 deg */
    cz_tone_render(&t, m, 2, 2, true);
    CHECK(m[0] == 30000 && abs(m[2] - 2767) <= 1, "tone mix %d %d", m[0], m[2]);
    /* sine table accuracy */
    double maxe = 0;
    for (unsigned i = 0; i < 100000; i++) {
        uint32_t ph = (uint32_t)rnd(0x7fffffff) * 2u + (i & 1);
        double e = fabs(cz_audio_sin_q15(ph) - 32767.0 * sin(2 * M_PI * ph / 4294967296.0));
        if (e > maxe) maxe = e;
    }
    CHECK(maxe <= 2.0, "sin_q15 max error %.2f", maxe);
}

static void test_mix_volume(void)
{
    int16_t a[6] = { 30000, -30000, 100, 0, 32767, -32768 };
    int16_t b[6] = { 10000, -10000, 50, 0, 1, -1 };
    cz_audio_mix(a, b, 6, 65536);
    CHECK(a[0] == 32767 && a[1] == -32768 && a[2] == 150 && a[4] == 32767 && a[5] == -32768, "mix saturation");
    int16_t c[2] = { 1000, -1000 };
    int16_t d[2] = { 1000, 1000 };
    cz_audio_mix(c, d, 2, 32768);
    CHECK(c[0] == 1500 && c[1] == -500, "mix gain %d %d", c[0], c[1]);
    CHECK(cz_audio_volume_gain_q16(0) == 0 && cz_audio_volume_gain_q16(100) == 65536, "vol ends");
    CHECK(cz_audio_volume_gain_q16(-5) == 0 && cz_audio_volume_gain_q16(500) == 65536, "vol clamp");
    for (int p = 1; p <= 100; p++)
        CHECK(cz_audio_volume_gain_q16(p) > cz_audio_volume_gain_q16(p - 1), "vol monotonic at %d", p);
    double g50 = 20 * log10(cz_audio_volume_gain_q16(50) / 65536.0);
    CHECK(fabs(g50 + 25.0) < 0.05, "50%% = %.2f dB", g50);
    CHECK(cz_audio_volume_db_x2(100) == 0 && cz_audio_volume_db_x2(1) == -99 && cz_audio_volume_db_x2(0) == -1000, "db_x2");
    int16_t v[3] = { 20000, -20000, 7 };
    cz_audio_apply_volume(v, 3, 100);
    CHECK(v[0] == 20000 && v[1] == -20000 && v[2] == 7, "unity volume untouched");
    cz_audio_scale(v, 3, 32768);
    CHECK(v[0] == 10000 && v[1] == -10000 && v[2] == 3, "scale half %d %d %d", v[0], v[1], v[2]);
    cz_audio_scale(v, 3, 65536 * 4);
    CHECK(v[0] == 32767 && v[1] == -32768, "scale saturates");
}

static void test_channels(void)
{
    int16_t buf[8] = { 1, 2, 3, 4 };
    cz_audio_mono_to_stereo(buf, buf, 4);           /* in place */
    CHECK(buf[0] == 1 && buf[1] == 1 && buf[2] == 2 && buf[3] == 2 && buf[6] == 4 && buf[7] == 4, "mono->stereo in place");
    int16_t s[6] = { 100, 300, -32768, -32768, 32767, -32768 };
    int16_t m[3];
    cz_audio_stereo_to_mono(s, m, 3);
    CHECK(m[0] == 200 && m[1] == -32768 && m[2] == -1, "stereo->mono %d %d %d", m[0], m[1], m[2]);
    cz_audio_downmix_stereo(s, 3);
    CHECK(s[0] == 200 && s[1] == 200 && s[2] == -32768 && s[5] == -1, "downmix");
}

/* the sine goes on over a change of the rate: each part resampled on its own to
 * 44.1 kHz and flushed, as the audio core does between two tracks */
static void test_resampler_junction(void)
{
    static const unsigned rates[] = { 44100, 48000, 22050, 96000, 32000, 44100, 8000 };
    enum { PARTS = 7, PART = 8820, TOTAL = PARTS * PART };
    static int16_t in[96000], out[TOTAL + 64];
    size_t n = 0;
    for (int p = 0; p < PARTS; p++) {
        unsigned rate = rates[p];
        size_t frames = rate / 5;
        for (size_t i = 0; i < frames; i++)
            in[i] = (int16_t)lrint(9000 * sin(2 * M_PI * 440 * (p * 0.2 + (double)i / rate)));
        if (rate == 44100) {
            memcpy(out + n, in, frames * 2);
            n += frames;
        } else {
            cz_resampler_t *r = cz_resampler_create(rate, 44100, 1, CZ_RESAMPLE_SINC);
            size_t got = run_resampler(r, in, frames, 1, out + n, TOTAL + 64 - n, true);
            CHECK(got == PART, "%u Hz: %zu frames", rate, got);
            n += got;
            cz_resampler_destroy(r);
        }
    }
    double worst = 0;
    for (int p = 0; p < PARTS; p++) {
        double w = 0;
        size_t at = 0;
        for (size_t i = (size_t)p * PART; i < (size_t)(p + 1) * PART && i < n; i++) {
            double d = fabs(out[i] - 9000 * sin(2 * M_PI * 440 * i / 44100.0));
            if (d > w) { w = d; at = i - (size_t)p * PART; }
        }
        /* (at 8 kHz the last few frames lie beyond the last sample: a guess, -40 dB) */
        CHECK(w < (rates[p] == 8000 ? 330 : 10), "part %d, %u Hz: %.1f at %zu", p, rates[p], w, at);
        if (rates[p] != 8000)
            worst = w > worst ? w : worst;
    }
    printf("  junctions: largest deviation from one sine %.1f of 32768\n", worst);
}

static void test_ramps(void)
{
    int16_t a[64], b[64];
    for (int i = 0; i < 64; i++)
        a[i] = b[i] = 10000;
    uint32_t g = 65536, h = 65536;
    cz_audio_scale_ramp(a, 32, &g, 0, 100, 4096);           /* down in 16 frames */
    CHECK(g == 0 && a[0] == 9375 && a[1] == 9375 && a[30] == 0 && a[63] == 0, "%u %d %d", g, a[0], a[30]);
    int32_t acc[64] = { 0 };
    cz_audio_mix_ramp(acc, b, 32, &h, 0, 100, 4096);        /* the same as a mix */
    for (int i = 0; i < 64; i++)
        CHECK(acc[i] == a[i], "at %d: %d %d", i, acc[i], a[i]);
    cz_audio_scale_ramp(b, 32, &h, 65536, 1000, 1);
    CHECK(h == 32000 && b[0] == 152, "up: %u %d", h, b[0]);
    /* eight full-scale streams saturate once, at the end, and cancel exactly */
    int16_t hi[8], lo[8], r[8];
    int32_t s[8] = { 0 };
    for (int i = 0; i < 8; i++) { hi[i] = 32767; lo[i] = -32768; }
    uint32_t one = 65536;
    for (int k = 0; k < 4; k++) cz_audio_mix_ramp(s, hi, 4, &one, 65536, 1, 1);
    cz_audio_sat_block(r, s, 8);
    CHECK(r[0] == 32767 && r[7] == 32767, "sat %d", r[0]);
    for (int k = 0; k < 4; k++) cz_audio_mix_ramp(s, lo, 4, &one, 65536, 1, 1);
    cz_audio_sat_block(r, s, 8);
    CHECK(r[0] == -4, "cancel %d", r[0]);
    for (int k = 0; k < 4; k++) cz_audio_mix_ramp(s, lo, 4, &one, 65536, 1, 1);
    cz_audio_sat_block(r, s, 8);
    CHECK(r[0] == -32768, "sat low %d", r[0]);
}

int main(void)
{
    printf("audio util host tests\n");
    test_tone();
    test_mix_volume();
    test_channels();
    test_ramps();
    test_resampler_junction();
    test_resampler_misc();
    test_resampler_alias();
    test_resampler_quality();
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
