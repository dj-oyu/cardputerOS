/* Small neural networks on the CPU (lib/nn, docs/modules/nn.md): GGUF files, linear layers with 4-bit weights, layer
 * norm, attention.  chibi-yomi (cz/yomi.h) runs on it.
 *
 * Portable C: the kernel, ELF apps (which compile lib/nn in: apps/chimera/ch_nn.c) and the host tests use the same
 * source.  On AArch64 the inner loops are NEON; elsewhere plain C that gives the same bits.  Nothing here blocks or
 * allocates behind the caller's back: a model lives in a cz_nn_pool, a computation in memory the caller gives. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- how a computation runs ---------------------------------------------- */

#define CZ_NN_CORES 4

/* The same shape as cz_par_fn (cz/smp.h): an item may only read and write memory, and index scratch memory with core. */
typedef void (*cz_nn_fn)(void *arg, int i, int core);

typedef struct cz_nn_env {
    /* Runs fn(arg, i, core) for i = 0 .. n - 1 in any order: cz_parallel_for in the kernel.  NULL: one after the other. */
    void (*parallel)(int n, cz_nn_fn fn, void *arg);
    int cores;                       /* the highest core + 1 that parallel passes; 0 or 1 without parallel */
    void (*yield)(void);             /* called between items (0.1 .. 3 ms each) when there is no parallel; may be NULL */
    const volatile int *cancel;      /* looked at between items: not 0 = stop; may be NULL */
    uint64_t (*now_us)(void);        /* a clock for the timings; may be NULL */
} cz_nn_env;

/* Items 0 .. n - 1 through env->parallel, or here with a yield after each.  false: cancelled (some items did not run). */
bool cz_nn_run(const cz_nn_env *env, int n, cz_nn_fn fn, void *arg);

/* ---- memory --------------------------------------------------------------- */

/* A model's memory: blocks from malloc, all freed at once. */
typedef struct cz_nn_pool {
    void *blocks;
    size_t bytes;                    /* asked from malloc so far */
    bool failed;                     /* an allocation failed: the model cannot be used */
} cz_nn_pool;
void *cz_nn_pool_alloc(cz_nn_pool *p, size_t n); /* zeroed, 64-byte aligned; NULL and failed when there is none */
void cz_nn_pool_free(cz_nn_pool *p);

/* Work memory: one block of the caller's, handed out front to back. */
typedef struct cz_nn_arena {
    uint8_t *base;
    size_t size, used, peak;
    bool failed;                     /* something did not fit; with base NULL the arena only measures (peak) */
} cz_nn_arena;
void cz_nn_arena_init(cz_nn_arena *a, void *mem, size_t size);
void *cz_nn_alloc(cz_nn_arena *a, size_t n);     /* 64-byte aligned, not zeroed */

/* ---- GGUF ----------------------------------------------------------------- */

enum { CZ_NN_F32 = 0, CZ_NN_F16 = 1, CZ_NN_Q4_1 = 3, CZ_NN_Q8_0 = 8 };

typedef struct cz_nn_tensor {
    const uint8_t *name;             /* not NUL-terminated */
    uint32_t name_len;
    int type;                        /* CZ_NN_* */
    uint32_t cols, rows;             /* a matrix: inputs, outputs; a vector: its length, 1 */
    const uint8_t *data;             /* checked to lie in the file */
} cz_nn_tensor;

typedef struct cz_nn_gguf {
    const uint8_t *file, *kv, *kv_end;
    size_t size;
    uint64_t n_kv;
    cz_nn_tensor *tensors;           /* malloc */
    int n_tensors;
} cz_nn_gguf;

/* A file in memory, which stays the caller's and must outlive g.  Its sizes are not trusted.  false: not such a file. */
bool cz_nn_gguf_open(cz_nn_gguf *g, const void *file, size_t size);
void cz_nn_gguf_close(cz_nn_gguf *g);
const cz_nn_tensor *cz_nn_gguf_tensor(const cz_nn_gguf *g, const char *name);

/* A value of the file's key-value part. */
typedef struct cz_nn_value {
    uint32_t type;                   /* GGUF's: 4 u32, 5 i32, 6 f32, 7 bool, 8 string, 9 array, 10 u64 */
    uint32_t elem;                   /* of an array's elements */
    uint64_t n;                      /* elements left (1 for a single value) */
    const uint8_t *p, *end;
} cz_nn_value;
bool cz_nn_gguf_find(const cz_nn_gguf *g, const char *key, cz_nn_value *v);
bool cz_nn_gguf_u32(const cz_nn_gguf *g, const char *key, uint32_t *out);
bool cz_nn_gguf_f32(const cz_nn_gguf *g, const char *key, float *out);
/* The string, or the next string of an array of them; false: none left. */
bool cz_nn_value_string(cz_nn_value *v, const uint8_t **s, size_t *len);

