/* libc self test (build with -D CZ_SELFTEST_LIBC), run under QEMU:
 *   python3 tools/build.py -B build/libc -j4 -D CZ_SELFTEST_LIBC
 *   python3 tools/emu/czrun.py -k build/libc/kernel8.img --expect "LIBC SELFTEST (PASSED|FAILED)"
 * Spot checks of libm, printf/scanf, time, setjmp, UTF-8 and FILE on the
 * RAM filesystem (/tmp), then a benchmark of the AArch64 assembly string
 * routines against the portable C versions (cz_c_*).  The thorough tests
 * are the host tests: tests/host/libc/run.sh.                              */
#ifdef CZ_SELFTEST_LIBC
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <cz/utf8.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <setjmp.h>
#include <inttypes.h>
#include <errno.h>
#include <unistd.h>
#include <wchar.h>
#include <limits.h>
#include <endian.h>

#define T "libctest"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; CZ_LOGE(T, "FAIL %s:%d: %s", __FILE__, __LINE__, #c); } } while (0)

void *cz_c_memcpy(void *, const void *, size_t);
void *cz_c_memmove(void *, const void *, size_t);
void *cz_c_memset(void *, int, size_t);
int cz_c_memcmp(const void *, const void *, size_t);
size_t cz_c_strlen(const char *);
char *cz_c_strchr(const char *, int);
int cz_c_strcmp(const char *, const char *);

static u64 bits(double d) { u64 u; memcpy(&u, &d, 8); return u; }
static int ulps(double a, double b)
{
    u64 x = bits(a), y = bits(b);
    u64 d = x > y ? x - y : y - x;
    return d > 1000 ? 1000 : (int)d;
}

/* ------------------------------------------------------------------ math */
static void test_math(void)
{
    volatile double one = 1.0, two = 2.0, ten = 10.0, half = 0.5, m = -2.5, big = 1e300;
    volatile float onef = 1.0f, twof = 2.0f;
    CHECK(sqrt(two) == M_SQRT2);
    CHECK(sqrtf(twof) == 1.41421354f);
    CHECK(ulps(exp(one), M_E) <= 1);
    CHECK(ulps(log(ten), M_LN10) <= 1);
    CHECK(ulps(log2(ten), 3.321928094887362) <= 1);
    CHECK(bits(sin(one)) == 0x3feaed548f090ceeULL);
    CHECK(bits(cos(one)) == 0x3fe14a280fb5068cULL);
    CHECK(ulps(tan(one), 1.5574077246549023) <= 1);
    CHECK(ulps(atan2(one, one) * 4, M_PI) <= 1);
    CHECK(ulps(asin(one) * 2, M_PI) <= 1);
    CHECK(ulps(pow(two, half), M_SQRT2) <= 1);
    CHECK(pow(two, ten) == 1024.0);
    CHECK(cbrt(27.0 * one) == 3.0);
    CHECK(hypot(3.0 * one, 4.0 * one) == 5.0);
    CHECK(floor(m) == -3.0 && ceil(m) == -2.0 && round(m) == -3.0 && trunc(m) == -2.0 && rint(m) == -2.0);
    CHECK(lround(m) == -3 && llround(2.5 * one) == 3 && lrint(m) == -2);
    CHECK(fmod(10.0 * one, 3.0) == 1.0 && remainder(10.0 * one, 3.0) == 1.0);
    int e;
    CHECK(frexp(ten, &e) == 0.625 && e == 4);
    CHECK(ldexp(one, 10) == 1024.0 && scalbn(one, -1) == 0.5);
    CHECK(tgamma(5.0 * one) == 24.0);
    CHECK(ulps(lgamma(10.0 * one), 12.801827480081469) <= 1);
    CHECK(ulps(erf(half), 0.5204998778130465) <= 1);
    CHECK(ulps(sinh(one), 1.1752011936438014) <= 1 && ulps(tanh(half), 0.46211715726000974) <= 1);
    CHECK(ulps(expm1(1e-10 * one), 1.00000000005e-10) <= 1 && ulps(log1p(1e-10 * one), 9.9999999995e-11) <= 1);
    CHECK(isinf(exp(big)) && exp(-big) == 0.0);
    CHECK(isnan(sqrt(-one)) && isnan(log(-one)) && isinf(log(0.0 * one)));
    CHECK(fpclassify(one) == FP_NORMAL && fpclassify(5e-324 * one) == FP_SUBNORMAL && fpclassify(0.0 * one) == FP_ZERO);
    CHECK(signbit(-0.0 * one) && !signbit(one) && copysign(3.0, m) == -3.0);
    CHECK(sinf(onef) == 0.84147096f && ulps(expf(onef), 2.7182817459106445) == 0);
    CHECK(fmax(one, NAN) == 1.0 && fmin(m, one) == m);
}

