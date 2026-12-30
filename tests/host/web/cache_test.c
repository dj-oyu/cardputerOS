/* lib/web/cache.c: what servers, clocks and damaged files can say.  ASan and UBSan watch.  Run by
 * tools/web_engine.py test (tests/host/web/run.sh). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cache.h"

#define NOW  1800000000ll                /* Fri, 15 Jan 2027 08:00:00 GMT */
#define DATE "Date: Fri, 15 Jan 2027 08:00:00 GMT\r\n"
#define DAY  86400ll
static int good, bad;
#define CHECK(ok, ...) do { if (ok) good++; else { bad++; printf("BAD %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static web_cache_t *C;
static void fresh(void) { web_cache_free(C); C = web_cache_new(1 << 20); }

/* ---- the rules ---- */
static void rule(int line, int status, const char *h, bool store, bool ask, i64 left)
{
    web_rules_t r;
    web_cache_rules(status, h, NOW, NOW, &r);
    i64 l = r.life - (NOW - r.born);
    CHECK(r.store == store && r.ask == ask && (!store || CZ_MAX(l, 0) == left), "(line %d) store %d ask %d left %lld, not %d %d %lld", line, r.store, r.ask,
          (long long)l, store, ask, (long long)left);
}
#define RULE(...) rule(__LINE__, __VA_ARGS__)
static void rules(void)
{
    RULE(200, "", true, false, 0);
    RULE(200, "Cache-Control: max-age=60\r\n", true, false, 60);
    RULE(200, "cache-control:MAX-AGE=60\r\n", true, false, 60);
    RULE(200, "Cache-Control: public, max-age=\"60\" , x=\"a, no-store\"\r\n", true, false, 60);
    RULE(200, "Cache-Control: s-maxage=600\r\n", true, false, 0);         /* we are not shared */
    RULE(200, "Cache-Control: private, max-age=60, s-maxage=0\r\n", true, false, 60);
    RULE(200, "Cache-Control: max-age=60\r\nCache-Control: no-store\r\n", false, false, 60);
    RULE(200, "Cache-Control: no-storefront, max-age=60\r\n", true, false, 60);
    RULE(200, "Cache-Control: no-cache, max-age=60\r\n", true, true, 60);
    RULE(200, "Cache-Control: no-cache=\"Set-Cookie\", max-age=60\r\n", true, true, 60);
    RULE(200, "Cache-Control: max-age=60, max-age=10\r\n", true, false, 10);
    RULE(200, "Cache-Control: max-age=-1\r\n", true, false, 0);
    RULE(200, "Cache-Control: max-age=1e9\r\n", true, false, 0);
    RULE(200, "Cache-Control: max-age\r\n", true, false, 0);
    RULE(200, "Cache-Control: max-age=\r\n", true, false, 0);
    RULE(200, "Cache-Control: max-age=99999999999999999999999999\r\n", true, false, 365 * DAY);
    RULE(200, "Cache-Control: max-age=60\r\nAge: 50\r\n", true, false, 10);
    RULE(200, "Cache-Control: max-age=60\r\nAge: 5000\r\n", true, false, 0);
    RULE(200, "Cache-Control: max-age=60\r\nAge: -5\r\n", true, false, 60);
    RULE(200, "Cache-Control: max-age=60\r\nDate: Fri, 15 Jan 2027 07:59:30 GMT\r\n", true, false, 30);
    RULE(200, "Cache-Control: max-age=60\r\nDate: Fri, 15 Jan 2027 09:00:00 GMT\r\n", true, false, 60);     /* its clock is ahead */
    RULE(200, "Pragma: no-cache\r\n", true, true, 0);
    RULE(200, "Pragma: no-cache\r\nCache-Control: max-age=60\r\n", true, false, 60);
    RULE(200, DATE "Expires: Fri, 15 Jan 2027 08:01:00 GMT\r\n", true, false, 60);
    RULE(200, "Expires: Fri, 15 Jan 2027 08:01:00 GMT\r\n", true, false, 60);
    RULE(200, DATE "Expires: 0\r\nLast-Modified: Fri, 15 Jan 2016 08:00:00 GMT\r\n", true, false, 0);
    RULE(200, DATE "Expires: Fri, 15 Jan 2027 09:00:00 GMT\r\nCache-Control: max-age=5\r\n", true, false, 5);
    RULE(200, DATE "Last-Modified: Fri, 15 Jan 2027 07:50:00 GMT\r\n", true, false, 60);
    RULE(200, DATE "Last-Modified: Fri, 15 Jan 2016 07:50:00 GMT\r\n", true, false, 300);
    RULE(200, DATE "Last-Modified: Fri, 15 Jan 2028 07:50:00 GMT\r\n", true, false, 0);
    RULE(200, DATE "Last-Modified: yesterday\r\n", true, false, 0);
    RULE(200, "Vary: *\r\nCache-Control: max-age=60\r\n", false, false, 60);
    RULE(200, "Vary: accept, *\r\nCache-Control: max-age=60\r\n", false, false, 60);
    RULE(301, "", true, false, 0);
    RULE(302, "", false, false, 0);
    RULE(302, "Cache-Control: max-age=60\r\n", true, false, 60);
    RULE(303, "Cache-Control: max-age=60\r\n", false, false, 60);
    RULE(404, "Cache-Control: max-age=60\r\n", true, false, 60);
    RULE(206, "Cache-Control: max-age=60\r\n", false, false, 60);
    RULE(500, "Cache-Control: max-age=60\r\n", false, false, 60);
    RULE(304, "Cache-Control: max-age=60\r\n", false, false, 60);
    RULE(200, " Cache-Control: max-age=60\r\n:\r\nCache-Control\r\n: no-store\r\n", true, false, 0);
    RULE(200, "Cache-Control: ,,, ,\"\r\n", true, false, 0);
    RULE(200, "Cache-Control: \"\\", true, false, 0);
    web_rules_t r;                       /* a slow answer has aged on the way; a clock that was never set */
    web_cache_rules(200, "Cache-Control: max-age=60\r\n", NOW - 20, NOW, &r);
    CHECK(r.born == NOW - 20, "born %lld", (long long)r.born);
    web_cache_rules(200, "Cache-Control: max-age=60\r\n", NOW + 20, NOW, &r);
    CHECK(r.born == NOW, "born %lld", (long long)r.born);
    web_cache_rules(200, "Cache-Control: max-age=60\r\nDate: Fri, 15 Jan 1971 08:00:00 GMT\r\n", 1000, 1000, &r);
    CHECK(r.born == 1000 && r.life == 60, "born %lld", (long long)r.born);
}

