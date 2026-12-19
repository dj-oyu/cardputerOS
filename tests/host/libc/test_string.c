/* Host test: optimised string routines (AArch64 assembly on arm64 hosts) and
 * the portable C versions against the host libc, for all small sizes and
 * alignments, overlapping memmove, and strings ending right before an
 * unmapped guard page (catches over-reads that cross a page). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include "czl.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static int sgn(int x) { return (x > 0) - (x < 0); }

static void fill(unsigned char *p, size_t n, unsigned seed)
{
    for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; p[i] = (unsigned char)(seed >> 16); }
}

typedef struct {
    void *(*cpy)(void *, const void *, size_t);
    void *(*move)(void *, const void *, size_t);
    void *(*set)(void *, int, size_t);
    int (*cmp)(const void *, const void *, size_t);
    size_t (*len)(const char *);
    char *(*chr)(const char *, int);
    int (*scmp)(const char *, const char *);
    const char *name;
} impl_t;

static void test_impl(const impl_t *im, unsigned char *page_end_buf, size_t pagesz)
{
    enum { N = 1024 + 64 };
    static unsigned char a[N + 64], b[N + 64], ref[N + 64];
    /* memcpy / memset / memcmp: all sizes 0..300 and some large, every alignment 0..15 */
    for (size_t n = 0; n < 700; n += (n < 300 ? 1 : 37)) {
        for (int da = 0; da < 16; da++) {
            for (int sa = 0; sa < 16; sa += (n < 64 ? 1 : 5)) {
                fill(a, sizeof a, (unsigned)(n * 31 + sa));
                fill(b, sizeof b, (unsigned)(n * 17 + da));
                memcpy(ref, b, sizeof ref);
                memcpy(ref + da, a + sa, n);
                void *r = im->cpy(b + da, a + sa, n);
                CHECK(r == b + da && memcmp(b, ref, sizeof b) == 0, "%s memcpy n=%zu da=%d sa=%d", im->name, n, da, sa);
                CHECK(im->cmp(b + da, a + sa, n) == 0, "%s memcmp equal n=%zu", im->name, n);
                if (n) {
                    size_t pos = (n * 7 + da) % n;
                    b[da + pos] ^= 0x80;
                    int e = sgn(memcmp(b + da, a + sa, n)), g = sgn(im->cmp(b + da, a + sa, n));
                    CHECK(e == g, "%s memcmp diff n=%zu pos=%zu exp %d got %d", im->name, n, pos, e, g);
                }
            }
            int v = (int)(n * 13 + da) & 0xff;
            if (da & 1) v = 0;     /* exercise the zero (DC ZVA) path */
            memcpy(ref, b, sizeof ref);
            memset(ref + da, v, n);
            void *r = im->set(b + da, v | 0x1200, n);   /* only the low byte counts */
            CHECK(r == b + da && memcmp(b, ref, sizeof b) == 0, "%s memset n=%zu da=%d v=%d", im->name, n, da, v);
        }
    }
    /* memmove with every overlap direction */
    for (size_t n = 0; n < 600; n += (n < 260 ? 1 : 29)) {
        for (int off = -40; off <= 40; off += (n < 64 ? 1 : 3)) {
            fill(a, sizeof a, (unsigned)(n + 1000 + off));
            memcpy(ref, a, sizeof ref);
            size_t s = 200, d = (size_t)((int)s + off);
            if (d + n > sizeof a || s + n > sizeof a) continue;
            memmove(ref + d, ref + s, n);
            void *r = im->move(a + d, a + s, n);
            CHECK(r == a + d && memcmp(a, ref, sizeof a) == 0, "%s memmove n=%zu off=%d", im->name, n, off);
        }
    }
    /* string functions: every length/alignment, and strings ending at the guard page */
    for (size_t n = 0; n < 200; n++) {
        for (int al = 0; al < 16; al++) {
            char *s = (char *)a + al;
            for (size_t i = 0; i < n; i++) s[i] = (char)('A' + (i * 7 + al) % 50 + (i % 3 == 2 ? 100 : 0));
            s[n] = 0;
            CHECK(im->len(s) == n, "%s strlen n=%zu al=%d", im->name, n, al);
            int c = n ? (unsigned char)s[(n * 5) % n] : 'x';
            CHECK(im->chr(s, c) == strchr(s, c), "%s strchr n=%zu al=%d c=%d", im->name, n, al, c);
            CHECK(im->chr(s, 0) == s + n, "%s strchr nul", im->name);
            CHECK(im->chr(s, 0x101) == strchr(s, 0x101), "%s strchr int>255", im->name);
            char *t = (char *)b + (al * 3) % 16;
            memcpy(t, s, n + 1);
            CHECK(im->scmp(s, t) == 0, "%s strcmp equal n=%zu", im->name, n);
            if (n) {
                size_t pos = (n * 3 + al) % n;
                t[pos] = (char)(t[pos] + 1 + (al & 1) * 120);
                CHECK(sgn(im->scmp(s, t)) == sgn(strcmp(s, t)), "%s strcmp diff n=%zu pos=%zu", im->name, n, pos);
                CHECK(sgn(im->scmp(t, s)) == sgn(strcmp(t, s)), "%s strcmp diff rev", im->name);
                t[pos] = s[pos];
                t[n] = 'Z'; t[n + 1] = 0;  /* prefix */
                CHECK(sgn(im->scmp(s, t)) == sgn(strcmp(s, t)), "%s strcmp prefix n=%zu", im->name, n);
            }
        }
    }
    /* page boundary: the string's last byte / NUL is the last byte before PROT_NONE */
    for (size_t n = 0; n < 100; n++) {
        char *s = (char *)page_end_buf + pagesz - 1 - n;
        memset(s, 'q', n);
        s[n] = 0;
        CHECK(im->len(s) == n, "%s strlen at page end n=%zu", im->name, n);
        CHECK(im->chr(s, 'z') == NULL, "%s strchr at page end", im->name);
        CHECK(im->scmp(s, s) == 0, "%s strcmp at page end", im->name);
        unsigned char *m = page_end_buf + pagesz - n;
        memset(m, 7, n);
        CHECK(im->cmp(m, m, n) == 0, "%s memcmp at page end", im->name);
        im->cpy((char *)a, m, n);
        im->set(m, 1, n);
    }
}

int test_string(void)
{
    fails = 0;
    size_t pagesz = (size_t)getpagesize();
    unsigned char *map = mmap(NULL, 2 * pagesz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (map == MAP_FAILED) { printf("string: mmap failed\n"); return 1; }
    mprotect(map + pagesz, pagesz, PROT_NONE);

    impl_t c = { czl_cz_c_memcpy, czl_cz_c_memmove, czl_cz_c_memset, czl_cz_c_memcmp,
                 czl_cz_c_strlen, czl_cz_c_strchr, czl_cz_c_strcmp, "C" };
    impl_t s = { czl_memcpy, czl_memmove, czl_memset, czl_memcmp, czl_strlen, czl_strchr, czl_strcmp,
#if HOST_ASM
                 "asm"
#else
                 "default"
#endif
    };
    test_impl(&c, map, pagesz);
    test_impl(&s, map, pagesz);
    munmap(map, 2 * pagesz);
    printf("string: %s (%d failures)%s\n", fails ? "FAIL" : "ok", fails,
           HOST_ASM ? " [AArch64 assembly tested natively]" : "");
    return fails;
}