/* --------------------------------------------------------- printf / scanf */
static void test_format(void)
{
    char b[128];
    static const struct { const char *fmt; double v; const char *exp; } fd[] = {
        { "%.17g", 0.1, "0.10000000000000001" }, { "%e", 12345.678, "1.234568e+04" },
        { "%a", 1.0, "0x1p+0" }, { "%08.3f", -3.14159, "-003.142" }, { "%g", 1e-5, "1e-05" },
        { "%g", 123456789.0, "1.23457e+08" }, { "%.0f", 2.5, "2" }, { "%.3f", 1e21, "1000000000000000000000.000" },
        { "%f", 1.0 / 0.0, "inf" }, { "%+.2e", 0.0, "+0.00e+00" }, { "%G", 1e100, "1E+100" },
        { "%.20f", 1e-20, "0.00000000000000000001" },
    };
    for (size_t i = 0; i < sizeof fd / sizeof *fd; i++) {
        snprintf(b, sizeof b, fd[i].fmt, fd[i].v);
        if (strcmp(b, fd[i].exp)) CZ_LOGE(T, "printf %s -> [%s] expected [%s]", fd[i].fmt, b, fd[i].exp);
        CHECK(strcmp(b, fd[i].exp) == 0);
    }
    snprintf(b, sizeof b, "%" PRId64 " %" PRIu64 " %" PRIx64 " %" PRIi8 " %" PRIu16 " %" PRIdMAX " %" PRIuPTR,
             INT64_MIN, UINT64_MAX, (uint64_t)0xdeadbeefcafe, (int8_t)-5, (uint16_t)65535, (intmax_t)-1, (uintptr_t)4096);
    CHECK(strcmp(b, "-9223372036854775808 18446744073709551615 deadbeefcafe -5 65535 -1 4096") == 0);
    snprintf(b, sizeof b, "[%5s|%-5s|%.2s|%c|%5.1f%%|%zu|%lc|%ls]", "ab", "cd", "efgh", 'x', 99.44, (size_t)7, (wint_t)0xE9, L"\u4e2d");
    CHECK(strcmp(b, "[   ab|cd   |ef|x| 99.4%|7|\xC3\xA9|\xE4\xB8\xAD]") == 0);
    CHECK(snprintf(NULL, 0, "%d", 123456) == 6);
    char *dyn = NULL;
    CHECK(asprintf(&dyn, "%s-%04d", "dyn", 42) == 8 && dyn && strcmp(dyn, "dyn-0042") == 0);
    free(dyn);

    /* round trip of random doubles through %.17g and strtod */
    u64 s = 0x9e3779b97f4a7c15ULL;
    int bad = 0;
    for (int i = 0; i < 3000; i++) {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        double d;
        memcpy(&d, &s, 8);
        if (isnan(d)) continue;
        snprintf(b, sizeof b, (i & 1) ? "%.17g" : "%a", d);
        char *end;
        double r = strtod(b, &end);
        if (bits(r) != bits(d) || *end) bad++;
    }
    CHECK(bad == 0);
    int a = 0, n = 0;
    unsigned x = 0;
    float f = 0;
    char w[16] = "", set[16] = "";
    CHECK(sscanf("  -17 0x1F word 2.5e1 abc123", "%d %x %15s %f %15[a-z]%n", &a, &x, w, &f, set, &n) == 5);
    CHECK(a == -17 && x == 31 && strcmp(w, "word") == 0 && f == 25.0f && strcmp(set, "abc") == 0 && n == 25);
    long long ll = 0;
    CHECK(sscanf("9223372036854775807", "%lld", &ll) == 1 && ll == INT64_MAX);
    errno = 0;
    CHECK(strtol("99999999999999999999", NULL, 10) == LONG_MAX && errno == ERANGE);
    CHECK(strtoul("0x7fffffff", NULL, 0) == 0x7fffffffUL && atoi("-12abc") == -12);
}

