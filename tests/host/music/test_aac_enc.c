/* AAC-LC encoder (lib/codecs/aac_enc.c) against the decoder of lib/codecs, and,
 * with `encode IN.wav OUT.aac BYTES`, an ADTS file for other decoders. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <cz/aac_enc.h>
#include "../../../lib/codecs/aac_priv.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); \
                           printf(__VA_ARGS__); puts(""); } } while (0)
#define LEN (44100 * 4)

static u32 seed = 1;
static float rnd(void) { seed = seed * 1664525u + 1013904223u; return (float)(i32)seed / 2147483648.0f; }

/* signals: the sample of channel c at time n */
static float s_tone(int n, int c, u32 r) { return 12000 * sinf((c ? 0.0f : 1.0f) + 2 * (float)M_PI * (c ? 3000.5f : 997) * (float)n / (float)r); }
static float s_quiet(int n, int c, u32 r) { return s_tone(n, c, r) / 1000; }
static float s_silence(int n, int c, u32 r) { return 0; }
static float s_noise(int n, int c, u32 r) { return 9000 * rnd(); }
static float s_full(int n, int c, u32 r) { return (n / 40 + c) % 2 ? 32767 : -32768; }
static float s_mono(int n, int c, u32 r) { static float v; if (!c) v = 8000 * rnd() + s_tone(n, 0, r) / 2; return v; }
static float s_clicks(int n, int c, u32 r) { int k = n % 9000; return 25000 * expf(-(float)k / 150) * sinf((float)k * 0.7f) + 30 * rnd(); }
static float s_sweep(int n, int c, u32 r) { double t = (double)n / r; return (float)(10000 * sin(2 * M_PI * (100 * t + 1900 * t * t))); }

/* encode, decode; returns the SNR in dB, the worst frame length and mean rate */
static float run(float (*sig)(int, int, u32), u32 rate, int ch, int max, float *kbps, float *pre)
{
    static i16 in[LEN * 2], out[(LEN + 4096) * 2];
    static u8 pkt[1536];
    for (int i = 0; i < LEN; i++)
        for (int c = 0; c < ch; c++)
            in[i * ch + c] = (i16)sig(i, c, rate);
    cz_aac_enc_t *e = cz_aac_enc_new(rate, ch, max);
    czc_aac_cfg_t cfg = { 2, rate == 48000 ? 3 : rate == 44100 ? 4 : 5, (int)rate, ch, ch, false };
    czc_aac_t *d = czc_aac_new(&cfg);
    CHECK(e && d, "no encoder");
    size_t bytes = 0;
    int frames = LEN / 1024;
    for (int f = 0; f < frames; f++) {
        int n = cz_aac_enc_frame(e, in + f * 1024 * ch, pkt, sizeof(pkt));
        CHECK(n > 0 && n <= max, "frame %d: %d bytes", f, n);
        bytes += (size_t)n;
        int r = czc_aac_decode(d, pkt, n, out + f * 1024 * ch);
        CHECK(r == 1024, "frame %d does not decode: %d", f, r);
    }
    double s = 0, x = 0, before = 0;
    for (int i = 0; i < (frames - 2) * 1024 * ch; i++) {
        double a = in[i], b = out[i + CZ_AAC_ENC_DELAY * ch] - a;
        s += a * a;
        x += b * b;
        if (i / ch % 9000 > 8700 && i / ch % 9000 < 8740)
            before += b * b;
    }
    if (kbps)
        *kbps = (float)bytes * 8 * (float)rate / 1024 / (float)frames / 1000;
    if (pre)
        *pre = (float)sqrt(before / (LEN / 9000 * 39 * ch));
    cz_aac_enc_free(e);
    czc_aac_free(d);
    return (float)(10 * log10((s + 1) / (x + 1)));
}

static int encode_file(const char *in, const char *out, int max)
{
    FILE *f = fopen(in, "rb"), *o = fopen(out, "wb");
    static u8 h[44];
    u8 c[8] = { 0 };
    if (!f || !o || fread(h, 1, 36, f) != 36)
        return printf("cannot read %s\n", in), 1;
    while (fread(c, 1, 8, f) == 8 && memcmp(c, "data", 4))
        fseek(f, (long)((c[4] | c[5] << 8 | c[6] << 16) + (c[4] & 1)), SEEK_CUR);
    int ch = h[22], rate = h[24] | h[25] << 8;
    cz_aac_enc_t *e = cz_aac_enc_new((u32)rate, ch, max);
    i16 pcm[2048];
    u8 pkt[7 + 1536];
    clock_t t = 0;
    int nf = 0, bytes = 0;
    while (memset(pcm, 0, sizeof(pcm)), fread(pcm, 2 * (size_t)ch, 1024, f) > 0) {
        clock_t t0 = clock();
        int n = cz_aac_enc_frame(e, pcm, pkt + 7, 1536);
        t += clock() - t0;
        int l = n + 7;
        const u8 a[7] = { 0xFF, 0xF1, (u8)(1 << 6 | (rate == 48000 ? 3 : 4) << 2), (u8)(ch << 6 | l >> 11), (u8)(l >> 3),
                          (u8)(l << 5 | 0x1F), 0xFC };
        memcpy(pkt, a, 7);
        fwrite(pkt, 1, (size_t)l, o);
        nf++;
        bytes += n;
    }
    fclose(o);
    fclose(f);
    cz_aac_enc_free(e);
    printf("%d frames, %.0f kbit/s, %.0fx real time\n", nf, bytes * 8.0 * rate / 1024 / nf / 1000,
           nf * 1024.0 / rate / ((double)t / CLOCKS_PER_SEC));
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "encode"))
        return encode_file(argv[2], argv[3], atoi(argv[4]));
    static const struct { const char *name; float (*f)(int, int, u32); float snr, kbps; } t[] = {
        { "tone", s_tone, 30, 260 }, { "quiet", s_quiet, 10, 100 }, { "silence", s_silence, 0, 10 }, { "noise", s_noise, 8, 290 },
        { "full scale", s_full, 15, 290 }, { "mono", s_mono, 12, 290 }, { "clicks", s_clicks, 15, 290 }, { "sweep", s_sweep, 28, 200 },
    };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(t); i++) {
        float kbps, pre, snr = run(t[i].f, 44100, 2, 740, &kbps, &pre);
        printf("%-10s SNR %5.1f dB, %3.0f kbit/s, rms %.0f before clicks\n", t[i].name, (double)snr, (double)kbps, (double)pre);
        CHECK(snr >= t[i].snr && kbps <= t[i].kbps, "%s", t[i].name);
        if (t[i].f == s_clicks)
            CHECK(pre < 60, "pre-echo");
        CHECK(run(t[i].f, 48000, 1, 300, NULL, NULL) >= t[i].snr - 10, "%s, 48 kHz mono", t[i].name);
        run(t[i].f, 44100, 2, 64, NULL, NULL);          /* far too little: still valid */
        run(t[i].f, 32000, 2, 1536, NULL, NULL);
    }
    CHECK(!cz_aac_enc_new(22050, 2, 500) && !cz_aac_enc_new(44100, 3, 500) && !cz_aac_enc_new(44100, 2, 10), "bad arguments");
    printf("aac encoder: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
