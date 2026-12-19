/* Host test: printf family against the host snprintf (exact float output). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <wchar.h>
#include <locale.h>
#include "czl.h"

static int fails;
static uint64_t rs = 0x1234567887654321ULL;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

#define CMP(fmt, ...) do {                                              \
    char e_[1024], g_[1024];                                            \
    int en_ = snprintf(e_, sizeof e_, fmt, __VA_ARGS__);                \
    int gn_ = czl_snprintf(g_, sizeof g_, fmt, __VA_ARGS__);            \
    if (en_ != gn_ || strcmp(e_, g_)) {                                 \
        if (fails++ < 25) printf("  FAIL fmt \"%s\": host [%s] %d, ours [%s] %d\n", fmt, e_, en_, g_, gn_); \
    }                                                                   \
} while (0)

int test_printf(void)
{
    fails = 0;
    static const char *flags[] = { "", "-", "+", " ", "#", "0", "-+", "+0", " 0", "#0", "-#", "+ ", "-0" };
    static const char *widths[] = { "", "1", "5", "12", "25" };
    static const char *precs[] = { "", ".0", ".1", ".3", ".6", ".10", ".17", ".25" };
    char fmt[64];

    /* integers */
    static const long long ivals[] = { 0, 1, -1, 7, -42, 255, 256, 65535, -32768, 2147483647, -2147483647 - 1,
                                       4294967295LL, 9223372036854775807LL, -9223372036854775807LL - 1, 1234567890123LL };
    const char *iconv = "diuoxX";
    for (size_t f = 0; f < sizeof flags / sizeof *flags; f++)
        for (size_t w = 0; w < sizeof widths / sizeof *widths; w++)
            for (size_t p = 0; p < 4; p++)
                for (const char *c = iconv; *c; c++) {
                    for (size_t v = 0; v < sizeof ivals / sizeof *ivals; v++) {
                        snprintf(fmt, sizeof fmt, "%%%s%s%s%c", flags[f], widths[w], precs[p], *c);
                        CMP(fmt, (int)ivals[v]);
                        snprintf(fmt, sizeof fmt, "%%%s%s%sll%c", flags[f], widths[w], precs[p], *c);
                        CMP(fmt, ivals[v]);
                        snprintf(fmt, sizeof fmt, "%%%s%s%shh%c", flags[f], widths[w], precs[p], *c);
                        CMP(fmt, (int)ivals[v]);
                        snprintf(fmt, sizeof fmt, "%%%s%s%sh%c", flags[f], widths[w], precs[p], *c);
                        CMP(fmt, (int)ivals[v]);
                    }
                }
    CMP("%zu %zd %td %jd %ju", (size_t)123456789, (ssize_t)-5, (ptrdiff_t)-77, (intmax_t)-1, (uintmax_t)~0ULL);
    CMP("%lu %ld %lx", 18446744073709551615UL, -9223372036854775807L, 0xdeadbeefcafeUL);

    /* strings and chars */
    CMP("[%s] [%10s] [%-10s] [%.2s] [%-8.3s] [%c] [%5c] [%-3c]", "hello", "hi", "left", "truncate", "abcdef", 'x', 'y', 'z');
    CMP("%s", "");
    CMP("%%|%s|%%%%", "x");
    CMP("%*d|%-*d|%.*d|%*.*f", 6, 42, 6, 42, 4, 7, 10, 3, 3.14159);
    CMP("%*d", -6, 42);
    CMP("%.*f", -1, 2.5);
    CMP("%2$s %1$s %3$d", "world", "hello", 7);
    CMP("%1$d %1$x %1$o", 255);
    setlocale(LC_CTYPE, "en_US.UTF-8");   /* host needs a UTF-8 locale for %ls */
    CMP("%ls|%5ls|%-4lc|%lc", L"wide\u00e9\u4e2d", L"ab", (wint_t)L'\u00fc', (wint_t)L'A');
    CMP("%p", (void *)0x12345678);
    { int n1 = 0, n2 = 0; char b1[64], b2[64];
      snprintf(b1, sizeof b1, "abc%ndef", &n1); czl_snprintf(b2, sizeof b2, "abc%ndef", &n2);
      if (n1 != n2 || strcmp(b1, b2)) { fails++; printf("  FAIL %%n\n"); } }

    /* truncation / return value */
    { char b[8]; int r = czl_snprintf(b, sizeof b, "%s", "0123456789abcdef");
      if (r != 16 || strcmp(b, "0123456")) { fails++; printf("  FAIL truncation r=%d [%s]\n", r, b); }
      r = czl_snprintf(NULL, 0, "%d", 123456);
      if (r != 6) { fails++; printf("  FAIL size query r=%d\n", r); } }

    /* floating point: special values, every flag/width/precision combination */
    static const double fspec[] = { 0.0, -0.0, 1.0, -1.0, 0.5, 0.05, 0.15, 0.25, 0.35, 1.5, 2.5, 9.5, 99.5, 999.9999,
                                    1e-5, 1.0e-4, 123456.789, 1e15, 1e16, 1e17, 1e21, 1e22, 1e23, 3.14159265358979,
                                    2.718281828459045, 1e100, 1e-100, 1.7976931348623157e308, 2.2250738585072014e-308,
                                    4.9406564584124654e-324, 0.1, 0.2, 0.3, 1.0 / 3, 2.0 / 3, 1e300 * 10, NAN, INFINITY,
                                    -INFINITY, 5e-5, 9.9999999, 0.000123456, 100, 1234567, 0.9999995, 999999.5 };
    const char *fconv = "feEgGaA";
    for (size_t f = 0; f < sizeof flags / sizeof *flags; f++)
        for (size_t w = 0; w < sizeof widths / sizeof *widths; w++)
            for (size_t p = 0; p < sizeof precs / sizeof *precs; p++)
                for (const char *c = fconv; *c; c++)
                    for (size_t v = 0; v < sizeof fspec / sizeof *fspec; v++) {
                        if ((*c == 'a' || *c == 'A') && fspec[v] != 0 && fabs(fspec[v]) < 2.2250738585072014e-308)
                            continue;   /* subnormal %a: implementation defined normalisation */
                        if (isnan(fspec[v]) && strpbrk(flags[f], "+ "))
                            continue;   /* sign of NaN is implementation defined (Apple omits it, we print +nan like glibc) */
                        if ((*c == 'a' || *c == 'A') && precs[p][0])
                            continue;   /* Apple's %.Na truncates instead of rounding: checked below */
                        snprintf(fmt, sizeof fmt, "%%%s%s%s%c", flags[f], widths[w], precs[p], *c);
                        CMP(fmt, fspec[v]);
                    }
    /* random doubles, random precision */
    for (int i = 0; i < 300000; i++) {
        uint64_t u = rnd();
        double d;
        memcpy(&d, &u, 8);
        if (i & 1) d = ldexp((double)(int64_t)rnd() / 9.2e18, (int)(rnd() % 120) - 60);
        if (isnan(d)) continue;   /* -nan vs nan: implementation defined */
        int prec = (int)(rnd() % 22);
        char c = "feEgGa"[rnd() % 6];
        if (c == 'f' && fabs(d) > 1e60) c = 'e';
        if (c == 'a' && d != 0 && fabs(d) < 2.2250738585072014e-308) c = 'g';
        if (c == 'a') snprintf(fmt, sizeof fmt, "%%%c", c);   /* no precision: see above */
        else snprintf(fmt, sizeof fmt, "%%.%d%c", prec, c);
        CMP(fmt, d);
        if (i % 7 == 0) CMP("%.17g", d);
        if (i % 11 == 0) CMP("%g", d);
        if (i % 13 == 0) CMP("%f", d);
    }
    /* %a with precision, expected values as printed by glibc and musl (round to nearest even) */
    {
        static const struct { const char *fmt; double v; const char *exp; } av[] = {
            { "%.0a", 1.0, "0x1p+0" }, { "%.0a", 1.5, "0x2p+0" }, { "%.0a", 1.75, "0x2p+0" },
            { "%.1a", 999999.5, "0x1.fp+19" }, { "%.1a", 1.96875, "0x2.0p+0" }, { "%.1a", 1.03125, "0x1.0p+0" },
            { "%.1a", 1.09375, "0x1.2p+0" }, { "%.3A", -3.14159265358979, "-0X1.922P+1" }, { "%.0a", 0.5, "0x1p-1" },
            { "%#.0a", 1.0, "0x1.p+0" }, { "%12.2a", 0.1, "   0x1.9ap-4" }, { "%.20a", 1.0, "0x1.00000000000000000000p+0" },
        };
        for (size_t i = 0; i < sizeof av / sizeof *av; i++) {
            char b[64];
            czl_snprintf(b, sizeof b, av[i].fmt, av[i].v);
            if (strcmp(b, av[i].exp)) { fails++; printf("  FAIL %s of %g: [%s] expected [%s]\n", av[i].fmt, av[i].v, b, av[i].exp); }
        }
    }
    CMP("%Lf %Le %Lg", (long double)1.5, (long double)-2.25e10, (long double)3.0);
    CMP("%.0f %.0f %.0f %.0f %.0f", 0.5, 1.5, 2.5, -0.5, 3.5);
    CMP("%.1f %.2f %.3f", 0.05, 0.005, 0.0005);
    CMP("%.400f", 1e-300);
    CMP("%f", 1.7976931348623157e308);

    /* printf -> console (stdout) */
    extern char shim_console[];
    extern size_t shim_console_len;
    shim_console_len = 0;
    shim_console[0] = 0;
    int r = czl_printf("hello %d %s %.2f\n", 42, "console", 2.5);
    czl_puts("line");
    if (r != 22 || strcmp(shim_console, "hello 42 console 2.50\nline\n")) {
        fails++;
        printf("  FAIL printf->console r=%d [%s]\n", r, shim_console);
    }

    printf("printf: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails;
}
