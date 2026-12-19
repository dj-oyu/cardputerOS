/* Host tests for services/player/dsp.c (spectrum, natural sort, helpers). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../../../services/player/dsp.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

static void sine(i16 *buf, int frames, int ch, double freq, double rate, double amp)
{
    for (int i = 0; i < frames; i++)
        for (int c = 0; c < ch; c++)
            buf[i * ch + c] = (i16)lrint(amp * 32767 * sin(2 * M_PI * freq * i / rate));
}

static int argmax(const u8 *b)
{
    int m = 0;
    for (int i = 1; i < CZP_BANDS; i++)
        if (b[i] > b[m]) m = i;
    return m;
}

int main(void)
{
    static czp_spectrum_t sp;
    czp_spectrum_init(&sp);
    printf("band edges:");
    for (int i = 0; i <= CZP_BANDS; i++)
        printf(" %d", sp.edge[i]);
    printf("\n");
    for (int i = 1; i <= CZP_BANDS; i++)
        CHECK(sp.edge[i] > sp.edge[i - 1], "edges increasing");
    CHECK(sp.edge[CZP_BANDS] == CZP_FFT_N / 2, "last edge");

    /* sin / log2 accuracy */
    double maxe = 0;
    for (double x = -6; x < 6; x += 0.01)
        maxe = fmax(maxe, fabs(czp_sinf((float)x) - sin(x)));
    CHECK(maxe < 1e-5, "sin error %g", maxe);
    maxe = 0;
    for (double x = 1e-9; x < 1e9; x *= 1.37)
        maxe = fmax(maxe, fabs(czp_log2f((float)x) - log2(x)));
    CHECK(maxe < 0.01, "log2 error %g", maxe);

    static i16 buf[CZP_FFT_N * 2];
    u8 b[CZP_BANDS];
    /* silence */
    memset(buf, 0, sizeof(buf));
    czp_spectrum_compute(&sp, buf, CZP_FFT_N, 2, b);
    for (int i = 0; i < CZP_BANDS; i++)
        CHECK(b[i] == 0, "silence band %d = %d", i, b[i]);
    /* tones land in the right band and louder is higher */
    const double rate = 44100;
    double freqs[] = { 100, 440, 1000, 3000, 8000, 15000 };
    for (unsigned t = 0; t < sizeof(freqs) / sizeof(freqs[0]); t++) {
        sine(buf, CZP_FFT_N, 2, freqs[t], rate, 0.5);
        czp_spectrum_compute(&sp, buf, CZP_FFT_N, 2, b);
        int bin = (int)(freqs[t] * CZP_FFT_N / rate + 0.5);
        int want = 0;
        while (want < CZP_BANDS - 1 && bin >= sp.edge[want + 1]) want++;
        printf("%6.0f Hz (bin %3d):", freqs[t], bin);
        for (int i = 0; i < CZP_BANDS; i++) printf(" %3d", b[i]);
        printf("\n");
        CHECK(argmax(b) == want, "%g Hz peak in band %d, want %d", freqs[t], argmax(b), want);
        CHECK(b[want] > 200, "%g Hz level %d", freqs[t], b[want]);
        u8 q[CZP_BANDS];
        sine(buf, CZP_FFT_N, 2, freqs[t], rate, 0.05);   /* -20 dB */
        czp_spectrum_compute(&sp, buf, CZP_FFT_N, 2, q);
        CHECK(q[want] < b[want] && q[want] > 60, "%g Hz -20 dB level %d vs %d", freqs[t], q[want], b[want]);
    }
    /* mono input and short input (zero padded) */
    sine(buf, 300, 1, 1000, rate, 0.5);
    czp_spectrum_compute(&sp, buf, 300, 1, b);
    CHECK(argmax(b) == 7, "mono short 1 kHz band %d", argmax(b));

    /* natural sort */
    const char *ord[] = { "01 Intro.mp3", "2 Song.mp3", "10 Song.mp3", "a", "B", "track2", "Track10", "track10b", "z" };
    for (unsigned i = 0; i + 1 < sizeof(ord) / sizeof(ord[0]); i++)
        CHECK(czp_natcmp(ord[i], ord[i + 1]) < 0, "natcmp '%s' < '%s'", ord[i], ord[i + 1]);
    CHECK(czp_natcmp("Abc", "abc") == 0, "case insensitive");
    CHECK(czp_natcmp("x007", "x7") == 0, "leading zeros");

    /* PRNG */
    u32 st = 1, seen0 = 0;
    for (int i = 0; i < 1000; i++)
        if (czp_rand(&st) % 10 == 0) seen0++;
    CHECK(seen0 > 50 && seen0 < 150, "rand distribution %u", seen0);

    /* speed */
    extern u64 cz_time_us(void);
    u64 t0 = cz_time_us();
    for (int i = 0; i < 2000; i++)
        czp_spectrum_compute(&sp, buf, CZP_FFT_N, 2, b);
    printf("spectrum: %.2f us per 512-point frame (host)\n", (double)(cz_time_us() - t0) / 2000);

    printf("player dsp: %d failures\n", failures);
    return failures ? 1 : 0;
}