/* ---- the list ---- */
static bool put(const char *key, const char *request, const char *headers, const char *body)
{
    return web_cache_store(C, key, request, 200, headers, body, strlen(body), NOW, NOW);
}
static char text[200];
/* "fresh BODY", "ask BODY" or "" */
static const char *get_at(const char *key, const char *request, int mode, i64 now)
{
    int found;
    web_kept_t *k = web_cache_find(C, key, request, mode, now, &found);
    CHECK(!k == (found == WEB_KEPT_NONE), "found %d", found);
    snprintf(text, sizeof text, "%s%.*s", !k ? "" : found == WEB_KEPT_FRESH ? "fresh " : "ask ", k && k->body ? (int)k->len : 0, k && k->body ? (char *)k->body : "");
    web_kept_put(k);
    return text;
}
static const char *get(const char *key, const char *request) { return get_at(key, request, WEB_CACHE_DEFAULT, NOW + 10); }
#define IS(got, want) do { const char *g_ = got; CHECK(!strcmp(g_, want), "\"%.80s\", not \"%.80s\"", g_, want); } while (0)
#define K "http://a.test\n10\nhttp://a.test/x"
#define HOUR "Cache-Control: max-age=3600\r\n"

static void list(void)
{
    fresh();
    IS(get(K, ""), "");
    CHECK(put(K, "", HOUR "ETag: \"1\"\r\nSet-Cookie: s=1\r\n", "one"), "store");
    IS(get(K, ""), "fresh one");
    IS(get("http://b.test\n10\nhttp://a.test/x", ""), "");
    IS(get_at(K, "", WEB_CACHE_DEFAULT, NOW + 3600), "ask one");
    IS(get_at(K, "", WEB_CACHE_DEFAULT, NOW - 1), "ask one");            /* the clock went back */
    IS(get_at(K, "", WEB_CACHE_NO_CACHE, NOW), "ask one");
    IS(get_at(K, "", WEB_CACHE_RELOAD, NOW), "");
    IS(get_at(K, "", WEB_CACHE_NO_STORE, NOW), "");
    IS(get_at(K, "", WEB_CACHE_FORCE, NOW + DAY), "fresh one");
    IS(get_at(K, "", WEB_CACHE_ONLY, NOW + DAY), "fresh one");
    int found;
    web_kept_t *k = web_cache_find(C, K, "", WEB_CACHE_NO_CACHE, NOW, &found);
    CHECK(k && !strcasestr(k->head, "set-cookie") && strstr(k->head, "ETag"), "headers kept: %s", k ? k->head : "");
    char q[200];
    CHECK(k && web_cache_question(k, q, sizeof q) && !strcmp(q, "If-None-Match: \"1\"\r\n"), "question %s", q);
    CHECK(k && web_cache_question(k, q, 10) == 0, "question without room");
    if (k) {
        web_cache_renew(C, k, "Cache-Control: max-age=60\r\nX-New: 1\r\nContent-Length: 0\r\nSet-Cookie: t=1\r\n", NOW + 5000, NOW + 5000);
        CHECK(!strstr(k->head, "3600") && strstr(k->head, "X-New") && strstr(k->head, "ETag") && !strstr(k->head, "Length") && !strstr(k->head, "Cookie"), "renewed: %s", k->head);
        IS(get_at(K, "", WEB_CACHE_DEFAULT, NOW + 5059), "fresh one");
        IS(get_at(K, "", WEB_CACHE_DEFAULT, NOW + 5060), "ask one");
        /* it is replaced while somebody holds it */
        CHECK(put(K, "", HOUR, "two"), "store");
        CHECK(k->len == 3 && !memcmp(k->body, "one", 3), "what is held stays");
        web_cache_renew(C, k, HOUR, NOW, NOW);
        IS(get(K, ""), "fresh two");
        web_cache_body(C, k, NULL);
        IS(get(K, ""), "fresh two");
        web_kept_put(k);
    }
    IS(get_at(K, "", WEB_CACHE_DEFAULT, NOW + 3600), "");                /* nothing to ask with */
    CHECK(!put(K, "", "Cache-Control: no-store\r\n", "three"), "no-store is kept");
    IS(get(K, ""), "");                                                  /* and the old one is not true any more */
    put(K, "", HOUR, "x");
    web_cache_changed(C, "http://a.test/x");
    IS(get(K, ""), "");
    /* what a page asks itself about is not ours */
    put(K, "", HOUR, "x");
    IS(get(K, "Authorization: Bearer 1\r\n"), "");
    IS(get(K, "if-none-match: \"1\"\r\n"), "");
    IS(get(K, "Range: bytes=0-1\r\n"), "");
    CHECK(!put(K, "Authorization: Bearer 1\r\n", HOUR, "secret"), "with a secret");
    IS(get(K, ""), "fresh x");
    /* 304 that says no-store */
    k = web_cache_find(C, K, "", WEB_CACHE_FORCE, NOW, &found);
    web_cache_renew(C, k, "Cache-Control: no-store\r\n", NOW, NOW);
    CHECK(k->len == 1, "still there for the one who asked");
    web_kept_put(k);
    IS(get(K, ""), "");

    fresh();
    put(K, "Accept: a\r\nCookie: s=1\r\n", HOUR "Vary: Accept, cookie\r\n", "one");
    put(K, "Accept: b\r\n", HOUR "Vary: accept\r\nVary: Cookie\r\n", "two");
    IS(get(K, "Cookie: s=1\r\nACCEPT:  a \r\n"), "fresh one");
    IS(get(K, "Accept: a\r\n"), "");
    IS(get(K, "Accept: ab\r\nCookie: s=1\r\n"), "");
    IS(get(K, "Accept: a\r\nAccept: a\r\nCookie: s=1\r\n"), "");
    IS(get(K, "Accept: a\r\nCookie: s=1,\r\n"), "");
    IS(get(K, "Accept: b\r\n"), "fresh two");
    IS(get(K, ""), "");
    CHECK(!put(K, "", HOUR "Vary: *\r\n", "x"), "Vary: *");

    /* limits: the one used last stays */
    web_cache_free(C);
    C = web_cache_new(100000);
    static char big[30000];
    memset(big, 'a', sizeof big);
    CHECK(!web_cache_store(C, K, "", 200, HOUR, big, sizeof big, NOW, NOW), "more than a quarter");
    char key[100];
    for (int i = 0; i < 50; i++) {
        snprintf(key, sizeof key, "http://a.test\n10\nhttp://a.test/%d", i);
        web_cache_store(C, key, "", 200, HOUR, big, 9000, NOW, NOW);
        CHECK(web_cache_bytes(C) <= 100000, "%zu bytes", web_cache_bytes(C));
        get("http://a.test\n10\nhttp://a.test/0", "");
        CHECK(*text, "the first one is gone after %d", i);
    }
    IS(get("http://a.test\n10\nhttp://a.test/1", ""), "");
    char *long_ = malloc(20000);
    memset(long_, 'x', 19999);
    long_[19999] = 0;
    CHECK(!web_cache_key("s", "h", long_), "a long key");
    CHECK(!web_cache_key("s\n", "h", "u") && !web_cache_key("s", "h", "u\rx"), "a line end in a key");
    memcpy(long_, "X-A: ", 5);
    memcpy(long_ + 19997, "\r\n", 2);
    CHECK(!web_cache_store(C, K, "", 200, long_, "x", 1, NOW, NOW), "long headers");
    free(long_);
    /* a site, and what is below it */
    fresh();
    put("https://example.com\n10\nhttps://cdn.test/a", "", HOUR, "a");
    put("https://b.test\n10\nhttps://www.example.com/a", "", HOUR, "b");
    put("https://b.test\n10\nhttps://notexample.com/a", "", HOUR, "c");
    CHECK(web_cache_forget(C, "example.com") == 2, "forget one");
    CHECK(web_cache_forget(C, NULL) == 1, "forget all");
    CHECK(web_cache_bytes(C) == 0, "%zu bytes left", web_cache_bytes(C));
}

