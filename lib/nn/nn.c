/* Small neural networks on the CPU: see cz/nn.h and docs/modules/nn.md.
 *
 * The Cortex-A53 decides the shape of the loops.  It issues two instructions a cycle but only ONE that writes a 128-bit
 * NEON register, a 128-bit load takes two cycles and a 64-bit one a cycle of its own.  So the cost of a loop is its
 * number of NEON instructions, and the best an 8-bit multiply-accumulate (SMLAL: 8 products) can do is 8 products a
 * cycle.  The linear layer below reaches 5.3 by sharing every load between four rows and four vectors:
 *
 *   - weights stay 4-bit (two in a byte: one 64-bit load brings 16), inputs are rounded to 8 bits a vector;
 *   - a row's values are stored so that lane j of a register belongs to block j of the 32-value blocks that share a
 *     scale in Q4_1.  The sums of 8 blocks then grow side by side in one 16-bit register and never need adding up;
 *   - 32 products of 0..15 with -127..127 overflow 16 bits, but the sum the scale applies to, of (q - 8) * x, does not:
 *     the register starts at -8 * (the block's sum of x) and may wrap in between;
 *   - 16 such registers (4 rows x 4 vectors) share the loads of 4 weight and 8 input registers a step.
 *
 * Floats are added in one fixed order and multiply-adds are always fused, by hand, never by the compiler: a host
 * without NEON gets the same bits as the device (tests/host/nn). */
#include <cz/nn.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* no a * b + c behind our back: the plain code would differ from host to device */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#if defined(__aarch64__) && !defined(CZ_NN_PLAIN)
#include <arm_neon.h>
#define NN_NEON 1
#else
#define NN_NEON 0
#endif

#define INLINE static inline __attribute__((always_inline))

INLINE float fma1(float a, float b, float c) { return __builtin_fmaf(a, b, c); }

/* ================================================================ four floats */

#if NN_NEON
typedef float32x4_t f4;
typedef uint32x4_t m4;
INLINE f4 f4_load(const float *p) { return vld1q_f32(p); }
INLINE void f4_store(float *p, f4 v) { vst1q_f32(p, v); }
INLINE f4 f4_all(float x) { return vdupq_n_f32(x); }
INLINE f4 f4_all_at(const float *p) { return vld1q_dup_f32(p); }
INLINE f4 f4_add(f4 a, f4 b) { return vaddq_f32(a, b); }
INLINE f4 f4_sub(f4 a, f4 b) { return vsubq_f32(a, b); }
INLINE f4 f4_mul(f4 a, f4 b) { return vmulq_f32(a, b); }
INLINE f4 f4_fma(f4 acc, f4 a, f4 b) { return vfmaq_f32(acc, a, b); }
#define f4_fma_lane(acc, b, a, l) vfmaq_laneq_f32(acc, b, a, l)
INLINE f4 f4_abs(f4 a) { return vabsq_f32(a); }
INLINE f4 f4_max(f4 a, f4 b) { return vbslq_f32(vcgtq_f32(a, b), a, b); }
INLINE m4 f4_gt(f4 a, f4 b) { return vcgtq_f32(a, b); }
INLINE f4 f4_pick(m4 m, f4 a, f4 b) { return vbslq_f32(m, a, b); }
INLINE float f4_sum(f4 v)
{
    f4 t = vpaddq_f32(v, v);
    return vgetq_lane_f32(t, 0) + vgetq_lane_f32(t, 1);
}
INLINE float f4_top(f4 v)
{
    float a = vgetq_lane_f32(v, 0), b = vgetq_lane_f32(v, 1), c = vgetq_lane_f32(v, 2), d = vgetq_lane_f32(v, 3);
    a = a > b ? a : b;
    c = c > d ? c : d;
    return a > c ? a : c;
}
/* 2^k for the whole number k = v - 0.5 cut towards zero, and that k as a float */
INLINE f4 f4_pow2(f4 v, f4 *k)
{
    int32x4_t i = vcvtq_s32_f32(vsubq_f32(v, vdupq_n_f32(0.5f)));
    *k = vcvtq_f32_s32(i);
    return vreinterpretq_f32_s32(vshlq_n_s32(vaddq_s32(i, vdupq_n_s32(127)), 23));
}
#else
typedef struct {
    float v[4];
} f4;
typedef struct {
    bool v[4];
} m4;
#define EACH for (int i_ = 0; i_ < 4; i_++)
INLINE f4 f4_load(const float *p)
{
    f4 r;
    memcpy(r.v, p, sizeof(r.v));
    return r;
}
INLINE void f4_store(float *p, f4 v) { memcpy(p, v.v, sizeof(v.v)); }
INLINE f4 f4_all(float x) { return (f4){{x, x, x, x}}; }
INLINE f4 f4_all_at(const float *p) { return f4_all(*p); }
INLINE f4 f4_add(f4 a, f4 b)
{
    EACH a.v[i_] += b.v[i_];
    return a;
}
INLINE f4 f4_sub(f4 a, f4 b)
{
    EACH a.v[i_] -= b.v[i_];
    return a;
}
INLINE f4 f4_mul(f4 a, f4 b)
{
    EACH a.v[i_] *= b.v[i_];
    return a;
}
INLINE f4 f4_fma(f4 acc, f4 a, f4 b)
{
    EACH acc.v[i_] = fma1(a.v[i_], b.v[i_], acc.v[i_]);
    return acc;
}
INLINE f4 f4_fma_lane(f4 acc, f4 b, f4 a, int l)
{
    EACH acc.v[i_] = fma1(b.v[i_], a.v[l], acc.v[i_]);
    return acc;
}
INLINE f4 f4_abs(f4 a)
{
    EACH a.v[i_] = fabsf(a.v[i_]);
    return a;
}
INLINE f4 f4_max(f4 a, f4 b)
{
    EACH a.v[i_] = a.v[i_] > b.v[i_] ? a.v[i_] : b.v[i_];
    return a;
}
INLINE m4 f4_gt(f4 a, f4 b)
{
    m4 m;
    EACH m.v[i_] = a.v[i_] > b.v[i_];
    return m;
}
INLINE f4 f4_pick(m4 m, f4 a, f4 b)
{
    EACH a.v[i_] = m.v[i_] ? a.v[i_] : b.v[i_];
    return a;
}
INLINE float f4_sum(f4 v) { return (v.v[0] + v.v[1]) + (v.v[2] + v.v[3]); }
INLINE float f4_top(f4 v)
{
    float a = v.v[0] > v.v[1] ? v.v[0] : v.v[1], c = v.v[2] > v.v[3] ? v.v[2] : v.v[3];
    return a > c ? a : c;
}
INLINE f4 f4_pow2(f4 v, f4 *k)
{
    f4 r;
    EACH
    {
        int32_t i = (int32_t)(v.v[i_] - 0.5f);
        union {
            uint32_t u;
            float f;
        } p = {.u = (uint32_t)(i + 127) << 23};
        k->v[i_] = (float)i;
        r.v[i_] = p.f;
    }
    return r;
}
#endif

