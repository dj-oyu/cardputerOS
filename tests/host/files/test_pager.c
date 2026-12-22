/* Text pager of the Files viewer (apps/files/pager.c); see run.sh. */
#include "pager.h"
#include "appkit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; if (fails < 20) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECKEQ(e, w) do { long long v_ = (long long)(e), w_ = (long long)(w); checks++; if (v_ != w_) { fails++; \
    if (fails < 20) printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #e, v_, w_); } } while (0)

typedef struct { const char *t; u64 n; u64 bad; u64 bytes; } src_t;

static ssize_t rd(pager_t *p, u64 off, void *buf, size_t n)
{
    src_t *s = p->ctx;
    if (off >= s->n)
        return 0;
    n = CZ_MIN(n, (size_t)(s->n - off));
    n = CZ_MIN(n, (size_t)(5000 + off % 4096));     /* short reads happen */
    if (s->bad && off + n > s->bad)
        return -CZ_EIO;
    memcpy(buf, s->t + off, n);
    s->bytes += n;
    return (ssize_t)n;
}

static u32 rnd(void)
{
    static u32 x = 0x9E3779B9;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

/* Everything the pager says about a text, against wrapping it in one go. */
static void against_model(const char *t, size_t n, int cols, const char *what)
{
    src_t s = { .t = t, .n = n };
    pager_t p = { .read = rd, .ctx = &s };
    CHECKEQ(pg_init(&p, n, cols), 0);
    u64 *st = malloc((n + 2) * sizeof *st), *ln = malloc((n + 2) * sizeof *ln);
    int cnt = 0, f0 = fails;
    u64 line = 1;
    for (size_t i = 0; i < n;) {
        size_t e, nx;
        ak_wrap_one(t, n, i, true, cols, &e, &nx);
        st[cnt] = i;
        ln[cnt++] = line;
        line += t[nx - 1] == '\n' && nx > i;
        i = nx;
    }
    while (pg_scan(&p, 300000))
        ;
    CHECK(pg_scanned(&p));
    CHECKEQ(pg_lines(&p), n ? line - (t[n - 1] == '\n') : 0);
    /* forward from the start */
    u64 off = 0;
    for (int i = 0; i < cnt; i++) {
        CHECKEQ(off, st[i]);
        off = pg_next(&p, off, NULL);
    }
    CHECKEQ(off, n);
    /* back from the end, one by one and in pages */
    for (int i = cnt - 1; i >= 0; i -= 1 + (cnt > 3000 ? (int)(rnd() % 40) : 0)) {
        CHECKEQ(pg_back(&p, i + 1 < cnt ? st[i + 1] : n, 1), st[i]);
        CHECKEQ(pg_line(&p, st[i]), ln[i]);
    }
    for (int k = 0; k < 300 && cnt; k++) {
        int i = (int)(rnd() % (u32)cnt), d = (int)(rnd() % 100);
        CHECKEQ(pg_back(&p, st[i], d), st[CZ_MAX(0, i - d)]);
        CHECKEQ(pg_forward(&p, st[i], d), i + d < cnt ? st[i + d] : n);
        CHECKEQ(pg_line(&p, st[i]), ln[i]);
        u64 at = st[i] + rnd() % ((i + 1 < cnt ? st[i + 1] : n) - st[i]);
        CHECKEQ(pg_sync(&p, at), st[i]);
        u64 lo;
        CHECKEQ(pg_line_start(&p, ln[i], &lo), 1);
        CHECK(lo <= st[i] && (lo == 0 || t[lo - 1] == '\n') && !memchr(t + lo, '\n', (size_t)(st[i] - lo)));
    }
    u64 lo;
    CHECKEQ(pg_line_start(&p, pg_lines(&p) + 1, &lo), -1);
    if (fails != f0)
        printf("  ... in \"%s\", %d columns\n", what, cols);
    free(st);
    free(ln);
    pg_free(&p);
}

/* Lines up to maxl bytes, words, tabs, two- and three-byte characters, CR LF. */
static char *make_text(size_t n, u32 maxl)
{
    static const char *const pieces[] = { "word ", "a", "longer-word ", "日本語", "é", "\t", "  ", "x.y,z" };
    char *t = malloc(n + 32);
    size_t o = 0;
    while (o < n) {
        size_t l = rnd() % maxl, e = o + l;
        while (o < e && o < n) {
            const char *s = pieces[rnd() % 8];
            memcpy(t + o, s, strlen(s));
            o += strlen(s);
        }
        if (rnd() % 8 == 0)
            t[o++] = '\r';
        t[o++] = '\n';
    }
    return t;
}

static void test_model(void)
{
    against_model("", 0, 10, "empty");
    against_model("x", 1, 10, "x");
    against_model("\n", 1, 10, "newline");
    against_model("a\n\n\nb", 5, 10, "blank lines");
    against_model("one two three four five six", 27, 9, "no newline");
    for (int k = 0; k < 12; k++) {
        static const u32 maxl[] = { 3, 60, 400, 9000 };
        size_t n = k < 6 ? 5000 + rnd() % 3000 : 300000 + rnd() % 100000;
        char *t = make_text(n, maxl[k % 4]);
        against_model(t, n, k % 3 == 0 ? 39 : k % 3 == 1 ? 52 : 5, "random");
        free(t);
    }
}

/* One line without an end: no breaks to find, still every step fits. */
static void test_giant_line(void)
{
    size_t n = 3000000;
    char *t = malloc(n);
    for (size_t i = 0; i < n; i++)
        t[i] = "日本語"[i % 9];
    src_t s = { .t = t, .n = n };
    pager_t p = { .read = rd, .ctx = &s };
    CHECKEQ(pg_init(&p, n, 50), 0);
    u64 off = pg_sync(&p, n / 2);
    CHECK(off <= n / 2 && n / 2 - off < 200);
    CHECK(((u8)t[off] & 0xC0) != 0x80);
    for (int i = 0; i < 2000; i++) {
        u64 prev = pg_back(&p, off, 1);
        CHECK(prev < off && off - prev <= 200);
        CHECK(((u8)t[prev] & 0xC0) != 0x80);
        off = prev;
    }
    u64 end = pg_back(&p, n, 14);
    CHECK(pg_forward(&p, end, 14) == n && pg_forward(&p, end, 13) < n);
    pg_free(&p);
    free(t);
}

/* Pixels: 6 for ASCII, 8 for others.  Every line fits, and the next piece would not. */
static int wide(pager_t *p, const char *ch, size_t n)
{
    (void)p; (void)ch;
    return n > 1 ? 8 : 6;
}

static void test_wide(void)
{
    enum { W = 312 };
    size_t n = 200000;
    char *t = make_text(n, 900);
    src_t s = { .t = t, .n = n };
    pager_t p = { .read = rd, .ctx = &s, .width = wide };
    CHECKEQ(pg_init(&p, n, W), 0);
    p.adv = 6;
    p.width = wide;
    u64 off = 0, end;
    while (off < n) {
        u64 next = pg_next(&p, off, &end);
        int px = 0, col = 0, i;
        bool blank = false;
        for (i = (int)off; i < (int)next && t[i] != '\n';) {
            int l = 1;
            while (((u8)t[i + l] & 0xC0) == 0x80)
                l++;
            int k = t[i] == '\t' ? 4 - col % 4 : t[i] != '\r';
            px += l > 1 ? 8 : 6 * k;
            col += k;
            blank |= t[i] == ' ' || t[i] == '\t';
            i += l;
        }
        CHECK(px <= W);
        if (next < n && t[next - 1] != '\n' && !blank)      /* cut only when full */
            CHECK(px > W - 24);
        off = next;
    }
    pg_free(&p);
    free(t);
}

static void test_failures(void)
{
    size_t n = 600000;
    char *t = make_text(n, 80);
    src_t s = { .t = t, .n = n };
    pager_t p = { .read = rd, .ctx = &s };
    CHECKEQ(pg_init(&p, n, 52), 0);
    u64 off = pg_sync(&p, 100000), end;
    /* a read error: what is in memory stays, everything returns */
    s.bad = 200000;
    CHECK(pg_forward(&p, off, 30) > off);
    pg_forward(&p, off, 100000);
    CHECKEQ(p.err, -CZ_EIO);
    size_t av;
    pg_at(&p, off, 100, &av);
    CHECK(av >= 100);
    CHECK(!pg_scan(&p, 1 << 20));
    CHECK(!pg_scanned(&p));
    pg_back(&p, n, 20);
    pg_sync(&p, 550000);
    pg_line(&p, 550000);
    /* it can be read again */
    s.bad = 0;
    p.err = 0;
    CHECK(pg_forward(&p, pg_sync(&p, 550000), 5) > 550000);
    while (pg_scan(&p, 1 << 20))
        ;
    CHECK(pg_scanned(&p));
    /* the file shrinks between two reads */
    s.n = 300000;
    off = pg_sync(&p, 200000);
    CHECK(pg_forward(&p, off, 100000) == p.size);
    CHECKEQ(p.size, 300000);
    s.n = 0;
    pg_reset(&p, 1000);
    CHECKEQ(pg_next(&p, 0, &end), 0);
    CHECKEQ(p.size, 0);
    CHECKEQ(pg_back(&p, 0, 5), 0);
    CHECKEQ(pg_sync(&p, 5), 0);
    pg_free(&p);
    free(t);
}

/* 4 GiB - 1: line k is "%08x" of k and a newline, 9 bytes. */
static u64 vbytes;
static ssize_t vread(pager_t *p, u64 off, void *buf, size_t n)
{
    char *o = buf;
    n = CZ_MIN(n, (size_t)(p->size - off));
    vbytes += n;
    for (size_t i = 0; i < n; i++) {
        u64 at = off + i;
        u32 k = (u32)(at / 9), c = (u32)(at % 9);
        o[i] = c == 8 ? '\n' : "0123456789abcdef"[(k >> (28 - 4 * c)) & 15];
    }
    return (ssize_t)n;
}

static void test_huge(void)
{
    const u64 size = 0xFFFFFFFFull;
    pager_t p = { .read = vread };
    CHECKEQ(pg_init(&p, size, 52), 0);
    /* to the end and half way at once, without reading what is in between */
    u64 last = pg_back(&p, size, 14);
    CHECKEQ(pg_forward(&p, last, 14), size);
    CHECKEQ(last % 9, 0);
    u64 mid = pg_sync(&p, size / 2);
    CHECKEQ(mid, size / 2 / 9 * 9);
    CHECKEQ(pg_line(&p, mid), 0);
    CHECK(vbytes < 1 << 20);
    u64 off;
    CHECKEQ(pg_line_start(&p, 1000000, &off), 0);
    /* 600 MiB counted: more than the table holds at the first step size */
    pg_scan(&p, 600ull << 20);
    CHECK(p.step > PG_CHUNK && p.nix <= PG_IX);
    CHECKEQ(pg_line_start(&p, 1000000, &off), 1);
    CHECKEQ(off, 999999ull * 9);
    CHECKEQ(pg_line_start(&p, 69000000, &off), 1);
    CHECKEQ(off, 68999999ull * 9);
    vbytes = 0;
    CHECKEQ(pg_line(&p, 68999999ull * 9), 69000000);
    CHECKEQ(pg_line(&p, 12345678ull * 9), 12345679);
    CHECK(vbytes <= 3 * p.step);
    pg_free(&p);
}

int main(void)
{
    test_model();
    test_giant_line();
    test_wide();
    test_failures();
    test_huge();
    printf("files pager: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
