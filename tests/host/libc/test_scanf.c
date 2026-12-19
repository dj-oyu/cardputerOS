/* Host test: strtod/strtof/strtol family and sscanf against the host libc. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <math.h>
#include <limits.h>
#include "czl.h"

static int fails;
static uint64_t rs = 0xfeedface12345ULL;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
#define FAIL(...) do { if (fails++ < 25) { printf("  FAIL "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int same_double(double a, double b) { return (isnan(a) && isnan(b)) || memcmp(&a, &b, 8) == 0; }
static int same_float(float a, float b) { return (isnan(a) && isnan(b)) || memcmp(&a, &b, 4) == 0; }

static void check_strtod(const char *s)
{
    char *e1, *e2;
    errno = 0; czl_errno = 0;
    double a = strtod(s, &e1);
    int er1 = errno;
    double b = czl_strtod(s, &e2);
    int er2 = czl_errno;
    if (!same_double(a, b) || e1 != e2)
        FAIL("strtod(\"%s\") host %a end+%d, ours %a end+%d", s, a, (int)(e1 - s), b, (int)(e2 - s));
    if ((isinf(a) || a == 0) && e1 != s && (er1 == ERANGE) != (er2 == ERANGE) && strchr(s, 'n') == NULL && strchr(s, 'N') == NULL)
        FAIL("strtod(\"%s\") errno host %d ours %d", s, er1, er2);
    float fa = strtof(s, &e1), fb = czl_strtof(s, &e2);
    if (!same_float(fa, fb) || e1 != e2)
        FAIL("strtof(\"%s\") host %a, ours %a", s, fa, fb);
}

static void check_strtol(const char *s, int base)
{
    char *e1, *e2;
    errno = 0; czl_errno = 0;
    long a = strtol(s, &e1, base);
    int er1 = errno;
    long b = czl_strtol(s, &e2, base);
    int er2 = czl_errno;
    if (a != b || e1 != e2 || ((er1 == ERANGE) != (er2 == ERANGE)))
        FAIL("strtol(\"%s\",%d) host %ld+%d e%d ours %ld+%d e%d", s, base, a, (int)(e1 - s), er1, b, (int)(e2 - s), er2);
    errno = 0; czl_errno = 0;
    unsigned long ua = strtoul(s, &e1, base);
    er1 = errno;
    unsigned long ub = czl_strtoul(s, &e2, base);
    er2 = czl_errno;
    if (ua != ub || e1 != e2 || ((er1 == ERANGE) != (er2 == ERANGE)))
        FAIL("strtoul(\"%s\",%d) host %lu ours %lu", s, base, ua, ub);
    errno = 0; czl_errno = 0;
    long long la = strtoll(s, &e1, base);
    er1 = errno;
    long long lb = czl_strtoll(s, &e2, base);
    er2 = czl_errno;
    if (la != lb || e1 != e2 || ((er1 == ERANGE) != (er2 == ERANGE)))
        FAIL("strtoll(\"%s\",%d) host %lld ours %lld", s, base, la, lb);
}

int test_scanf(void)
{
    fails = 0;
    static const char *fixed[] = {
        "0", "-0", "+0", "1", "-1", "0.1", ".5", "5.", ".", "-.", "1e10", "1E-10", "1e", "1e+", "1e-x", "  42abc",
        "\t\n 3.25", "inf", "-INF", "infinity", "Infinityx", "infi", "nan", "-nan", "NaN(123abc)", "nan(", "nanx",
        "0x1p3", "0X1.8P-2", "0x", "0x.", "0x.8", "0x1.fffffffffffff7p1023", "0x1p-1074", "0x1p-1075", "0x1.8p-1075",
        "1e308", "1.8e308", "-1.8e308", "4.9e-324", "2.4703282292062327e-324", "2.4703282292062328e-324",
        "2.2250738585072011e-308", "2.2250738585072012e-308", "1e-400", "123456789012345678901234567890",
        "0.000000000000000000000000000000000000000000001", "9007199254740993", "9007199254740992.5",
        "1.00000000000000011102230246251565404236316680908203125", "1.00000000000000011102230246251565404236316680908203124",
        "179769313486231580793728971405303415079934132710037826936173778980444968292764750946649017977587207096330286416692887910946555547851940402630657488671505820681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497791.9999999",
        "3.4028235e38", "3.4028236e38", "1.17549435e-38", "1.4e-45", "7.0e-46", "+.e1", "-x", "",
        "1_000", "0x1P+", "0x1p-", "1.5e999999999999", "1.5e-999999999999", "00000000000000000000000001.5",
    };
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++)
        check_strtod(fixed[i]);
    char buf[128];
    for (int i = 0; i < 300000; i++) {
        uint64_t u = rnd();
        double d;
        memcpy(&d, &u, 8);
        if (isnan(d)) continue;
        int prec = (int)(rnd() % 20) + 1;
        switch (i % 4) {
        case 0: snprintf(buf, sizeof buf, "%.*e", prec, d); break;
        case 1: snprintf(buf, sizeof buf, "%.*g", prec, ldexp(d, -(int)(rnd() % 50))); break;
        case 2: snprintf(buf, sizeof buf, "%.17g", d); break;
        default: { /* long random digit strings with exponent */
            int n = (int)(rnd() % 40) + 1, k = 0;
            if (rnd() & 1) buf[k++] = '-';
            for (int j = 0; j < n; j++) {
                buf[k++] = (char)('0' + rnd() % 10);
                if (j == (int)(rnd() % (n + 1))) buf[k++] = '.';
            }
            snprintf(buf + k, sizeof buf - k, "e%d", (int)(rnd() % 700) - 350);
        }
        }
        check_strtod(buf);
        if (i % 50 == 0) { /* hex float round trip */
            snprintf(buf, sizeof buf, "%a", d);
            check_strtod(buf);
        }
    }

    static const char *ints[] = { "0", "-0", "123", "-123", "+77", "  -0x1F", "0x", "0X", "0xg", "0777", "08", "z",
                                  "2147483647", "2147483648", "-2147483649", "9223372036854775807", "9223372036854775808",
                                  "-9223372036854775808", "-9223372036854775809", "18446744073709551615",
                                  "18446744073709551616", "-18446744073709551615", "99999999999999999999999",
                                  "-99999999999999999999999", "zz", "ZZZZZZZZZZZZZZZZZ", "1010", "  \t+12abc", "-", "+", "" };
    static const int bases[] = { 0, 2, 8, 10, 16, 36 };
    for (size_t i = 0; i < sizeof ints / sizeof *ints; i++)
        for (size_t b = 0; b < sizeof bases / sizeof *bases; b++)
            check_strtol(ints[i], bases[b]);
    for (int i = 0; i < 20000; i++) {
        snprintf(buf, sizeof buf, (i & 1) ? "%lld" : "%#llx", (long long)rnd() >> (rnd() % 64));
        check_strtol(buf, (i & 1) ? 10 : 0);
    }

    /* sscanf */