/* e^x for x <= 0, to 3e-6; 0 below -30 and for what is not a number.  Sixteen at a time, each step for all of them
 * before the next: the A53 does not look ahead, and a chain of multiply-adds on one register would make it wait. */
#if defined(__clang__)
#define ALL _Pragma("unroll 4") for (int i_ = 0; i_ < 4; i_++)
#else
#define ALL _Pragma("GCC unroll 4") for (int i_ = 0; i_ < 4; i_++)
#endif
INLINE void f4_exp(f4 *x)
{
    m4 in[4];
    f4 k[4], t[4], two[4], p[4];
    ALL in[i_] = f4_gt(x[i_], f4_all(-30.0f));
    ALL t[i_] = f4_mul(f4_pick(in[i_], x[i_], f4_all(-30.0f)), f4_all(1.44269504f));
    ALL two[i_] = f4_pow2(t[i_], &k[i_]);
    ALL t[i_] = f4_sub(t[i_], k[i_]); /* |t| <= 0.5 */
    ALL p[i_] = f4_fma(f4_all(0.00961813f), f4_all(0.00133336f), t[i_]);
    ALL p[i_] = f4_fma(f4_all(0.05550411f), p[i_], t[i_]);
    ALL p[i_] = f4_fma(f4_all(0.24022651f), p[i_], t[i_]);
    ALL p[i_] = f4_fma(f4_all(0.69314718f), p[i_], t[i_]);
    ALL p[i_] = f4_fma(f4_all(1.0f), p[i_], t[i_]);
    ALL x[i_] = f4_pick(in[i_], f4_mul(p[i_], two[i_]), f4_all(0.0f));
}

/* ================================================================ running, memory */

bool cz_nn_run(const cz_nn_env *env, int n, cz_nn_fn fn, void *arg)
{
    if (env && env->cancel && *env->cancel)
        return false;
    if (env && env->parallel) {
        env->parallel(n, fn, arg);
    } else {
        for (int i = 0; i < n; i++) {
            if (env && env->cancel && *env->cancel)
                return false;
            fn(arg, i, 0);
            if (env && env->yield)
                env->yield();
        }
    }
    return !(env && env->cancel && *env->cancel);
}

typedef struct block {
    struct block *next;
} block;

void *cz_nn_pool_alloc(cz_nn_pool *p, size_t n)
{
    block *b = n < ((size_t)1 << 30) ? malloc(n + 128) : NULL;
    if (!b) {
        p->failed = true;
        return NULL;
    }
    b->next = p->blocks;
    p->blocks = b;
    p->bytes += n + 128;
    void *at = (void *)(((uintptr_t)(b + 1) + 63) & ~(uintptr_t)63);
    memset(at, 0, n);
    return at;
}

void cz_nn_pool_free(cz_nn_pool *p)
{
    for (block *b = p->blocks, *next; b; b = next) {
        next = b->next;
        free(b);
    }
    memset(p, 0, sizeof(*p));
}

void cz_nn_arena_init(cz_nn_arena *a, void *mem, size_t size)
{
    size_t skip = mem ? (size_t)(-(uintptr_t)mem & 63) : 0;
    memset(a, 0, sizeof(*a));
    if (mem && size > skip) {
        a->base = (uint8_t *)mem + skip;
        a->size = size - skip;
    }
}

void *cz_nn_alloc(cz_nn_arena *a, size_t n)
{
    n = (n + 63) & ~(size_t)63;
    size_t at = a->used;
    a->used += n;
    a->peak = a->used > a->peak ? a->used : a->peak;
    if (!a->base || a->used > a->size || a->used < at) {
        a->failed = true;
        return NULL;
    }
    return a->base + at;
}

/* ================================================================ the file */

typedef struct {
    const uint8_t *p, *end;
    bool bad;
} reader;

static uint64_t get(reader *r, int n)
{
    uint64_t v = 0;
    if (r->end - r->p < n) {
        r->bad = true;
        return 0;
    }
    memcpy(&v, r->p, (size_t)n);
    r->p += n;
    return v;
}

static const uint8_t *string(reader *r, uint64_t *n)
{
    *n = get(r, 8);
    if (r->bad || *n > (uint64_t)(r->end - r->p)) {
        r->bad = true;
        *n = 0;
        return r->end;
    }
    const uint8_t *s = r->p;
    r->p += *n;
    return s;
}

static const uint8_t SIZE[13] = {1, 1, 2, 2, 4, 4, 4, 1, 0, 0, 8, 8, 8};

static void skip(reader *r, uint32_t type, bool inside)
{
    uint64_t n;
    if (type == 8) {
        string(r, &n);
    } else if (type == 9 && !inside) {
        uint32_t t = (uint32_t)get(r, 4);
        n = get(r, 8);
        if (t < sizeof(SIZE) && SIZE[t]) {
            if (n > (uint64_t)(r->end - r->p) / SIZE[t])
                r->bad = true;
            else
                r->p += n * SIZE[t];
        } else {
            for (; n && !r->bad; n--)
                skip(r, t, true);
        }
    } else if (type < sizeof(SIZE) && SIZE[type]) {
        get(r, SIZE[type]);
    } else {
        r->bad = true;
    }
}

static bool named(const uint8_t *s, uint64_t n, const char *name) { return n == strlen(name) && !memcmp(s, name, (size_t)n); }

bool cz_nn_gguf_find(const cz_nn_gguf *g, const char *key, cz_nn_value *v)
{
    reader r = {g->kv, g->kv_end, false};
    for (uint64_t i = 0; i < g->n_kv && !r.bad; i++) {
        uint64_t len;
        const uint8_t *k = string(&r, &len);
        uint32_t type = (uint32_t)get(&r, 4);
        if (!r.bad && named(k, len, key)) {
            *v = (cz_nn_value){type, type, 1, r.p, r.end};
            if (type == 9) {
                v->elem = (uint32_t)get(&r, 4);
                v->n = get(&r, 8);
                v->p = r.p;
            }
            return !r.bad;
        }
        skip(&r, type, false);
    }
    return false;
}

bool cz_nn_gguf_u32(const cz_nn_gguf *g, const char *key, uint32_t *out)
{
    cz_nn_value v;
    if (!cz_nn_gguf_find(g, key, &v) || v.type != 4 || v.end - v.p < 4)
        return false;
    memcpy(out, v.p, 4);
    return true;
}

