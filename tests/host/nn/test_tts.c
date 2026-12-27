/* Host tests of lib/nn/tts.c: the arithmetic against libm and a plain Fourier sum, the rule for whispered vowels, and
 * with the random model of fake_tts.py: the same sound on any cores and in any order, limits, cancelling, damaged files. */
#include "../../../lib/nn/tts.c"
#include <stdio.h>

#define TTS_CHECK 0xb6099690u /* the same as in tests/integration/test_nn.py */

#define CHECK(c)                                                 \
    do {                                                         \
        if (!(c)) {                                              \
            printf("FAILED line %d: %s\n", __LINE__, #c);        \
            exit(1);                                             \
        }                                                        \
    } while (0)

static void arithmetic(void)
{
    double worst[5] = {0};
    for (int i = -200000; i < 200000; i++) {
        float x = (float)i * 0.007f;
        v4 s, c;
        sincos4(all(x), &s, &c);
        worst[0] = fmax(worst[0], fmax(fabs((double)s[1] - sin((double)x)), fabs((double)c[2] - cos((double)x))));
        float e = (float)i * 4e-4f, l = (float)(i + 200001) * 5e-6f, g[4] = {e * 0.1f, -9.0f, 9.0f, 0.0f};
        worst[1] = fmax(worst[1], fabs((double)exp1(e) / exp((double)e) - 1.0));
        worst[2] = fmax(worst[2], fabs((double)log1(l) - log((double)l)));
        double want = (double)g[0] * 0.5 * erfc(-(double)g[0] * sqrt(0.5));
        gelu(g, 4);
        worst[3] = fmax(worst[3], fabs((double)g[0] - want));
        CHECK(fabsf(g[1]) < 1e-6f && g[2] == 9.0f && g[3] == 0.0f);
    }
    for (int n = 256; n <= 512; n *= 2) {
        cz_nn_pool pool = {0};
        fft f;
        float re[512], im[512], a[512], b[512], was[2][512];
        CHECK(fft_init(&f, &pool, n));
        gaussian(5, 0, n, re);
        gaussian(6, 0, n, im);
        memcpy(was[0], re, sizeof(re));
        memcpy(was[1], im, sizeof(im));
        fft_run(&f, re, im, a, b);
        for (int k = 0; k < n; k++) {
            double r = 0, i = 0;
            for (int j = 0; j < n; j++) {
                double w = -2 * M_PI * (double)(j * k % n) / n;
                r += (double)was[0][j] * cos(w) - (double)was[1][j] * sin(w);
                i += (double)was[0][j] * sin(w) + (double)was[1][j] * cos(w);
            }
            worst[4] = fmax(worst[4], fmax(fabs(r - (double)re[k]), fabs(i - (double)im[k])));
        }
        cz_nn_pool_free(&pool);
    }
    printf("sin/cos %.1e, exp %.1e, log %.1e, gelu %.1e, fft %.1e\n", worst[0], worst[1], worst[2], worst[3], worst[4]);
    CHECK(worst[0] < 1e-6 && worst[1] < 4e-7 && worst[2] < 1e-6 && worst[3] < 5e-7 && worst[4] < 1e-4);
    /* the noise: any part alone is the same, and it is normally distributed */
    static float whole[100000], part[64];
    double mean = 0, square = 0;
    gaussian(7, 0, 100000, whole);
    for (int i = 0; i < 100000; i++)
        mean += (double)whole[i] / 1e5, square += (double)whole[i] * (double)whole[i] / 1e5;
    CHECK(fabs(mean) < 0.01 && fabs(square - 1) < 0.02);
    for (int at = 0; at < 40; at += 2) {
        gaussian(7, (uint32_t)at, 38, part);
        CHECK(!memcmp(part, whole + at, 38 * 4));
    }
}

static int parse(const char *text, uint8_t *sym, uint8_t *pitch)
{
    char copy[512];
    int n = 0;
    snprintf(copy, sizeof(copy), "%s", text);
    for (char *w = strtok(copy, " "); w; w = strtok(NULL, " "), n++) {
        size_t e = strlen(w) - 1;
        pitch[n] = 0;
        if (w[e] >= '1' && w[e] <= '3')
            pitch[n] = (uint8_t)(w[e] - '0'), w[e] = 0;
        for (sym[n] = 0; sym[n] < CZ_YOMI_SYMBOLS && strcmp(w, cz_yomi_symbol_name(sym[n])); sym[n]++)
            ;
        CHECK(sym[n] < CZ_YOMI_SYMBOLS);
    }
    return n;
}

static void whispers(const cz_tts *t, const char *text, const char *want)
{
    uint8_t a[64], b[64], p[64];
    mora m[64];
    int n = parse(text, a, p);
    whisper(t, a, p, n, m);
    CHECK(parse(want, b, p) == n);
    if (memcmp(a, b, (size_t)n)) {
        printf("FAILED: %s: ", text);
        for (int i = 0; i < n; i++)
            printf("%s ", cz_yomi_symbol_name(a[i]));
        printf("\n");
        exit(1);
    }
}

/* items in another order, on changing cores */
static void shuffled(int n, cz_nn_fn fn, void *arg)
{
    for (int i = n - 1; i >= 0; i--)
        fn(arg, i, i * 7 % CZ_NN_CORES);
}

static volatile int g_stop;
static int g_left;
static void count_down(void) { g_stop = g_left-- <= 0; }

static const char *const SENTENCE = "<bos> k1 o1 e3 g1 a1 <sp> k1 i1 k2 o2 e3 m1 a1 s1 u1 _ a3 ? <eos>";

int main(int argc, char **argv)
{
    arithmetic();
    FILE *h = argc > 1 ? fopen(argv[1], "rb") : NULL;
    CHECK(h);
    static uint8_t file[4 << 20];
    size_t size = fread(file, 1, sizeof(file), h);
    fclose(h);
    cz_tts *t = cz_tts_open(file, size);
    CHECK(t && cz_tts_voices(t) == 2 && !strcmp(cz_tts_voice(t, 1), "two") && !cz_tts_voice(t, 2));

    whispers(t, "<bos> d1 e1 s1 u1 _ <eos>", "<bos> d1 e1 s1 U _ <eos>");             /* desu */
    whispers(t, "<bos> k1 i1 t2 a2 <eos>", "<bos> k1 I t2 a2 <eos>");                   /* before a voiceless one */
    whispers(t, "<bos> k3 i3 t1 a1 <eos>", "<bos> k3 i3 t1 a1 <eos>");                  /* not where the pitch falls */
    whispers(t, "<bos> k1 i1 cl2 t2 a2 <eos>", "<bos> k1 i1 cl2 t2 a2 <eos>");          /* not before a long consonant */
    whispers(t, "<bos> k1 i1 g2 a2 <eos>", "<bos> k1 i1 g2 a2 <eos>");
    whispers(t, "<bos> k1 u1 ts2 u2 sh2 i2 t2 a2 <eos>", "<bos> k1 U ts2 u2 sh2 I t2 a2 <eos>"); /* never two in a row */
    whispers(t, "<bos> k1 i1 sh2 i2 k2 a2 <eos>", "<bos> k1 i1 sh2 I k2 a2 <eos>");     /* the second before a fricative */
    whispers(t, "<bos> k1 i1 <sp> t2 a2 k2 i2 _ s1 a1 <eos>", "<bos> k1 I <sp> t2 a2 k2 i2 _ s1 a1 <eos>");

    uint8_t sym[600], pitch[600];
    int n = parse(SENTENCE, sym, pitch);
    static int16_t one[64 * CZ_TTS_BLOCK], two[64 * CZ_TTS_BLOCK];
    for (int voice = 0; voice < 2; voice++) {
        cz_tts_job a = {.voice = voice, .seed = 3}, b = {.voice = voice, .seed = 3, .env = {.parallel = shuffled, .cores = CZ_NN_CORES}};
        cz_tts_speech *x, *y;
        cz_tts_info i, j;
        CHECK(!cz_tts_begin(t, &a, sym, pitch, n, &x) && !cz_tts_begin(t, &b, sym, pitch, n, &y));
        cz_tts_describe(x, &i);
        cz_tts_describe(y, &j);
        int blocks = cz_tts_blocks(x), sum = 0;
        CHECK(i.check == j.check && i.frames == j.frames && blocks > 2 && blocks <= 64);
        for (int k = 0; k < n; k++)
            sum += i.lasts[k];
        CHECK(sum == i.frames && cz_tts_samples(x) == sum * CZ_TTS_HOP);
        CHECK(cz_tts_render(x, &a.env, 0, blocks + 5, one) == cz_tts_samples(x));
        for (int at = blocks - 1; at >= 0; at--) /* one at a time, from the end */
            CHECK(cz_tts_render(y, &b.env, at, 1, two + at * CZ_TTS_BLOCK) > 0);
        CHECK(!memcmp(one, two, (size_t)cz_tts_samples(x) * 2));
        CHECK(cz_tts_render(x, &a.env, blocks, 1, one) == 0 && cz_tts_render(x, &a.env, -1, 1, one) == CZ_TTS_EINVAL);
        long loud = 0;
        uint32_t h2 = 2166136261u;
        for (int k = 0; k < cz_tts_samples(x); k++)
            loud += labs(one[k]), h2 = (h2 ^ (uint16_t)one[k]) * 16777619u;
        CHECK(loud / cz_tts_samples(x) > 100);
        printf("voice %d: %d frames, check %08x, sound %08x\n", voice, i.frames, i.check, h2);
        cz_tts_end(x);
        cz_tts_end(y);
        b.speed = 2.0f;
        CHECK(!cz_tts_begin(t, &b, sym, pitch, n, &y) && cz_tts_samples(y) < sum * CZ_TTS_HOP * 2 / 3);
        cz_tts_end(y);
    }
    cz_tts_job job = {0};
    cz_tts_speech *x;
    /* the sentence that tests/integration/test_nn.py has spoken by the kernel */
    uint8_t card[64], high[64];
    int cards = parse("<bos> k1 o1 e3 g1 a1 <sp> k1 i1 k2 o2 e3 m1 a1 s1 u1 _ <eos>", card, high);
    cz_tts_info i;
    CHECK(!cz_tts_begin(t, &job, card, high, cards, &x));
    cz_tts_describe(x, &i);
    printf("on the card: check %08x\n", i.check);
    CHECK(i.check == TTS_CHECK);
    cz_tts_end(x);
    /* what is refused */
    CHECK(cz_tts_begin(t, &job, sym + 1, pitch + 1, n - 1, &x) == CZ_TTS_EINVAL && !x);
    CHECK(cz_tts_begin(t, &job, sym, pitch, n - 1, &x) == CZ_TTS_EINVAL);
    job.voice = 2;
    CHECK(cz_tts_begin(t, &job, sym, pitch, n, &x) == CZ_TTS_EINVAL);
    job.voice = 0;
    CHECK(cz_tts_begin(t, &job, sym, pitch, CZ_TTS_MAX_TOKENS + 1, &x) == CZ_TTS_E2BIG);
    uint8_t bad = pitch[3];
    pitch[3] = 4;
    CHECK(cz_tts_begin(t, &job, sym, pitch, n, &x) == CZ_TTS_EINVAL);
    pitch[3] = bad;
    /* the shortest, and one with more frames than allowed */
    uint8_t s2[3] = {CZ_YOMI_BOS, CZ_YOMI_A, CZ_YOMI_EOS}, p2[3] = {0, 1, 0};
    CHECK(!cz_tts_begin(t, &job, s2, p2, 3, &x) && cz_tts_render(x, &job.env, 0, 64, one) == cz_tts_samples(x));
    cz_tts_end(x);
    /* cancelled at every stage */
    job.env = (cz_nn_env){.yield = count_down, .cancel = &g_stop};
    int stops = 0;
    for (int at = 0;; at += 11, stops++) {
        g_left = at;
        g_stop = 0;
        int r = cz_tts_begin(t, &job, sym, pitch, n, &x);
        if (!r) {
            cz_tts_end(x);
            break;
        }
        CHECK(r == CZ_TTS_ECANCELED && !x);
    }
    CHECK(stops > 10);
    cz_tts_close(t);
    /* damage in the part before the weights, and files that end early */
    uint32_t rnd = 1;
    int opened = 0;
    for (int i = 0; i < 400; i++) {
        uint8_t was[4];
        size_t at[4];
        for (int k = 0; k < 4; k++) {
            at[k] = (rnd = rnd * 1103515245u + 12345u) % 12000;
            was[k] = file[at[k]];
            file[at[k]] = (uint8_t)(rnd >> 13);
        }
        cz_tts *d = cz_tts_open(file, i % 4 ? size : rnd % size);
        opened += d != NULL;
        cz_tts_close(d);
        for (int k = 3; k >= 0; k--)
            file[at[k]] = was[k];
    }
    printf("cancelled at %d places, %d of 400 damaged files opened\nok\n", stops, opened);
    return 0;
}