/* ------------------------------------------------------------------- time */
static void test_time(void)
{
    struct tm tm;
    time_t t = 1700000000;
    char b[64];
    CHECK(gmtime_r(&t, &tm) != NULL);
    CHECK(strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S %a %j %V %z", &tm) > 0);
    CHECK(strcmp(b, "2023-11-14 22:13:20 Tue 318 46 +0000") == 0);
    CHECK(timegm(&tm) == t);
    t = 0;
    gmtime_r(&t, &tm);
    CHECK(tm.tm_year == 70 && tm.tm_wday == 4 && tm.tm_yday == 0);
    t = -1;
    gmtime_r(&t, &tm);
    CHECK(tm.tm_year == 69 && tm.tm_mon == 11 && tm.tm_mday == 31 && tm.tm_hour == 23);
    t = 4102444800LL;    /* 2100-01-01 (not a leap year) */
    gmtime_r(&t, &tm);
    tm.tm_mday += 59;    /* -> March 1st */
    CHECK(timegm(&tm) == 4102444800LL + 59 * 86400LL && tm.tm_mon == 2 && tm.tm_mday == 1);
    time_t now = time(NULL);
    CHECK(now == (time_t)cz_wallclock() || now == (time_t)cz_wallclock() - 1);
    struct tm lt;
    CHECK(localtime_r(&now, &lt) != NULL && mktime(&lt) == now);
    CZ_LOGI(T, "local time %04d-%02d-%02d %02d:%02d:%02d (UTC%+ld min)", lt.tm_year + 1900, lt.tm_mon + 1,
            lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec, lt.tm_gmtoff / 60);
    struct timespec a, c;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &a) == 0);
    u64 t0 = cz_time_us();
    CHECK(usleep(3000) == 0);
    struct timespec req = { 0, 2000000 };
    CHECK(nanosleep(&req, NULL) == 0);
    CHECK(cz_time_us() - t0 >= 5000);
    CHECK(clock_gettime(CLOCK_MONOTONIC, &c) == 0);
    CHECK((c.tv_sec - a.tv_sec) * 1000000000LL + (c.tv_nsec - a.tv_nsec) >= 5000000LL);
    CHECK(clock() >= 0);
}

/* ------------------------------------------------------- setjmp / utf8 */
static jmp_buf jb;
static volatile int jump_depth;
static __attribute__((noinline)) void jump_deep(int n)
{
    volatile char pad[64];
    pad[0] = (char)n;
    if (n <= 0) {
        void (*volatile jump)(jmp_buf, int) = longjmp;   /* hides noreturn from -Winfinite-recursion */
        jump(jb, 42);
        return;
    }
    jump_deep(n - 1);
    jump_depth += pad[0];   /* never reached: keeps the frames alive */
}

static void test_misc(void)
{
    volatile int count = 0;
    int r = setjmp(jb);
    count++;
    if (r == 0) {
        jump_deep(20);
        CHECK(0);
    }
    CHECK(r == 42 && count == 2);
    r = setjmp(jb);
    if (r == 0) longjmp(jb, 0);
    CHECK(r == 1);

    const char *s = "a\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80";
    uint32_t cp;
    CHECK(cz_utf8_strlen(s) == 4 && cz_utf8_validate(s, strlen(s)));
    CHECK(cz_utf8_decode(s + 3, 3, &cp) == 3 && cp == 0x4E2D);
    char enc[4];
    CHECK(cz_utf8_encode(0x1F600, enc) == 4 && memcmp(enc, s + 6, 4) == 0);
    CHECK(!cz_utf8_validate("\xED\xA0\x80", 3) && cz_utf8_width(0x4E2D) == 2);
    wchar_t wb[8];
    CHECK(mbstowcs(wb, s, 8) == 4 && wb[3] == 0x1F600);
    CHECK(strcmp(strerror(ENOENT), "No such file or directory") == 0);
    CHECK(htons(0x1234) == 0x3412 && ntohl(0x12345678) == 0x78563412);
}