bool cz_nn_gguf_f32(const cz_nn_gguf *g, const char *key, float *out)
{
    cz_nn_value v;
    if (!cz_nn_gguf_find(g, key, &v) || v.type != 6 || v.end - v.p < 4)
        return false;
    memcpy(out, v.p, 4);
    return true;
}

bool cz_nn_value_string(cz_nn_value *v, const uint8_t **s, size_t *len)
{
    reader r = {v->p, v->end, false};
    uint64_t n;
    if (v->elem != 8 || !v->n)
        return false;
    *s = string(&r, &n);
    if (r.bad)
        return false;
    *len = (size_t)n;
    v->p = r.p;
    v->n--;
    return true;
}

bool cz_nn_gguf_open(cz_nn_gguf *g, const void *file, size_t size)
{
    reader r = {file, (const uint8_t *)file + size, false};
    memset(g, 0, sizeof(*g));
    if (size < 24 || memcmp(file, "GGUF", 4))
        return false;
    r.p += 8;
    uint64_t nt = get(&r, 8), len;
    g->n_kv = get(&r, 8);
    g->file = file;
    g->size = size;
    g->kv = r.p;
    if (nt > size / 32 || nt > 65536 || g->n_kv > size / 12) /* an entry of either list is longer than that */
        return false;
    for (uint64_t i = 0; i < g->n_kv && !r.bad; i++) {
        string(&r, &len);
        skip(&r, (uint32_t)get(&r, 4), false);
    }
    if (r.bad)
        return false;
    g->kv_end = r.p;
    uint32_t align = 32;
    if (cz_nn_gguf_u32(g, "general.alignment", &align) && (align < 1 || align > 4096 || (align & (align - 1))))
        return false;
    g->tensors = calloc(nt ? (size_t)nt : 1, sizeof(*g->tensors));
    if (!g->tensors)
        return false;
    g->n_tensors = (int)nt;
    for (int i = 0; i < g->n_tensors && !r.bad; i++) {
        cz_nn_tensor *t = &g->tensors[i];
        t->name = string(&r, &len);
        t->name_len = (uint32_t)len;
        uint64_t nd = get(&r, 4), a = get(&r, 8), b = nd == 2 ? get(&r, 8) : 1, type = get(&r, 4), off = get(&r, 8);
        bool blocks = type == CZ_NN_Q4_1 || type == CZ_NN_Q8_0;
        if (nd < 1 || nd > 2 || a < 1 || a > 1 << 20 || b < 1 || b > 1 << 20 || len > 255 ||
            (!blocks && type != CZ_NN_F32 && type != CZ_NN_F16) || (blocks && a % 32) || off > size)
            r.bad = true;
        t->cols = (uint32_t)a;
        t->rows = (uint32_t)b;
        t->type = (int)type;
        t->data = (const uint8_t *)(uintptr_t)off;
    }
    uint64_t data = ((uint64_t)(r.p - g->file) + align - 1) / align * align;
    for (int i = 0; i < g->n_tensors && !r.bad; i++) {
        cz_nn_tensor *t = &g->tensors[i];
        uint64_t off = (uint64_t)(uintptr_t)t->data, need = (uint64_t)t->cols * t->rows;
        need = t->type == CZ_NN_Q4_1 ? need / 32 * 20 : t->type == CZ_NN_Q8_0 ? need / 32 * 34 : t->type == CZ_NN_F16 ? need * 2 : need * 4;
        if (data > size || off > size - data || need > size - data - off)
            r.bad = true;
        else
            t->data = g->file + data + off;
    }
    if (r.bad)
        cz_nn_gguf_close(g);
    return !r.bad;
}

void cz_nn_gguf_close(cz_nn_gguf *g)
{
    free(g->tensors);
    memset(g, 0, sizeof(*g));
}

const cz_nn_tensor *cz_nn_gguf_tensor(const cz_nn_gguf *g, const char *name)
{
    for (int i = 0; i < g->n_tensors; i++)
        if (named(g->tensors[i].name, g->tensors[i].name_len, name))
            return &g->tensors[i];
    return NULL;
}

static float half(const uint8_t *p)
{
    uint32_t h = (uint32_t)(p[0] | p[1] << 8), s = (h & 0x8000) << 16, m = h & 0x7fff;
    union {
        uint32_t u;
        float f;
    } v = {.u = m << 13};
    if (m >= 0x7c00)
        v.u |= 0x7f800000; /* infinity, not a number */
    else
        v.f *= 0x1p112f; /* also right for the small ones without a leading 1 */
    v.u |= s;
    return v.f;
}

void cz_nn_row(const cz_nn_tensor *t, uint32_t i, float *out)
{
    size_t n = t->cols;
    if (t->type == CZ_NN_F32) {
        memcpy(out, t->data + (size_t)i * n * 4, n * 4);
    } else if (t->type == CZ_NN_F16) {
        for (size_t k = 0; k < n; k++)
            out[k] = half(t->data + ((size_t)i * n + k) * 2);
    } else if (t->type == CZ_NN_Q8_0) {
        const uint8_t *p = t->data + (size_t)i * (n / 32) * 34;
        for (size_t k = 0; k < n; k += 32, p += 34) {
            float d = half(p);
            for (int j = 0; j < 32; j++)
                out[k + j] = (float)(int8_t)p[2 + j] * d;
        }
    } else {
        const uint8_t *p = t->data + (size_t)i * (n / 32) * 20;
        for (size_t k = 0; k < n; k += 32, p += 20) {
            float d = half(p), m = half(p + 2), v[16];
            for (int j = 0; j < 16; j++)
                v[j] = (float)j * d + m;
            for (int j = 0; j < 16; j++) {
                out[k + j] = v[p[4 + j] & 15];
                out[k + j + 16] = v[p[4 + j] >> 4];
            }
        }
    }
}

/* ================================================================ linear layers */

enum { STEP = 32, GROUP = 16 * STEP, SCALES = 64 }; /* bytes of a step and of a group of four rows; its scales and offsets */