/* ---- files ---- */
static u8 *file_of(size_t *n, u32 no)
{
    u8 *f = web_cache_pack(C, 1 << 20, NOW, n);
    if (f)
        web_cache_packed(C, no);
    return f;
}
static int take(const u8 *f, size_t n, u32 no, i64 now)
{
    size_t index = web_cache_index(f, CZ_MIN(n, (size_t)WEB_CACHE_HEAD), n);
    if (!index)
        return -1;
    u8 *part = malloc(index);            /* only that much is read, and ASan sees more */
    memcpy(part, f, index);
    int r = web_cache_unpack(C, no, part, index, n, now);
    free(part);
    return r;
}
static void files(void)
{
    static char page[5000];
    memset(page, 'p', sizeof page);
#define KEEP(key, h, len) web_cache_store(C, key, "", 200, h, page, len, NOW, NOW)
#define WEEK "Cache-Control: max-age=604800\r\n"
    const char *a = "http://a.test\n10\nhttp://a.test/a", *b = "http://b.test\n10\nhttp://b.test/b";
    size_t n, n2;
    fresh();
    KEEP("s\n10\nhttp://a.test/small", WEEK, 100);
    KEEP("s\n10\nhttp://a.test/short", "Cache-Control: max-age=60\r\n", 5000);
    KEEP("s\n10\nhttp://a.test/ask", WEEK "Cache-Control: no-cache\r\n", 5000);
    web_cache_store(C, "s\n10\nhttp://a.test/cookie", "Cookie: secret=1\r\n", 200, WEEK "Vary: Accept, Cookie\r\n", page, 5000, NOW, NOW);
    CHECK(!file_of(&n, 1), "not worth a file");
    KEEP(a, WEEK, 5000);
    KEEP(b, WEEK, 3000);
    u8 *one = file_of(&n, 1);
    CHECK(one && n > 8000 && n < 9000, "%zu bytes", n);
    CHECK(!memmem(one, n, "secret", 6), "a cookie on the card");
    CHECK(!file_of(&n2, 2), "nothing new");
    CHECK(web_cache_names(one, web_cache_index(one, WEB_CACHE_HEAD, n), "b.test") && !web_cache_names(one, web_cache_index(one, WEB_CACHE_HEAD, n), "c.test"), "names");
    /* b has another answer later */
    KEEP(b, WEEK, 4000);
    u8 *two = file_of(&n2, 2);
    CHECK(two && n2 < 4500, "%zu bytes", n2);
    /* and is forbidden to be kept after that */
    KEEP(b, "Cache-Control: no-store\r\n", 10);
    size_t n3;
    u8 *three = file_of(&n3, 3);
    CHECK(three && n3 < 200, "%zu bytes", n3);

    fresh();
    CHECK(take(two, n2, 2, NOW) == 1 && take(one, n, 1, NOW) == 1, "two files");
    int found;
    web_kept_t *k = web_cache_find(C, b, "", WEB_CACHE_DEFAULT, NOW, &found);
    CHECK(k && found == WEB_KEPT_FRESH && !k->body && k->file == 2 && k->len == 4000 && k->sum == web_cache_sum(page, 4000) && !memcmp(two + k->at, page, 4000), "from the newer file");
    u8 *body = malloc(4000);
    memcpy(body, two + k->at, 4000);
    web_cache_body(C, k, body);
    web_kept_put(k);
    web_cache_file_gone(C, 2);
    web_cache_file_gone(C, 1);
    CHECK(strlen(get(b, "")) > 100, "what was read stays");
    IS(get(a, ""), "");
    fresh();
    CHECK(take(three, n3, 3, NOW) == 0 && take(two, n2, 2, NOW) == 0 && take(one, n, 1, NOW) == 1, "one that is gone stays away");
    /* damage found later: loaded again, and the card's never again */
    k = web_cache_find(C, a, "", WEB_CACHE_DEFAULT, NOW, &found);
    web_cache_body(C, k, NULL);
    web_kept_put(k);
    IS(get(a, ""), "");
    /* a clock that went back */
    fresh();
    take(one, n, 1, NOW - DAY);
    CHECK(!web_cache_find(C, a, "", WEB_CACHE_DEFAULT, NOW, &found), "good though the clock went back");
    /* bodies of the card make room for new ones */
    web_cache_free(C);
    C = web_cache_new(40000);
    CHECK(take(one, n, 1, NOW) == 2 && web_cache_bytes(C) < 2000, "%zu bytes for the index", web_cache_bytes(C));

    /* any byte changed, any length: refused, or exactly what was written */
    size_t index = web_cache_index(one, WEB_CACHE_HEAD, n);
    for (size_t i = 0; i < index; i++) {
        fresh();
        one[i] ^= 1 << (i % 8);
        CHECK(take(one, n, 1, NOW) == -1, "byte %zu", i);
        one[i] ^= 1 << (i % 8);
    }
    for (size_t l = 0; l < n; l += l < index + 8 ? 1 : 97) {
        fresh();
        CHECK(take(one, l, 1, NOW) == -1, "%zu bytes", l);
    }
    /* a file that lies, but with a right sum */
    unsigned x = 7;
    for (int i = 0; i < 100000; i++) {
        fresh();
        u8 *f = malloc(n);
        memcpy(f, one, n);
        for (int k2 = 0; k2 < 3; k2++) {
            x = x * 1103515245u + 12345u;
            f[WEB_CACHE_HEAD + (x >> 8) % (index - WEB_CACHE_HEAD)] = (u8)(x >> 24 & 1 ? 0xff : x >> 25);
        }
        u32 sum = web_cache_sum(f + WEB_CACHE_HEAD, index - WEB_CACHE_HEAD);
        memcpy(f + 16, &sum, 4);
        take(f, n, 1, NOW);
        k = web_cache_find(C, a, "", WEB_CACHE_FORCE, NOW, &found);
        if (k && (k->at < index || (u64)k->at + k->len > n))
            CHECK(false, "a place outside of the file");
        web_kept_put(k);
        web_cache_names(f, index, "a.test");
        free(f);
    }
    /* so many that are out of date that the files go */
    fresh();
    for (int i = 0; i < 1100; i++) {
        char key[80];
        snprintf(key, sizeof key, "http://a.test\n10\nhttp://a.test/%d", i);
        KEEP(key, WEEK, 1100);
        free(file_of(&n2, 1));
        KEEP(key, "Cache-Control: no-store\r\n", 1);
    }
    CHECK(web_cache_wipe(C), "time to wipe");
    free(one);
    free(two);
    free(three);
}

int main(void)
{
    rules();
    list();
    files();
    web_cache_free(C);
    printf("cache_test: %d good, %d bad\n", good, bad);
    return bad != 0;
}
