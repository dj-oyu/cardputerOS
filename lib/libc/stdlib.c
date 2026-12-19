/* stdlib basics (malloc maps to the kernel heap).  strto*()/ato*() live in
 * scan.c, multibyte conversion in wchar.c. */
#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <inttypes.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#include <cz/mem.h>
#include <cz/kernel.h>

int errno;

void *malloc(size_t n) { return cz_malloc(n); }
void *calloc(size_t n, size_t sz) { return cz_calloc(n, sz); }
void *realloc(void *p, size_t n) { return cz_realloc(p, n); }
void  free(void *p) { cz_free(p); }
void *aligned_alloc(size_t align, size_t n) { return cz_memalign(align, n); }
void *memalign(size_t align, size_t n) { return cz_memalign(align, n); }

void *reallocarray(void *p, size_t n, size_t sz)
{
    if (sz && n > SIZE_MAX / sz) {
        errno = ENOMEM;
        return NULL;
    }
    return realloc(p, n * sz);
}

int posix_memalign(void **out, size_t align, size_t n)
{
    if (align < sizeof(void *) || (align & (align - 1)))
        return EINVAL;
    void *p = cz_memalign(align, n);
    if (!p)
        return ENOMEM;
    *out = p;
    return 0;
}

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }
intmax_t imaxabs(intmax_t x) { return x < 0 ? -x : x; }
div_t div(int a, int b) { div_t r = { a / b, a % b }; return r; }
ldiv_t ldiv(long a, long b) { ldiv_t r = { a / b, a % b }; return r; }
lldiv_t lldiv(long long a, long long b) { lldiv_t r = { a / b, a % b }; return r; }
imaxdiv_t imaxdiv(intmax_t a, intmax_t b) { imaxdiv_t r = { a / b, a % b }; return r; }

/* ---- sorting ---------------------------------------------------------------- */
static void swap_bytes(char *a, char *b, size_t n)
{
    if (((uintptr_t)a | (uintptr_t)b | n) % sizeof(long) == 0) {
        long *x = (long *)a, *y = (long *)b;
        for (n /= sizeof(long); n--; x++, y++) { long t = *x; *x = *y; *y = t; }
        return;
    }
    while (n--) { char t = *a; *a++ = *b; *b++ = t; }
}

typedef int (*cmp_r_t)(const void *, const void *, void *);

/* heap sort: O(n log n) worst case, no recursion, no allocation */
static void sift(char *base, size_t start, size_t end, size_t sz, cmp_r_t cmp, void *arg)
{
    size_t root = start;
    while (2 * root + 1 <= end) {
        size_t child = 2 * root + 1, sw = root;
        if (cmp(base + sw * sz, base + child * sz, arg) < 0) sw = child;
        if (child + 1 <= end && cmp(base + sw * sz, base + (child + 1) * sz, arg) < 0) sw = child + 1;
        if (sw == root) return;
        swap_bytes(base + root * sz, base + sw * sz, sz);
        root = sw;
    }
}

void qsort_r(void *base, size_t n, size_t sz, cmp_r_t cmp, void *arg)
{
    if (n < 2) return;
    char *b = base;
    if (n <= 16) {   /* insertion sort for small arrays (stable, fast) */
        for (size_t i = 1; i < n; i++)
            for (size_t j = i; j > 0 && cmp(b + (j - 1) * sz, b + j * sz, arg) > 0; j--)
                swap_bytes(b + (j - 1) * sz, b + j * sz, sz);
        return;
    }
    for (size_t start = (n - 2) / 2 + 1; start-- > 0;)
        sift(b, start, n - 1, sz, cmp, arg);
    for (size_t end = n - 1; end > 0; end--) {
        swap_bytes(b, b + end * sz, sz);
        sift(b, 0, end - 1, sz, cmp, arg);
    }
}

static int qsort_tramp(const void *a, const void *b, void *arg)
{
    return ((int (*)(const void *, const void *))arg)(a, b);
}

void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    qsort_r(base, n, sz, qsort_tramp, (void *)cmp);
}

void *bsearch(const void *key, const void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    const char *b = base;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = cmp(key, b + mid * sz);
        if (c == 0) return (void *)(b + mid * sz);
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

/* ---- random numbers (xorshift64*, not cryptographic: use cz_crypto) -------- */
static unsigned long long rand_state = 0x2545F4914F6CDD1DULL;
static unsigned long long xs_next(unsigned long long *s)
{
    *s ^= *s >> 12;
    *s ^= *s << 25;
    *s ^= *s >> 27;
    return *s * 0x2545F4914F6CDD1DULL;
}
int rand(void) { return (int)(xs_next(&rand_state) >> 33); }
void srand(unsigned seed) { rand_state = seed ? seed : 1; }
long random(void) { return rand(); }
void srandom(unsigned seed) { srand(seed); }
int rand_r(unsigned *seed)
{
    /* 32-bit state LCG + output scrambling (POSIX only gives us an unsigned) */
    unsigned x = *seed = *seed * 1103515245u + 12345u;
    x ^= x >> 11;
    x ^= (x << 7) & 0x9D2C5680u;
    x ^= (x << 15) & 0xEFC60000u;
    x ^= x >> 18;
    return (int)(x & RAND_MAX);
}

/* ---- process-ish ------------------------------------------------------------ */
void abort(void) { cz_panic("abort()"); }
void exit(int code)
{
    /* Apps run as threads: exit() ends the calling thread. */
    (void)code;
    fflush(NULL);
    cz_thread_exit();
}
void _Exit(int code) { (void)code; cz_thread_exit(); }
int atexit(void (*fn)(void)) { (void)fn; return 0; }
char *getenv(const char *name) { (void)name; return NULL; }
int setenv(const char *name, const char *value, int overwrite) { (void)name; (void)value; (void)overwrite; errno = ENOSYS; return -1; }
int unsetenv(const char *name) { (void)name; return 0; }
int system(const char *cmd) { (void)cmd; errno = ENOSYS; return -1; }