bool cz_nn_linear_load(cz_nn_linear *l, cz_nn_pool *pool, const cz_nn_tensor *w, const cz_nn_tensor *bias)
{
    memset(l, 0, sizeof(*l));
    if (!w || (bias && (bias->type != CZ_NN_F32 || bias->cols != w->rows || bias->rows != 1)) || w->rows > 1 << 16 || w->cols > 1 << 16)
        return false;
    int in = (int)w->cols, out = (int)w->rows, quads = (out + 3) / 4;
    float *b = cz_nn_pool_alloc(pool, (size_t)out * 4);
    if (!b)
        return false;
    if (bias)
        memcpy(b, bias->data, (size_t)out * 4);
    l->in = in;
    l->out = out;
    l->bias = b;
    if (w->type == CZ_NN_Q4_1) {
        int blocks = in / 32, groups = (blocks + 7) / 8;
        uint8_t *to = cz_nn_pool_alloc(pool, (size_t)quads * (size_t)groups * GROUP);
        uint16_t *sc = cz_nn_pool_alloc(pool, (size_t)quads * (size_t)groups * SCALES * 2);
        if (!to || !sc)
            return false;
        for (int r = 0; r < out; r++) {
            const uint8_t *p = w->data + (size_t)r * (size_t)blocks * 20;
            for (int k = 0; k < blocks; k++, p += 20) {
                size_t g = (size_t)(r / 4) * (size_t)groups + (size_t)(k / 8);
                int at = (r & 3) * 8 + (k & 7);
                sc[g * SCALES + (size_t)at] = (uint16_t)(p[0] | p[1] << 8);
                sc[g * SCALES + 32 + (size_t)at] = (uint16_t)(p[2] | p[3] << 8);
                for (int e = 0; e < 16; e++)
                    to[g * GROUP + (size_t)(e * STEP + at)] = p[4 + e];
            }
        }
        l->groups = groups;
        l->w = to;
        l->sc = sc;
    } else {
        int in4 = (in + 3) & ~3, out16 = (out + 15) & ~15;
        float *wt = cz_nn_pool_alloc(pool, (size_t)in4 * (size_t)out16 * 4), *row = malloc((size_t)in * 4);
        if (!wt || !row) {
            free(row);
            return false;
        }
        for (int r = 0; r < out; r++) {
            cz_nn_row(w, (uint32_t)r, row);
            for (int k = 0; k < in; k++)
                wt[(size_t)k * (size_t)out16 + (size_t)r] = row[k];
        }
        free(row);
        l->wt = wt;
    }
    return true;
}

/* n vectors rounded to 8 bits, as the weights want them */
typedef struct {
    int8_t *x;    /* [n][groups][32 values][8 blocks] */
    int16_t *neg; /* [n][groups][8]: -8 * the sum of a block */
    float *sum;   /* [n][groups][8]: the sum of a block */
    float *scale; /* [n] */
    float *by;    /* [n]: what the values were multiplied by */
} q8;

static size_t q8_bytes(int groups, int n) { return (((size_t)groups * (256 + 16 + 32) + 8) * (size_t)n + 63) & ~(size_t)63; }

static void q8_at(q8 *q, void *mem, int groups, int n)
{
    q->x = mem;
    q->neg = (int16_t *)(q->x + (size_t)groups * 256 * (size_t)n);
    q->sum = (float *)(q->neg + (size_t)groups * 8 * (size_t)n);
    q->scale = q->sum + (size_t)groups * 8 * (size_t)n;
    q->by = q->scale + n;
}

/* The largest size of a value; 0: none is a number (or all are 0, or one is infinite). */
static float top_c(const float *x, int in)
{
    float top = 0.0f;
    bool bad = false;
    for (int i = 0; i < in; i++) {
        float a = fabsf(x[i]);
        bad |= a != a;
        top = a > top ? a : top;
    }
    return bad || !(top < 3e38f) ? 0.0f : top;
}

/* n values (a multiple of 8) times by, to the nearest whole number, halves to the even one */
static void round8_c(const float *x, int n, float by, int8_t *to)
{
    for (int i = 0; i < n; i++) {
        float r = x[i] * by + 12582912.0f; /* 1.5 * 2^23 */
        to[i] = (int8_t)(int)(r - 12582912.0f);
    }
}

#if NN_NEON
static float top_neon(const float *x, int in)
{
    f4 t0 = vdupq_n_f32(0.0f), t1 = t0;
    for (int i = 0; i < in; i += 8) { /* FMAX keeps what is not a number */
        t0 = vmaxq_f32(t0, vabsq_f32(vld1q_f32(x + i)));
        t1 = vmaxq_f32(t1, vabsq_f32(vld1q_f32(x + i + 4)));
    }
    float top = vmaxvq_f32(vmaxq_f32(t0, t1));
    return top < 3e38f ? top : 0.0f;
}

static void round8_neon(const float *x, int n, float by_, int8_t *to)
{
    f4 by = vdupq_n_f32(by_);
    for (int i = 0; i < n; i += 8) {
        int32x4_t a = vcvtnq_s32_f32(vmulq_f32(vld1q_f32(x + i), by)), b = vcvtnq_s32_f32(vmulq_f32(vld1q_f32(x + i + 4), by));
        vst1_s8(to + i, vmovn_s16(vcombine_s16(vmovn_s32(a), vmovn_s32(b))));
    }
}
#endif

/* vector v of q: x, of in values (a multiple of 32) */
/* by: 0: the vector's own scale (its largest value becomes 127), else that factor (the values times it stay within 127) */
static void quantise(q8 *q, int v, int groups, const float *x, int in, bool plain, float fixed)
{
    int8_t whole[256] __attribute__((aligned(16)));
    int8_t *to = q->x + (size_t)v * (size_t)groups * 256;
    int16_t *neg = q->neg + (size_t)v * (size_t)groups * 8;
    float *sum = q->sum + (size_t)v * (size_t)groups * 8;
#if NN_NEON
    float top = plain ? top_c(x, in) : top_neon(x, in);
#else
    float top = top_c(x, in);
#endif
    float by = top > 0.0f ? 127.0f / top : 0.0f;
    q->scale[v] = top / 127.0f;
    if (fixed != 0.0f) {
        by = top > 0.0f ? fixed : 0.0f;
        q->scale[v] = 1.0f / fixed;
    }
    q->by[v] = by;
    for (int g = 0; g < groups; g++, to += 256, neg += 8, sum += 8) {
        int n = in - g * 256 < 256 ? in - g * 256 : 256;
        if (n < 256)
            memset(whole, 0, sizeof(whole));
#if NN_NEON
        if (!plain)
            round8_neon(x + g * 256, n, by, whole);
        else
#endif
            round8_c(x + g * 256, n, by, whole);
        (void)plain;
        for (int j = 0; j < 8; j++) {
            int all = 0;
            for (int e = 0; e < 32; e++) {
                int8_t value = whole[j * 32 + e];
                to[e * 8 + j] = value;
                all += value;
            }
            neg[j] = (int16_t)(-8 * all);
            sum[j] = (float)all;
        }
    }
}

/* The scales d and offsets m of four rows as floats: d, and m + 8 d (the tile multiplies q - 8).  They stay 16-bit in memory, as in the
 * file, and are widened once for all the vectors of a call. */
