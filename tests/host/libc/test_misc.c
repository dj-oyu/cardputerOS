/* Host test: setjmp/longjmp, UTF-8 helpers, wide characters. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "czl.h"

/* utf8.h API, with host-side types */
uint32_t czl_cz_utf8_next(const char **s);
size_t czl_cz_utf8_count(const char *s, size_t len);
size_t czl_cz_utf8_offset(const char *s, size_t len, size_t index);
size_t czl_cz_utf8_prev(const char *s, size_t pos);
size_t czl_cz_utf8_truncate(const char *s, size_t len, size_t max);
int czl_cz_utf8_width(uint32_t cp);

int czl_wcwidth(int c);
int czl_mbtowc(int *pwc, const char *s, size_t n);
int czl_wctomb(char *s, int wc);
size_t czl_mbstowcs(int *dst, const char *src, size_t n);
size_t czl_wcstombs(char *dst, const int *src, size_t n);

static int fails;
#define FAIL(...) do { if (fails++ < 25) { printf("  FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define CHECK(c) do { if (!(c)) FAIL("%s", #c); } while (0)

#if HOST_ASM   /* setjmp is AArch64 assembly: only testable on arm64 hosts */
static czl_jmp_buf jb;
static int depth;

static __attribute__((noinline)) void deep(int n, double f)
{
    volatile double x[8];
    for (int i = 0; i < 8; i++) x[i] = f * i;
    if (n == 0) czl_longjmp(jb, (int)x[3] == 30 ? 7 : 1);
    depth++;
    deep(n - 1, f);
}

static void test_setjmp(void)
{
    volatile int count = 0;
    register double keep asm("d8") = 1.25;   /* callee-saved FP register */
    int r = czl_setjmp(jb);
    count++;
    if (r == 0) {
        deep(50, 10.0);
        FAIL("longjmp did not jump");
    } else {
        CHECK(r == 7);
        CHECK(count == 2);
        CHECK(depth == 50);
        __asm__ volatile("" : "+w"(keep));
        CHECK(keep == 1.25);
    }
    r = czl_setjmp(jb);
    if (r == 0) czl_longjmp(jb, 0);
    CHECK(r == 1);   /* longjmp(env, 0) returns 1 */
}

#endif