/* ------------------------------------------------------------------- FILE */
static void test_file(void)
{
    const char *dir = cz_is_mounted("/tmp") ? "/tmp" : cz_is_mounted("/sd") ? "/sd" : NULL;
    if (!dir) {
        CZ_LOGW(T, "no filesystem mounted: FILE test skipped");
        return;
    }
    char path[64], path2[64];
    snprintf(path, sizeof path, "%s/libctest.txt", dir);
    snprintf(path2, sizeof path2, "%s/libctest2.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    for (int i = 0; i < 1000; i++)
        CHECK(fprintf(f, "line %04d %9.3f\n", i, i * 0.5) == 20);
    CHECK(ftell(f) == 20000);
    CHECK(fclose(f) == 0);

    f = fopen(path, "r+");
    CHECK(f != NULL);
    if (!f) return;
    char line[64];
    int i = 0, val = -1;
    float x;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "line %d %f", &val, &x) != 2 || val != i || x != i * 0.5f) break;
        i++;
    }
    CHECK(i == 1000 && feof(f));
    CHECK(fseek(f, 20 * 500 + 5, SEEK_SET) == 0 && fscanf(f, "%d", &val) == 1 && val == 500);
    CHECK(fseek(f, -20, SEEK_END) == 0 && fgetc(f) == 'l' && ungetc('L', f) == 'L' && fgetc(f) == 'L');
    CHECK(fseek(f, 0, SEEK_CUR) == 0 && fputs("INE", f) == 0 && ftell(f) == 19984);
    rewind(f);
    static char buf[20000];
    CHECK(fread(buf, 1, sizeof buf, f) == sizeof buf && memcmp(buf + 19980, "lINE 0999", 9) == 0);
    CHECK(fgetc(f) == EOF && feof(f));
    CHECK(fclose(f) == 0);

    f = fopen(path, "a");
    CHECK(f && fputs("tail\n", f) == 0 && fclose(f) == 0);
    CHECK(rename(path, path2) == 0);
    f = fopen(path2, "rb");
    CHECK(f && fseek(f, -5, SEEK_END) == 0 && fgets(line, sizeof line, f) && strcmp(line, "tail\n") == 0);
    if (f) fclose(f);
    CHECK(fopen(path, "r") == NULL && errno == ENOENT);
    CHECK(remove(path2) == 0);
    CHECK(printf("%s", "") == 0);
}

/* -------------------------------------------------------------- benchmark */
typedef struct {
    const char *name;
    void (*run)(int which, u8 *a, u8 *b, size_t n, int reps);
    size_t size;
    int reps;
} bench_t;

static volatile uintptr_t sink;

static void b_memcpy(int w, u8 *a, u8 *b, size_t n, int reps)
{
    for (int i = 0; i < reps; i++) sink += (uintptr_t)(w ? memcpy(a + (i & 7), b, n) : cz_c_memcpy(a + (i & 7), b, n));
}
static void b_memmove(int w, u8 *a, u8 *b, size_t n, int reps)
{
    for (int i = 0; i < reps; i++) sink += (uintptr_t)(w ? memmove(a + 1, a, n) : cz_c_memmove(a + 1, a, n));
}
static void b_memset(int w, u8 *a, u8 *b, size_t n, int reps)
{
    for (int i = 0; i < reps; i++) sink += (uintptr_t)(w ? memset(a, 0x55, n) : cz_c_memset(a, 0x55, n));
}
static void b_bzero(int w, u8 *a, u8 *b, size_t n, int reps)   /* DC ZVA path */
{
    for (int i = 0; i < reps; i++) sink += (uintptr_t)(w ? memset(a, 0, n) : cz_c_memset(a, 0, n));
}
static void b_memcmp(int w, u8 *a, u8 *b, size_t n, int reps)
{
    for (int i = 0; i < reps; i++) sink += (uintptr_t)(w ? memcmp(a, b, n) : cz_c_memcmp(a, b, n));
}
static void b_strlen(int w, u8 *a, u8 *b, size_t n, int reps)
{
    for (int i = 0; i < reps; i++) sink += w ? strlen((char *)a) : cz_c_strlen((char *)a);
}
static void b_strchr(int w, u8 *a, u8 *b, size_t n, int reps)
{
    for (int i = 0; i < reps; i++) sink += (uintptr_t)(w ? strchr((char *)a, '#') : cz_c_strchr((char *)a, '#'));
}
static void b_strcmp(int w, u8 *a, u8 *b, size_t n, int reps)
{
    for (int i = 0; i < reps; i++) sink += (uintptr_t)(w ? strcmp((char *)a, (char *)b) : cz_c_strcmp((char *)a, (char *)b));
}