static void widen(const uint16_t *sc, int groups, float *to, bool plain)
{
#if NN_NEON
    if (!plain) {
        for (int g = 0; g < groups; g++, sc += SCALES, to += SCALES)
            for (int i = 0; i < 32; i += 8) {
                float32x4_t d0 = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(sc + i))), d1 = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(sc + i + 4))),
                            m0 = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(sc + 32 + i))),
                            m1 = vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(sc + 36 + i)));
                const float32x4_t eight = vdupq_n_f32(8.0f);
                vst1q_f32(to + i, d0);
                vst1q_f32(to + i + 4, d1);
                vst1q_f32(to + 32 + i, vfmaq_f32(m0, d0, eight));
                vst1q_f32(to + 36 + i, vfmaq_f32(m1, d1, eight));
            }
        return;
    }
#endif
    (void)plain;
    for (int g = 0; g < groups; g++, sc += SCALES, to += SCALES)
        for (int i = 0; i < 32; i++) {
            const uint8_t d[2] = {(uint8_t)sc[i], (uint8_t)(sc[i] >> 8)}, m[2] = {(uint8_t)sc[32 + i], (uint8_t)(sc[32 + i] >> 8)};
            to[i] = half(d);
            to[32 + i] = half(m) + 8.0f * to[i]; /* 8 d is exact: the same as fused */
        }
}

/* Four rows (w, sc: all their groups) times four vectors -> out[row * 4 + vector], before the vector's scale. */
static void tile_c(const uint8_t *w, const float *sc, int groups, const int8_t *const x[4], const int16_t *const neg[4],
                   const float *const sum[4], float *out)
{
    f4 f[16];
    for (int i = 0; i < 16; i++)
        f[i] = f4_all(0.0f);
    for (int g = 0; g < groups; g++, w += GROUP, sc += SCALES) {
        int32_t s[4][4][8];
        for (int r = 0; r < 4; r++)
            for (int v = 0; v < 4; v++)
                for (int j = 0; j < 8; j++)
                    s[r][v][j] = neg[v][g * 8 + j];
        for (int e = 0; e < 16; e++)
            for (int r = 0; r < 4; r++)
                for (int j = 0; j < 8; j++) {
                    int b = w[e * STEP + r * 8 + j], lo = b & 15, hi = b >> 4;
                    for (int v = 0; v < 4; v++)
                        s[r][v][j] += lo * x[v][g * 256 + e * 8 + j] + hi * x[v][g * 256 + (e + 16) * 8 + j];
                }
        for (int r = 0; r < 4; r++)
            for (int v = 0; v < 4; v++) {
                float t[8];
                for (int j = 0; j < 8; j++)
                    t[j] = (float)(int16_t)s[r][v][j];
                f4 a = f[r * 4 + v];
                a = f4_fma(a, f4_load(t), f4_load(sc + r * 8));
                a = f4_fma(a, f4_load(t + 4), f4_load(sc + r * 8 + 4));
                a = f4_fma(a, f4_load(sum[v] + g * 8), f4_load(sc + 32 + r * 8));
                a = f4_fma(a, f4_load(sum[v] + g * 8 + 4), f4_load(sc + 32 + r * 8 + 4));
                f[r * 4 + v] = a;
            }
    }
    for (int i = 0; i < 16; i++)
        out[i] = f4_sum(f[i]);
}