#define SCAN2(str, fmt, T1, T2) do {                                                    \
        T1 a1 = 0, b1 = 0; T2 a2 = 0, b2 = 0;                                         \
        int r1 = sscanf(str, fmt, &a1, &a2), r2 = czl_sscanf(str, fmt, &b1, &b2);    \
        if (r1 != r2 || memcmp(&a1, &b1, sizeof a1) || memcmp(&a2, &b2, sizeof a2))   \
            FAIL("sscanf(\"%s\", \"%s\") host %d ours %d", str, fmt, r1, r2);          \
    } while (0)
    SCAN2("12 34", "%d %d", int, int);
    SCAN2("12,34", "%d,%d", int, int);
    SCAN2("12;34", "%d,%d", int, int);
    SCAN2("", "%d %d", int, int);
    SCAN2("   ", "%d %d", int, int);
    SCAN2("x", "%d %d", int, int);
    SCAN2("-0x1f 077", "%i %i", int, int);
    SCAN2("ff 777", "%x %o", unsigned, unsigned);
    SCAN2("4294967295 -1", "%u %u", unsigned, unsigned);
    SCAN2("123456789 987654321", "%3d%4d", int, int);
    SCAN2("1.5 -2.25e3", "%f %lf", float, double);
    SCAN2("1e400 nan", "%lf %lf", double, double);
    SCAN2("0x1.8p1 inf", "%la %le", double, double);
    SCAN2("3.14159 2.71828", "%4lf %lg", double, double);
    SCAN2("9223372036854775807 -9223372036854775808", "%lld %lld", long long, long long);
    SCAN2("200 300", "%hhd %hd", signed char, short);
    SCAN2("200 70000", "%hhu %hu", unsigned char, unsigned short);
    SCAN2("42 43", "%*d %d", int, int);
    SCAN2("42 %43", "%d %%%d", int, int);
    SCAN2("  -", "%d %d", int, int);
    SCAN2("12abc", "%d%n", int, int);
    SCAN2("10 20", "%2$d %1$d", int, int);
    {
        char s1[32] = "", s2[32] = "", t1[32] = "", t2[32] = "";
        int r1 = sscanf("hello world-x", "%s %[a-z]", s1, s2);
        int r2 = czl_sscanf("hello world-x", "%s %[a-z]", t1, t2);
        if (r1 != r2 || strcmp(s1, t1) || strcmp(s2, t2)) FAIL("sscanf %%s %%[");
        memset(s1, 0, sizeof s1); memset(t1, 0, sizeof t1);
        r1 = sscanf("key=value;rest", "%[^=]=%[^;]", s1, s2);
        r2 = czl_sscanf("key=value;rest", "%[^=]=%[^;]", t1, t2);
        if (r1 != r2 || strcmp(s1, t1) || strcmp(s2, t2)) FAIL("sscanf %%[^=]");
        memset(s1, 0, sizeof s1); memset(t1, 0, sizeof t1);
        r1 = sscanf("abcdef", "%3c%2s", s1, s2);
        r2 = czl_sscanf("abcdef", "%3c%2s", t1, t2);
        if (r1 != r2 || memcmp(s1, t1, 4) || strcmp(s2, t2)) FAIL("sscanf %%3c");
        r1 = sscanf("]x-", "%[]x-]", s1);
        r2 = czl_sscanf("]x-", "%[]x-]", t1);
        if (r1 != r2 || strcmp(s1, t1)) FAIL("sscanf %%[]x-]");
        void *p1 = 0, *p2 = 0;
        r1 = sscanf("0x1234abcd", "%p", &p1);
        r2 = czl_sscanf("0x1234abcd", "%p", &p2);
        if (r1 != r2 || p1 != p2) FAIL("sscanf %%p");
        char *m = NULL;
        r2 = czl_sscanf("dynamic string", "%ms", &m);
        if (r2 != 1 || !m || strcmp(m, "dynamic")) FAIL("sscanf %%ms");
        free(m);
        int n = -1, v = 0;
        r2 = czl_sscanf("  77  ", " %d %n", &v, &n);
        if (r2 != 1 || v != 77 || n != 6) FAIL("sscanf %%n trailing ws: r=%d v=%d n=%d", r2, v, n);
    }
    /* random round trips of doubles through %la / %.17lg */
    for (int i = 0; i < 20000; i++) {
        uint64_t u = rnd();
        double d, a = 0, b = 0;
        memcpy(&d, &u, 8);
        if (isnan(d)) continue;
        snprintf(buf, sizeof buf, (i & 1) ? "%.17g" : "%a", d);
        int r1 = sscanf(buf, "%lf", &a), r2 = czl_sscanf(buf, "%lf", &b);
        if (r1 != r2 || !same_double(a, b) || !same_double(b, d)) FAIL("sscanf(\"%s\") round trip", buf);
    }

    printf("scanf/strtod: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails;
}
