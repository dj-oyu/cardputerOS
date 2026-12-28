/* tests/host/nn/test_nn.c: see run.sh */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cz/nn.h>
#include <cz/yomi.h>

static int g_failed;
#define CHECK(ok, ...)                                 \
    do {                                               \
        if (!(ok)) {                                   \
            printf("FAILED %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                       \
            printf("\n");                              \
            g_failed++;                                \
        }                                              \
    } while (0)

static unsigned g_rnd = 7;
static unsigned rnd(void) { return (g_rnd = g_rnd * 1103515245u + 12345u) >> 8; }
static float frnd(void) { return (float)(int)(rnd() % 20001 - 10000) / 10000.0f; }

/* a half with up to 10 bits after the first: exact */
static void half(uint8_t *p, float x)
{
    int e;
    float m = frexpf(fabsf(x), &e); /* 0.5 <= m < 1 */
    unsigned h = x == 0.0f ? 0 : ((unsigned)(e - 1 + 15) << 10) | ((unsigned)(m * 2048.0f) & 1023);
    h |= x < 0.0f ? 0x8000u : 0;
    p[0] = (uint8_t)h, p[1] = (uint8_t)(h >> 8);
}

/* W as Q4_1 and as floats */
static uint8_t *q4(int in, int out, float *w)
{
    uint8_t *data = malloc((size_t)in * out / 32 * 20), *p = data;
    for (int b = 0; b < in * out / 32; b++, p += 20) {
        float d = (float)(1 + rnd() % 64) / 1024.0f, m = -(float)(rnd() % 16) * d;
        half(p, d), half(p + 2, m);
        for (int i = 0; i < 16; i++)
            p[4 + i] = (uint8_t)rnd();
        for (int i = 0; i < 32; i++)
            w[b * 32 + i] = (float)(i < 16 ? p[4 + i] & 15 : p[4 + i - 16] >> 4) * d + m;
    }
    return data;
}

static void linear(int in, int out, int type, int n)
{
    float *w = malloc(sizeof(float) * (size_t)in * out), *bias = malloc(sizeof(float) * (size_t)out);
    float *x = calloc((size_t)n * (in + 8), sizeof(float)), *y = malloc(sizeof(float) * (size_t)n * (out + 3));
    uint8_t *data = NULL;
    if (type == CZ_NN_Q4_1)
        data = q4(in, out, w);
    else
        for (int i = 0; i < in * out; i++)
            w[i] = frnd();
    for (int i = 0; i < out; i++)
        bias[i] = frnd();
    cz_nn_tensor tw = {(const uint8_t *)"w", 1, type, (uint32_t)in, (uint32_t)out, data ? data : (const uint8_t *)w};
    cz_nn_tensor tb = {(const uint8_t *)"b", 1, CZ_NN_F32, (uint32_t)out, 1, (const uint8_t *)bias};
    cz_nn_pool pool = {0};
    cz_nn_linear l;
    CHECK(cz_nn_linear_load(&l, &pool, &tw, &tb), "load %d x %d", in, out);
    void *scratch = malloc(cz_nn_linear_scratch(in, n));
    for (int mode = 0; mode < 3 && !pool.failed; mode++) { /* whole numbers up to 127 (exact), any, any with 16 bits */
        for (int v = 0; v < n; v++) {
            for (int i = 0; i < in; i++)
                x[v * (in + 8) + i] = mode ? frnd() * (float)(v + 1) : (float)(int)(rnd() % 255) - 127.0f;
            if (!mode)
                x[v * (in + 8) + (int)(rnd() % (unsigned)in)] = 127.0f;
        }
        if (mode == 1 && n > 1)
            memset(x + (in + 8), 0, sizeof(float) * (size_t)in); /* a vector of zeros */
        int half_out = (out / 2) & ~3; /* in two pieces, at two places */
        cz_nn_seg seg[2] = {{0, half_out, y, out + 3}, {half_out, out, y + half_out, out + 3}};
        cz_nn_linear_apply(&l, half_out ? seg : seg + 1, half_out ? 2 : 1, x, in + 8, n, scratch, mode == 2);
        double worst = 0.0;
        for (int v = 0; v < n; v++)
            for (int r = 0; r < out; r++) {
                double sum = bias[r], size = 1e-3;
                for (int i = 0; i < in; i++) {
                    sum += (double)w[r * in + i] * x[v * (in + 8) + i];
                    size += fabs((double)w[r * in + i] * x[v * (in + 8) + i]);
                }
                double e = fabs(sum - y[v * (out + 3) + r]) / size;
                worst = e > worst ? e : worst;
            }
        double limit = type != CZ_NN_Q4_1 || mode != 1 ? 2e-4 : 0.05;
        CHECK(worst < limit, "linear %d x %d type %d mode %d: off by %g of the sum", in, out, type, mode, worst);
    }
    cz_nn_pool_free(&pool);
    free(scratch), free(data), free(w), free(bias), free(x), free(y);
}

static void kernels(void)
{
    CHECK(cz_nn_selftest() == 0, "selftest %d", cz_nn_selftest());
    linear(256, 768, CZ_NN_Q4_1, 5);
    linear(1024, 256, CZ_NN_Q4_1, 16);
    linear(256, 1024, CZ_NN_Q4_1, 1);
    linear(96, 256, CZ_NN_Q4_1, 7);
    linear(256, 3, CZ_NN_Q4_1, 2);
    linear(96, 40, CZ_NN_F32, 3);
    linear(256, 2, CZ_NN_F32, 1);
    /* norm */
    float x[64], g[64], b[64], y[64];
    double mean = 0.0, var = 0.0, worst = 0.0;
    for (int i = 0; i < 64; i++)
        x[i] = frnd() * 9.0f, g[i] = frnd(), b[i] = frnd(), mean += x[i] / 64.0;
    for (int i = 0; i < 64; i++)
        var += (x[i] - mean) * (x[i] - mean) / 64.0;
    cz_nn_norm(g, b, x, y, 64);
    for (int i = 0; i < 64; i++)
        worst = fmax(worst, fabs((x[i] - mean) / sqrt(var + 1e-5) * g[i] + b[i] - y[i]));
    CHECK(worst < 1e-5, "norm: %g", worst);
    /* attention: 2 heads of 16, 21 keys, 6 queries, against the sums written out */
    enum { NK = 21, NQ = 6, HEADS = 2, HD = 16, D = HEADS * HD };
    cz_nn_keys keys;
    void *mem = malloc(cz_nn_keys_size(NK, HEADS, HD)), *scratch = malloc(cz_nn_attend_scratch(NK, HEADS, HD));
    static float q[NQ][D], out[NQ][D];
    float *all_q = (float *)q;
    cz_nn_keys_init(&keys, mem, NK, HEADS, HD);
    for (int i = 0; i < NK * D; i++)
        keys.k[i] = frnd() * 3.0f, keys.v[i] = frnd();
    for (int i = 0; i < NQ * D; i++)
        all_q[i] = frnd() * 3.0f;
    cz_nn_keys_pack(&keys);
    cz_nn_attend(&keys, q[0], D, NQ, out[0], D, scratch);
    worst = 0.0;
    for (int i = 0; i < NQ; i++)
        for (int h = 0; h < HEADS; h++) {
            double s[NK], top = -1e30, all = 0.0;
            for (int k = 0; k < NK; k++) {
                s[k] = 0.0;
                for (int d = 0; d < HD; d++)
                    s[k] += (double)q[i][h * HD + d] * keys.k[k * D + h * HD + d] / 4.0;
                top = fmax(top, s[k]);
            }
            for (int k = 0; k < NK; k++)
                all += s[k] = exp(s[k] - top);
            for (int d = 0; d < HD; d++) {
                double sum = 0.0;
                for (int k = 0; k < NK; k++)
                    sum += s[k] / all * keys.v[k * D + h * HD + d];
                worst = fmax(worst, fabs(sum - out[i][h * HD + d]));
            }
        }
    CHECK(worst < 2e-5, "attention: %g", worst);
    free(mem), free(scratch);
    printf("kernels: linear layers of 4 and 32 bits, norm, attention\n");
}

/* items in the opposite order, on changing cores */
static void backwards(int n, cz_nn_fn fn, void *arg)
{
    for (int i = n - 1; i >= 0; i--)
        fn(arg, i, i % CZ_NN_CORES);
}

static volatile int g_cancel;
static int g_yields;
static void yield_then_cancel(void)
{
    if (++g_yields == 3)
        g_cancel = 1;
}

static void model(const char *path)
{
    FILE *file = fopen(path, "rb");
    CHECK(file, "%s", path);
    if (!file)
        return;
    enum { HEAD = 9000 };
    uint8_t *data = calloc(1, 8 << 20), *copy;
    size_t size = fread(data, 1, 8 << 20, file);
    fclose(file);
    copy = malloc(size); /* exactly as long as the file: a read past it is seen */
    memcpy(copy, data, size);
    cz_yomi *y = cz_yomi_open(copy, size, "chibi-yomi-words 2\necho\tエ\n");
    free(copy); /* the model has its own copy */
    CHECK(y, "open");
    cz_yomi_sentence *s = malloc(sizeof(*s)), *t = malloc(sizeof(*t));
    if (y) {
        static const char TEXT[] = "声が聞こえます。Echo ア？";
        cz_yomi_job job = {0};
        const char *p = TEXT;
        CHECK(cz_yomi_read(y, &job, &p, s) == 1 && !strcmp(s->kana, "コエ'ガ/キコエ'マ_ス") && s->end == '.', "first: %s", s->kana);
        CHECK(s->chars == 8 && s->morae == 8 && s->unknown == 0, "%d chars, %d morae", s->chars, s->morae);
        char names[512] = "";
        for (int i = 0; i < s->n_symbols; i++)
            snprintf(names + strlen(names), 16, "%s%d ", cz_yomi_symbol_name(s->symbols[i]), s->pitch[i]);
        /* ko-E' ga / ki-ko-E' ma-su: low, high with the fall, low; _ is the full stop */
        CHECK(!strcmp(names, "<bos>0 k1 o1 e3 g1 a1 <sp>0 k1 i1 k2 o2 e3 m1 a1 s1 u1 _0 <eos>0 "), "symbols: %s", names);
        uint32_t check = s->check;
        CHECK(check == 0x78ec7c25, "check %08x: the sums are not those of the other machines (tests/integration/test_nn.py)", (unsigned)check);
        CHECK(cz_yomi_read(y, &job, &p, t) == 1 && !strcmp(t->kana, "エ'ア") && t->end == '?', "second: %s", t->kana);
        CHECK(cz_yomi_read(y, &job, &p, t) == 0 && !*p, "the end");
        /* the same with work memory of the caller, 16 bits, and the items in another order on four cores */
        job.work_size = cz_yomi_work_size(8, CZ_NN_CORES);
        job.work = malloc(job.work_size);
        job.env.parallel = backwards, job.env.cores = CZ_NN_CORES;
        p = TEXT;
        CHECK(cz_yomi_read(y, &job, &p, t) == 1 && t->check == check && !strcmp(t->kana, s->kana), "another order: %08x, %08x", (unsigned)t->check,
              (unsigned)check);
        job.fine = true;
        p = TEXT;
        CHECK(cz_yomi_read(y, &job, &p, t) == 1 && !strcmp(t->kana, s->kana) && !memcmp(t->pitch, s->pitch, (size_t)s->n_symbols), "16 bits: %s",
              t->kana);
        job.fine = false;
        /* a longer piece than the memory is for: malloc instead, nothing written past the block (it is exactly that long) */
        char longer[600] = "";
        for (int i = 0; i < 100; i++)
            strcat(longer, "声");
        p = longer;
        CHECK(cz_yomi_read(y, &job, &p, t) == 1 && t->chars == 100 && t->morae == 200, "too little work memory: %d morae", t->morae);
        job.max_chars = 8;
        p = longer;
        int pieces = 0;
        while (cz_yomi_read(y, &job, &p, t) == 1)
            pieces++;
        CHECK(pieces == 13, "pieces of 8: %d", pieces);
        free(job.work);
        /* cancelled after three items */
        job = (cz_yomi_job){.env = {.yield = yield_then_cancel, .cancel = &g_cancel}};
        p = TEXT;
        CHECK(cz_yomi_read(y, &job, &p, t) == CZ_YOMI_ECANCELED && g_yields == 3, "cancel after %d", g_yields);
        printf("model: phonemes and pitch, check %08x, memory %u KB + %u KB for 160 characters on 4 cores\n", (unsigned)check,
               (unsigned)(cz_yomi_bytes(y) >> 10), (unsigned)(cz_yomi_work_size(160, 4) >> 10));
    }
    cz_yomi_close(y);
    /* cut off anywhere, and damaged: refused or read as something, never read past the end */
    int opened = 0;
    for (size_t n = 0; n < size; n += n < 10000 ? 97 : 99991) {
        copy = malloc(n ? n : 1);
        memcpy(copy, data, n);
        opened += (y = cz_yomi_open(copy, n, NULL)) != NULL;
        cz_yomi_close(y);
        free(copy);
    }
    CHECK(opened == 0, "%d cut files opened", opened);
    copy = malloc(size);
    for (int i = 0; i < 2000; i++) {
        memcpy(copy, data, size);
        for (int k = 0; k < 2; k++)
            copy[rnd() % HEAD] = (uint8_t)rnd();
        if ((y = cz_yomi_open(copy, size, NULL)) && opened++ < 30) {
            const char *p = "声が";
            cz_yomi_read(y, NULL, &p, t);
        }
        cz_yomi_close(y);
    }
    free(copy);
    free(data), free(s), free(t);
    printf("files: cut ones refused, %d of 2000 damaged ones opened\n", opened);
}

int main(int argc, char **argv)
{
    kernels();
    if (argc > 1)
        model(argv[1]);
    printf(g_failed ? "nn host suite: %d FAILED\n" : "nn host suite: OK\n", g_failed);
    return g_failed ? 1 : 0;
}