#if NN_NEON
static void tile_neon(const uint8_t *w, const float *sc, int groups, const int8_t *const x[4], const int16_t *const neg[4],
                      const float *const sum[4], float *out)
{
    f4 f[16];
    const uint8x8_t low = vdup_n_u8(15);
    for (int i = 0; i < 16; i++)
        f[i] = vdupq_n_f32(0.0f);
    for (int g = 0; g < groups; g++, sc += SCALES) {
        const int8_t *x0 = x[0] + g * 256, *x1 = x[1] + g * 256, *x2 = x[2] + g * 256, *x3 = x[3] + g * 256;
        int16x8_t a00, a01, a02, a03, a10, a11, a12, a13, a20, a21, a22, a23, a30, a31, a32, a33;
        a00 = a10 = a20 = a30 = vld1q_s16(neg[0] + g * 8);
        a01 = a11 = a21 = a31 = vld1q_s16(neg[1] + g * 8);
        a02 = a12 = a22 = a32 = vld1q_s16(neg[2] + g * 8);
        a03 = a13 = a23 = a33 = vld1q_s16(neg[3] + g * 8);
        for (int e = 0; e < 16; e++, w += STEP) {
            uint8x8_t b0 = vld1_u8(w), b1 = vld1_u8(w + 8), b2 = vld1_u8(w + 16), b3 = vld1_u8(w + 24);
            int8x8_t l0 = vreinterpret_s8_u8(vand_u8(b0, low)), l1 = vreinterpret_s8_u8(vand_u8(b1, low)),
                     l2 = vreinterpret_s8_u8(vand_u8(b2, low)), l3 = vreinterpret_s8_u8(vand_u8(b3, low));
            int8x8_t h0 = vreinterpret_s8_u8(vshr_n_u8(b0, 4)), h1 = vreinterpret_s8_u8(vshr_n_u8(b1, 4)),
                     h2 = vreinterpret_s8_u8(vshr_n_u8(b2, 4)), h3 = vreinterpret_s8_u8(vshr_n_u8(b3, 4));
            int8x8_t t;
#define VECTOR(v, xv)                         \
    t = vld1_s8(xv + e * 8);                  \
    a0##v = vmlal_s8(a0##v, l0, t);           \
    a1##v = vmlal_s8(a1##v, l1, t);           \
    a2##v = vmlal_s8(a2##v, l2, t);           \
    a3##v = vmlal_s8(a3##v, l3, t);           \
    t = vld1_s8(xv + e * 8 + 128);            \
    a0##v = vmlal_s8(a0##v, h0, t);           \
    a1##v = vmlal_s8(a1##v, h1, t);           \
    a2##v = vmlal_s8(a2##v, h2, t);           \
    a3##v = vmlal_s8(a3##v, h3, t);
            VECTOR(0, x0)
            VECTOR(1, x1)
            VECTOR(2, x2)
            VECTOR(3, x3)
#undef VECTOR
        }
        f4 s0 = vld1q_f32(sum[0] + g * 8), s1 = vld1q_f32(sum[1] + g * 8), s2 = vld1q_f32(sum[2] + g * 8), s3 = vld1q_f32(sum[3] + g * 8);
        f4 u0 = vld1q_f32(sum[0] + g * 8 + 4), u1 = vld1q_f32(sum[1] + g * 8 + 4), u2 = vld1q_f32(sum[2] + g * 8 + 4),
           u3 = vld1q_f32(sum[3] + g * 8 + 4);
/* The A53 runs in order and a multiply-add waits 4 cycles for the sum before it: four sums take turns. */
#define ROW(r)                                                                                                     \
    {                                                                                                              \
        f4 d0 = vld1q_f32(sc + r * 8), d1 = vld1q_f32(sc + r * 8 + 4), m0 = vld1q_f32(sc + 32 + r * 8),           \
           m1 = vld1q_f32(sc + 32 + r * 8 + 4);                                                                    \
        f4 p0 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(a##r##0))), p1 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(a##r##1))), \
           p2 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(a##r##2))), p3 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(a##r##3))); \
        f4 q0 = vcvtq_f32_s32(vmovl_high_s16(a##r##0)), q1 = vcvtq_f32_s32(vmovl_high_s16(a##r##1)),              \
           q2 = vcvtq_f32_s32(vmovl_high_s16(a##r##2)), q3 = vcvtq_f32_s32(vmovl_high_s16(a##r##3));              \
        f4 k0 = f[r * 4], k1 = f[r * 4 + 1], k2 = f[r * 4 + 2], k3 = f[r * 4 + 3];                                \
        k0 = vfmaq_f32(k0, p0, d0), k1 = vfmaq_f32(k1, p1, d0), k2 = vfmaq_f32(k2, p2, d0), k3 = vfmaq_f32(k3, p3, d0); \
        k0 = vfmaq_f32(k0, q0, d1), k1 = vfmaq_f32(k1, q1, d1), k2 = vfmaq_f32(k2, q2, d1), k3 = vfmaq_f32(k3, q3, d1); \
        k0 = vfmaq_f32(k0, s0, m0), k1 = vfmaq_f32(k1, s1, m0), k2 = vfmaq_f32(k2, s2, m0), k3 = vfmaq_f32(k3, s3, m0); \
        k0 = vfmaq_f32(k0, u0, m1), k1 = vfmaq_f32(k1, u1, m1), k2 = vfmaq_f32(k2, u2, m1), k3 = vfmaq_f32(k3, u3, m1); \
        f[r * 4] = k0, f[r * 4 + 1] = k1, f[r * 4 + 2] = k2, f[r * 4 + 3] = k3;                                   \
    }
        ROW(0)
        ROW(1)
        ROW(2)
        ROW(3)
#undef ROW
    }
    for (int r = 0; r < 4; r++) /* (v0 + v1) + (v2 + v3) of each, as f4_sum */
        vst1q_f32(out + r * 4, vpaddq_f32(vpaddq_f32(f[r * 4], f[r * 4 + 1]), vpaddq_f32(f[r * 4 + 2], f[r * 4 + 3])));
}
#define tile tile_neon
#else
#define tile tile_c
#endif

size_t cz_nn_linear_scratch(int in, int n)
{
    int in4 = (in + 3) & ~3;
    int groups = (in / 32 + 7) / 8;
    size_t q = 2 * q8_bytes(groups, n) + (size_t)in * 4 + (size_t)groups * SCALES * 4, f = (size_t)(4 * in4 + 64) * 4;
    return (q > f ? q : f) + 64;
}

static void apply_float(const cz_nn_linear *l, const cz_nn_seg *seg, int nseg, const float *x, ptrdiff_t xstride, int n, float *t)
{
    int in4 = (l->in + 3) & ~3, out16 = (l->out + 15) & ~15;
    float *c[4] = {t, t + 16, t + 32, t + 48}, *copy = t + 64;
    for (int v0 = 0; v0 < n; v0 += 4) {
        const float *a[4];
        for (int i = 0; i < 4; i++) {
            a[i] = x + (ptrdiff_t)(v0 + i < n ? v0 + i : v0) * xstride;
            if (l->in & 3) { /* the last values would be read past the end */
                memset(copy + i * in4, 0, (size_t)in4 * 4);
                memcpy(copy + i * in4, a[i], (size_t)l->in * 4);
                a[i] = copy + i * in4;
            }
        }
        for (int s = 0; s < nseg; s++)
            for (int p = seg[s].r0 / 16; p * 16 < seg[s].r1; p++) {
                cz_nn_gemm(a, in4, l->wt + p * 16, out16, c, false);
                for (int i = 0; i < 4 && v0 + i < n; i++)
                    for (int r = p * 16 < seg[s].r0 ? seg[s].r0 : p * 16; r < p * 16 + 16 && r < seg[s].r1; r++)
                        seg[s].y[(ptrdiff_t)(v0 + i) * seg[s].stride + (r - seg[s].r0)] = c[i][r - p * 16] + l->bias[r];
            }
    }
}

static void apply(const cz_nn_linear *l, const cz_nn_seg *seg, int nseg, const float *x, ptrdiff_t xstride, int n, void *scratch,
                  bool fine, bool plain)
{
    if (!l->groups) {
        apply_float(l, seg, nseg, x, xstride, n, scratch);
        return;
    }
    q8 q, q2;
    q8_at(&q, scratch, l->groups, n);
    q8_at(&q2, (uint8_t *)scratch + q8_bytes(l->groups, n), l->groups, n);
    float *rest = (float *)((uint8_t *)scratch + 2 * q8_bytes(l->groups, n)), *sc = rest + l->in;
    for (int v = 0; v < n; v++) {
        const float *xv = x + (ptrdiff_t)v * xstride;
        quantise(&q, v, l->groups, xv, l->in, plain, 0.0f);
        if (fine) { /* what the rounding left, in 254ths of a step: 8 more bits */
            for (int i = 0; i < l->in; i++) {
                float t = xv[i] * q.by[v], r = t + 12582912.0f;
                rest[i] = t - (r - 12582912.0f);
            }
            quantise(&q2, v, l->groups, rest, l->in, plain, 254.0f);
            q2.scale[v] = q.scale[v] / 254.0f;
        }
    }
    for (int s = 0; s < nseg; s++) {
        float *y = seg[s].y;
        ptrdiff_t stride = seg[s].stride;
        for (int r0 = seg[s].r0; r0 < seg[s].r1; r0 += 4) {
            const uint8_t *w = l->w + (size_t)(r0 / 4) * (size_t)l->groups * GROUP;
            const float *bias = l->bias + r0;
            widen(l->sc + (size_t)(r0 / 4) * (size_t)l->groups * SCALES, l->groups, sc, plain);
            int rows = seg[s].r1 - r0 < 4 ? seg[s].r1 - r0 : 4;
            for (int v0 = 0; v0 < n; v0 += 4) {
                const int8_t *xs[4];
                const int16_t *neg[4];
                const float *sum[4];
                float out[16];
                for (int i = 0; i < 4; i++) {
                    size_t v = (size_t)(v0 + i < n ? v0 + i : v0);
                    xs[i] = q.x + v * (size_t)l->groups * 256;
                    neg[i] = q.neg + v * (size_t)l->groups * 8;
                    sum[i] = q.sum + v * (size_t)l->groups * 8;
                }
#if NN_NEON
                if (!plain)
                    tile_neon(w, sc, l->groups, xs, neg, sum, out);
                else
#endif
                    tile_c(w, sc, l->groups, xs, neg, sum, out);
                for (int i = 0; i < 4 && v0 + i < n; i++) {
                    float *to = y + (ptrdiff_t)(v0 + i) * stride + (r0 - seg[s].r0), by = q.scale[v0 + i];
                    for (int r = 0; r < rows; r++)
                        to[r] = fma1(out[r * 4 + i], by, bias[r]);
                }
                if (!fine)
                    continue;
                for (int i = 0; i < 4; i++) {
                    size_t v = (size_t)(v0 + i < n ? v0 + i : v0);
                    xs[i] = q2.x + v * (size_t)l->groups * 256;
                    neg[i] = q2.neg + v * (size_t)l->groups * 8;
                    sum[i] = q2.sum + v * (size_t)l->groups * 8;
                }
#if NN_NEON
                if (!plain)
                    tile_neon(w, sc, l->groups, xs, neg, sum, out);
                else
#endif
                    tile_c(w, sc, l->groups, xs, neg, sum, out);
                for (int i = 0; i < 4 && v0 + i < n; i++) {
                    float *to = y + (ptrdiff_t)(v0 + i) * stride + (r0 - seg[s].r0), by = q2.scale[v0 + i];
                    for (int r = 0; r < rows; r++)
                        to[r] = fma1(out[r * 4 + i], by, to[r]);
                }
            }
        }
    }
}

void cz_nn_linear_apply(const cz_nn_linear *l, const cz_nn_seg *seg, int nseg, const float *x, ptrdiff_t xstride, int n, void *scratch,
                        bool fine)
{
    apply(l, seg, nseg, x, xstride, n, scratch, fine, false);
}

/* ================================================================ the rest */

void cz_nn_norm(const float *gain, const float *bias, const float *x, float *y, int d)
{
    f4 s0 = f4_all(0.0f), s1 = s0, s2 = s0, s3 = s0;
    for (int i = 0; i < d; i += 16) {
        s0 = f4_add(s0, f4_load(x + i));
        s1 = f4_add(s1, f4_load(x + i + 4));
        s2 = f4_add(s2, f4_load(x + i + 8));
        s3 = f4_add(s3, f4_load(x + i + 12));
    }
    f4 mean = f4_all(f4_sum(f4_add(f4_add(s0, s1), f4_add(s2, s3))) / (float)d);
    s0 = s1 = s2 = s3 = f4_all(0.0f);
    for (int i = 0; i < d; i += 16) {
        f4 a = f4_sub(f4_load(x + i), mean), b = f4_sub(f4_load(x + i + 4), mean), c = f4_sub(f4_load(x + i + 8), mean),
           e = f4_sub(f4_load(x + i + 12), mean);
        s0 = f4_fma(s0, a, a);
        s1 = f4_fma(s1, b, b);
        s2 = f4_fma(s2, c, c);
        s3 = f4_fma(s3, e, e);
    }
    f4 by = f4_all(1.0f / sqrtf(f4_sum(f4_add(f4_add(s0, s1), f4_add(s2, s3))) / (float)d + 1e-5f));
    for (int i = 0; i < d; i += 16) {
        f4 t[4];
        ALL t[i_] = f4_sub(f4_load(x + i + 4 * i_), mean);
        ALL t[i_] = f4_mul(t[i_], by);
        ALL t[i_] = f4_fma(f4_load(bias + i + 4 * i_), t[i_], f4_load(gain + i + 4 * i_));
        ALL f4_store(y + i + 4 * i_, t[i_]);
    }
}

void cz_nn_gemm(const float *const a[4], int n, const float *b, ptrdiff_t bs, float *const c[4], bool add)
{
    f4 c00, c01, c02, c03, c10, c11, c12, c13, c20, c21, c22, c23, c30, c31, c32, c33;
    if (add) {
#define ROW(r) c##r##0 = f4_load(c[r]), c##r##1 = f4_load(c[r] + 4), c##r##2 = f4_load(c[r] + 8), c##r##3 = f4_load(c[r] + 12);
        ROW(0) ROW(1) ROW(2) ROW(3)
#undef ROW
    } else {
        c00 = c01 = c02 = c03 = c10 = c11 = c12 = c13 = c20 = c21 = c22 = c23 = c30 = c31 = c32 = c33 = f4_all(0.0f);
    }
    /* 16 sums take turns, one value of a at a time.  Measured on the A53 for 4096 products: 2.14 us like this, 2.23 with
     * four values of a loaded at once, 2.33 with each value copied to a whole register first. */
    for (int k = 0; k < n; k++) {
        const float *p = b + (ptrdiff_t)k * bs;
        f4 b0 = f4_load(p), b1 = f4_load(p + 4), b2 = f4_load(p + 8), b3 = f4_load(p + 12);
#define ROW(r)                             \
    {                                      \
        f4 ar = f4_all_at(a[r] + k);       \
        c##r##0 = f4_fma(c##r##0, b0, ar); \
        c##r##1 = f4_fma(c##r##1, b1, ar); \
        c##r##2 = f4_fma(c##r##2, b2, ar); \
        c##r##3 = f4_fma(c##r##3, b3, ar); \
    }
        ROW(0) ROW(1) ROW(2) ROW(3)
#undef ROW
    }
#define ROW(r) f4_store(c[r], c##r##0), f4_store(c[r] + 4, c##r##1), f4_store(c[r] + 8, c##r##2), f4_store(c[r] + 12, c##r##3);
    ROW(0) ROW(1) ROW(2) ROW(3)
#undef ROW
}

size_t cz_nn_keys_size(int n, int heads, int hd)
{
    size_t d = (size_t)heads * (size_t)hd;
    return ((size_t)n + (size_t)((n + 15) & ~15) + (size_t)((n + 3) & ~3)) * d * 4 + 3 * 64;
}

void cz_nn_keys_init(cz_nn_keys *k, void *mem, int n, int heads, int hd)
{
    size_t d = (size_t)heads * (size_t)hd, a = ((size_t)n * d * 4 + 63) & ~(size_t)63, b = ((size_t)((n + 15) & ~15) * d * 4 + 63) & ~(size_t)63;
    k->n = n;
    k->heads = heads;
    k->hd = hd;
    k->k = mem;
    k->kp = (float *)((uint8_t *)mem + a);
    k->v = (float *)((uint8_t *)mem + a + b);
}

void cz_nn_keys_pack(cz_nn_keys *k)
{
    int d = k->heads * k->hd, panels = (k->n + 15) / 16;
    memset(k->kp, 0, (size_t)panels * 16 * (size_t)d * 4);
    for (int j = 0; j < k->n; j++)
        for (int h = 0; h < k->heads; h++) {
            const float *from = k->k + (size_t)j * (size_t)d + (size_t)(h * k->hd);
            float *to = k->kp + ((size_t)(h * panels + j / 16) * (size_t)k->hd) * 16 + (size_t)(j % 16);
            for (int e = 0; e < k->hd; e++)
                to[e * 16] = from[e];
        }
    memset(k->v + (size_t)k->n * (size_t)d, 0, (size_t)(((k->n + 3) & ~3) - k->n) * (size_t)d * 4);
}

size_t cz_nn_attend_scratch(int nk, int heads, int hd) { return ((size_t)4 * (size_t)((nk + 15) & ~15) + (size_t)(heads * hd)) * 4 + 64; }

/* a row of products -> shares that add up to 1; the places from n to n16 become 0 */
static void softmax(float *s, int n, int n16, float scale)
{
    f4 by = f4_all(scale), top = f4_all(-3e38f), all = f4_all(0.0f);
    for (int j = 0; j < n16; j += 4)
        f4_store(s + j, f4_mul(f4_load(s + j), by));
    for (int j = n; j < n16; j++)
        s[j] = -1e30f;
    for (int j = 0; j < n16; j += 4)
        top = f4_max(top, f4_load(s + j));
    top = f4_all(f4_top(top));
    for (int j = 0; j < n16; j += 16) {
        f4 e[4];
        ALL e[i_] = f4_sub(f4_load(s + j + 4 * i_), top);
        f4_exp(e);
        ALL f4_store(s + j + 4 * i_, e[i_]);
        all = f4_add(all, f4_add(f4_add(e[0], e[1]), f4_add(e[2], e[3])));
    }
    by = f4_all(1.0f / f4_sum(all));
    for (int j = 0; j < n16; j += 4)
        f4_store(s + j, f4_mul(f4_load(s + j), by));
}

void cz_nn_attend(const cz_nn_keys *k, const float *q, ptrdiff_t qs, int n, float *out, ptrdiff_t os, void *scratch)
{
    enum { KEYS = 128 }; /* values of that many keys stay in the L1 cache while four queries collect them */
    int nk16 = (k->n + 15) & ~15, nk4 = (k->n + 3) & ~3, panels = nk16 / 16, d = k->heads * k->hd;
    float *s = scratch, *spare = s + 4 * nk16, scale = 1.0f / sqrtf((float)k->hd);
    for (int i0 = 0; i0 < n; i0 += 4) {
        for (int h = 0; h < k->heads; h++) {
            const float *a[4], *row[4];
            float *c[4];
            for (int i = 0; i < 4; i++)
                a[i] = q + (ptrdiff_t)(i0 + i < n ? i0 + i : i0) * qs + h * k->hd;
            for (int p = 0; p < panels; p++) {
                for (int i = 0; i < 4; i++)
                    c[i] = s + i * nk16 + p * 16;
                cz_nn_gemm(a, k->hd, k->kp + (size_t)(h * panels + p) * (size_t)k->hd * 16, 16, c, false);
            }
            for (int i = 0; i < 4; i++)
                softmax(s + i * nk16, k->n, nk16, scale);
            for (int from = 0; from < nk4; from += KEYS)
                for (int e = 0; e < k->hd; e += 16) {
                    for (int i = 0; i < 4; i++) {
                        row[i] = s + i * nk16 + from;
                        c[i] = (i0 + i < n ? out + (ptrdiff_t)(i0 + i) * os : spare) + h * k->hd + e;
                    }
                    cz_nn_gemm(row, nk4 - from < KEYS ? nk4 - from : KEYS, k->v + (size_t)from * (size_t)d + (size_t)(h * k->hd + e), d, c,
                               from > 0);
                }
        }
    }
}

void cz_nn_add(float *x, const float *y, int n)
{
    for (int i = 0; i < n; i += 4)
        f4_store(x + i, f4_add(f4_load(x + i), f4_load(y + i)));
}

void cz_nn_relu(float *x, int n)
{
    f4 zero = f4_all(0.0f);
    for (int i = 0; i < n; i += 4)
        f4_store(x + i, f4_max(f4_load(x + i), zero));
}

int cz_nn_selftest(void)
{
#if NN_NEON
    enum { GROUPS = 2, IN = GROUPS * 256, N = 5 };
    static uint8_t w[GROUPS * GROUP];
    static float sc[GROUPS * SCALES], x[N * IN];
    static uint8_t mem[2][4096];
    uint32_t rnd = 1;
    for (int round = 0; round < 50; round++) {
        q8 a, b;
        float o[2][16];
        for (size_t i = 0; i < sizeof(w); i++)
            w[i] = (uint8_t)((rnd = rnd * 1103515245u + 12345u) >> 16);
        for (size_t i = 0; i < GROUPS * SCALES; i++)
            sc[i] = (float)(int)((rnd = rnd * 1103515245u + 12345u) >> 20) * 1e-4f - 0.2f;
        for (size_t i = 0; i < N * IN; i++) {
            rnd = rnd * 1103515245u + 12345u;
            x[i] = round == 7 ? 0.0f : (float)(int)(rnd >> 12) * (round & 1 ? 3e-6f : 1.0f) - (round & 1 ? 1.5f : 524288.0f);
            if (round == 3) /* halves */
                x[i] = (float)(int)(rnd >> 26) * 0.5f - 16.0f;
        }
        if (round == 3)
            x[5] = 127.0f, x[IN + 9] = -127.0f, x[2 * IN] = 127.0f, x[3 * IN + 1] = 127.0f, x[4 * IN + 2] = 127.0f;
        q8_at(&a, mem[0], GROUPS, N);
        q8_at(&b, mem[1], GROUPS, N);
        for (int v = 0; v < N; v++) {
            quantise(&a, v, GROUPS, x + v * IN, IN, false, round == 9 ? 100.0f / 524288.0f : 0.0f);
            quantise(&b, v, GROUPS, x + v * IN, IN, true, round == 9 ? 100.0f / 524288.0f : 0.0f);
        }
        if (memcmp(mem[0], mem[1], (GROUPS * (256 + 16 + 32) + 8) * N))
            return 1;
        const int8_t *xs[4] = {a.x + 256 * GROUPS, a.x, a.x + 3 * 256 * GROUPS, a.x + 4 * 256 * GROUPS};
        const int16_t *neg[4] = {a.neg + 8 * GROUPS, a.neg, a.neg + 3 * 8 * GROUPS, a.neg + 4 * 8 * GROUPS};
        const float *sum[4] = {a.sum + 8 * GROUPS, a.sum, a.sum + 3 * 8 * GROUPS, a.sum + 4 * 8 * GROUPS};
        tile_neon(w, sc, GROUPS, xs, neg, sum, o[0]);
        tile_c(w, sc, GROUPS, xs, neg, sum, o[1]);
        if (memcmp(o[0], o[1], sizeof(o[0])))
            return 2;
    }
#endif
    return 0;
}