static void test_utf8(void)
{
    char b[8];
    /* round trip of every scalar value */
    for (uint32_t cp = 0; cp <= 0x10FFFF; cp++) {
        if (cp >= 0xD800 && cp <= 0xDFFF) continue;
        int n = czl_cz_utf8_encode(cp, b);
        int expect = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
        uint32_t d;
        int m = czl_cz_utf8_decode(b, (size_t)n, &d);
        if (n != expect || m != n || d != cp) { FAIL("utf8 round trip U+%X n=%d m=%d d=%X", cp, n, m, d); break; }
        if (n > 1 && czl_cz_utf8_decode(b, (size_t)n - 1, &d) != 0) { FAIL("utf8 incomplete U+%X", cp); break; }
        b[n] = 0;
        if (!czl_cz_utf8_validate(b, (size_t)n)) { FAIL("utf8 validate U+%X", cp); break; }
    }
    CHECK(czl_cz_utf8_encode(0xD800, b) == 3 && memcmp(b, "\xEF\xBF\xBD", 3) == 0);
    CHECK(czl_cz_utf8_encode(0x110000, b) == 3 && memcmp(b, "\xEF\xBF\xBD", 3) == 0);
    /* invalid inputs */
    static const char *bad[] = { "\x80", "\xBF", "\xC0\x80", "\xC1\xBF", "\xE0\x80\x80", "\xE0\x9F\xBF",
                                 "\xED\xA0\x80", "\xED\xBF\xBF", "\xF0\x80\x80\x80", "\xF0\x8F\xBF\xBF",
                                 "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFF", "\xC2\x41", "\xE2\x82\x41" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        uint32_t d;
        int n = czl_cz_utf8_decode(bad[i], strlen(bad[i]), &d);
        if (n != 1 || d != 0xFFFD) FAIL("utf8 invalid #%zu n=%d d=%X", i, n, d);
        if (czl_cz_utf8_validate(bad[i], strlen(bad[i]))) FAIL("utf8 validate accepted #%zu", i);
    }
    const char *s = "a\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80z";   /* a é 中 😀 z */
    CHECK(czl_cz_utf8_strlen(s) == 5);
    CHECK(czl_cz_utf8_count(s, strlen(s)) == 5);
    CHECK(czl_cz_utf8_count(s, 5) == 3);          /* "a", "é", truncated 中 */
    CHECK(czl_cz_utf8_offset(s, strlen(s), 3) == 6);
    CHECK(czl_cz_utf8_offset(s, strlen(s), 9) == strlen(s));
    CHECK(czl_cz_utf8_prev(s, 10) == 6);
    CHECK(czl_cz_utf8_prev(s, 6) == 3);
    CHECK(czl_cz_utf8_prev(s, 1) == 0);
    CHECK(czl_cz_utf8_truncate(s, strlen(s), 5) == 3);
    CHECK(czl_cz_utf8_truncate(s, strlen(s), 6) == 6);
    CHECK(czl_cz_utf8_truncate(s, strlen(s), 100) == strlen(s));
    const char *p = s;
    uint32_t seq[6], k = 0, c;
    while ((c = czl_cz_utf8_next(&p)) != 0 && k < 6) seq[k++] = c;
    CHECK(k == 5 && seq[0] == 'a' && seq[1] == 0xE9 && seq[2] == 0x4E2D && seq[3] == 0x1F600 && seq[4] == 'z');
    const char *t = "\xE4\xB8";                          /* truncated by NUL */
    CHECK(czl_cz_utf8_next(&t) == 0xFFFD && czl_cz_utf8_next(&t) == 0xFFFD && czl_cz_utf8_next(&t) == 0);
    CHECK(czl_cz_utf8_width('a') == 1 && czl_cz_utf8_width(0x4E2D) == 2 && czl_cz_utf8_width(0x301) == 0);
    CHECK(czl_cz_utf8_width(0x1F600) == 2 && czl_cz_utf8_width(7) == -1 && czl_cz_utf8_width(0xAC00) == 2);
    CHECK(czl_wcwidth(0xFF21) == 2);

    /* wide chars */
    int w[16];
    CHECK(czl_mbstowcs(w, s, 16) == 5 && w[3] == 0x1F600 && w[5] == 0);
    char back[32];
    CHECK(czl_wcstombs(back, w, sizeof back) == strlen(s) && strcmp(back, s) == 0);
    CHECK(czl_mbtowc(&w[0], "\xC3\xA9", 2) == 2 && w[0] == 0xE9);
    CHECK(czl_mbtowc(&w[0], "\xC3", 1) == -1);
    CHECK(czl_wctomb(back, 0x20AC) == 3 && memcmp(back, "\xE2\x82\xAC", 3) == 0);
    /* byte at a time with state */
    struct { unsigned count; uint32_t partial; } st = { 0, 0 };
    int wc = 0;
    CHECK(czl_mbrtowc(&wc, "\xF0", 1, &st) == (size_t)-2);
    CHECK(czl_mbrtowc(&wc, "\x9F", 1, &st) == (size_t)-2);
    CHECK(czl_mbrtowc(&wc, "\x98", 1, &st) == (size_t)-2);
    CHECK(czl_mbrtowc(&wc, "\x80", 1, &st) == 1 && wc == 0x1F600);
    CHECK(czl_mbrtowc(&wc, "\xFF", 1, &st) == (size_t)-1);
    const int ws[] = { 'h', 0xE9, 0x4E2D, 0 };
    const int *wp = ws;
    CHECK(czl_wcsrtombs(NULL, &wp, 0, NULL) == 6);
    CHECK(czl_wcslen(ws) == 3);
}

int test_misc(void)
{
    fails = 0;
#if HOST_ASM
    test_setjmp();
#else
    printf("misc: setjmp/longjmp skipped (not an arm64 host)\n");
#endif
    test_utf8();
    printf("misc (setjmp, utf8, wchar): %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails;
}