/* Row i of a tensor of any type as floats (cols of them). */
void cz_nn_row(const cz_nn_tensor *t, uint32_t i, float *out);

/* ---- linear layers -------------------------------------------------------- */

/* y = W x + b.  Q4_1 weights are kept as 4 bits and multiplied with the inputs rounded to 8 bits a vector (scale: its
 * largest value / 127); other types are kept as floats. */
typedef struct cz_nn_linear {
    int in, out;
    int groups;                      /* Q4_1: inputs / 256 rounded up; 0: float weights */
    const uint8_t *w;                /* [out / 4][groups][16 steps][4 rows][8 blocks]: two values a byte */
    const uint16_t *sc;              /* [out / 4][groups][scale, offset][4 rows][8 blocks], 16-bit floats as in the file */
    const float *wt;                 /* float weights, transposed: [in][out rounded up to 16] */
    const float *bias;               /* [out]; zeros without one */
} cz_nn_linear;

/* Copies what it needs into pool, so the file can go.  bias: NULL or a float vector.  false: wrong shapes, no memory. */
bool cz_nn_linear_load(cz_nn_linear *l, cz_nn_pool *pool, const cz_nn_tensor *w, const cz_nn_tensor *bias);

/* Where rows r0 .. r1 - 1 of the result go: vector v's at y + v * stride.  r0 is a multiple of 4. */
typedef struct cz_nn_seg {
    int r0, r1;
    float *y;
    ptrdiff_t stride;
} cz_nn_seg;

/* Bytes of scratch cz_nn_linear_apply needs for n vectors of `in` inputs. */
size_t cz_nn_linear_scratch(int in, int n);
/* n vectors, one every xstride floats (readable up to `in` rounded up to 4).  n * in is best kept below 16 KB (the L1
 * cache): callers cut their vectors into chunks, which are also the items for cz_nn_run. */
/* fine: the inputs are taken with 16 bits instead of 8 (two rounds: twice the time), which is as good as floats. */
void cz_nn_linear_apply(const cz_nn_linear *l, const cz_nn_seg *seg, int nseg, const float *x, ptrdiff_t xstride, int n,
                        void *scratch, bool fine);

/* ---- the rest ------------------------------------------------------------- */

/* Layer norm of one vector of d values (a multiple of 16), eps 1e-5.  y may be x. */
void cz_nn_norm(const float *gain, const float *bias, const float *x, float *y, int d);

/* C[i][0..16) (+)= sum over k < n of a[i][k] * b[k * bs + (0..16)], for 4 rows; n is a multiple of 4. */
void cz_nn_gemm(const float *const a[4], int n, const float *b, ptrdiff_t bs, float *const c[4], bool add);

/* The keys and values of an attention, of nk vectors. */
typedef struct cz_nn_keys {
    int n, heads, hd;                /* hd: a multiple of 16 */
    float *k;                        /* in: [n][heads * hd]; cz_nn_keys_pack reads it */
    float *kp;                       /* [heads][n / 16 rounded up][hd][16] */
    float *v;                        /* [n rounded up to 4][heads * hd], the rows past n zero */
} cz_nn_keys;
size_t cz_nn_keys_size(int n, int heads, int hd);
void cz_nn_keys_init(cz_nn_keys *k, void *mem, int n, int heads, int hd);
void cz_nn_keys_pack(cz_nn_keys *k);            /* after k and v are filled */
/* Scratch for cz_nn_attend with these keys. */
size_t cz_nn_attend_scratch(int nk, int heads, int hd);
/* Scaled dot-product attention of n queries (q + i * qs: heads * hd floats) -> out + i * os. */
void cz_nn_attend(const cz_nn_keys *k, const float *q, ptrdiff_t qs, int n, float *out, ptrdiff_t os, void *scratch);

/* x += y; x = max(x, 0): n floats, a multiple of 4. */
void cz_nn_add(float *x, const float *y, int n);
void cz_nn_relu(float *x, int n);

/* For the tests: 0 if the NEON loops and the plain ones agree to the bit on random data (always 0 where there is no
 * NEON), else which one differs. */
int cz_nn_selftest(void);