static __attribute__((unused)) int bench(void)
{
    const bench_t list[] = {
        { "memcpy 64B", b_memcpy, 64, 20000 },      { "memcpy 4K", b_memcpy, 4096, 2000 },
        { "memcpy 1M", b_memcpy, 1 << 20, 8 },      { "memmove 4K", b_memmove, 4096, 2000 },
        { "memset 4K", b_memset, 4096, 2000 },      { "memset 1M", b_memset, 1 << 20, 8 },
        { "memset0 4K", b_bzero, 4096, 2000 },      { "memset0 1M", b_bzero, 1 << 20, 8 },
        { "memset 100B", b_memset, 100, 20000 },
        { "memcmp 4K", b_memcmp, 4096, 2000 },      { "strlen 4K", b_strlen, 4096, 2000 },
        { "strchr 4K", b_strchr, 4096, 2000 },      { "strcmp 4K", b_strcmp, 4096, 2000 },
    };
    size_t sz = (1 << 20) + 64;
    u8 *a = malloc(sz), *b = malloc(sz);
    if (!a || !b) {
        free(a); free(b);
        return -1;
    }
    int c_wins = 0;
    for (size_t i = 0; i < sizeof list / sizeof *list; i++) {
        const bench_t *t = &list[i];
        memset(a, 'x', sz);
        memset(b, 'x', sz);
        a[t->size] = b[t->size] = 0;     /* string end */
        u64 us[2];
        for (int w = 0; w < 2; w++) {
            t->run(w, a, b, t->size, 1);   /* warm up */
            u64 t0 = cz_time_us();
            t->run(w, a, b, t->size, t->reps);
            us[w] = cz_time_us() - t0;
            if (!us[w]) us[w] = 1;
        }
        u64 bytes = (u64)t->size * (u64)t->reps;
        CZ_LOGI(T, "bench %-11s C %6llu MB/s   asm %6llu MB/s   (x%llu.%02llu)", t->name,
                (unsigned long long)(bytes / us[0]), (unsigned long long)(bytes / us[1]),
                (unsigned long long)(us[0] / us[1]), (unsigned long long)(us[0] * 100 / us[1] % 100));
        if (us[1] > us[0] + us[0] / 10)
            c_wins++;
    }
    free(a);
    free(b);
    return c_wins;
}

static void libctest_thread(void *arg)
{
    cz_sleep_us(300000);   /* let the rest of the system settle */
    CZ_LOGI(T, "libc self test starting");
    test_math();
    test_format();
    test_time();
    test_misc();
    test_file();
#ifndef CZ_LIBC_NO_ASM
    int c_wins = bench();
    if (c_wins > 0)
        CZ_LOGW(T, "the C version was faster in %d benchmark(s)", c_wins);
#endif
    CZ_LOGI(T, "%s (%d checks, %d failures)", fails ? "LIBC SELFTEST FAILED" : "LIBC SELFTEST PASSED", checks, fails);
}

static int libctest_init(void)
{
    cz_thread_create("libctest", libctest_thread, NULL, 32 * 1024, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(libctest_init, CZ_INIT_APP);
#endif
