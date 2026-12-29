/* lib/web/cookies.c: what a server, a page or a damaged file can send.  ASan and UBSan watch.  Run by
 * tools/web_engine.py test (tests/host/web/run.sh). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../lib/web/cookies.h"

#define NOW 1800000000ll                 /* 2027-01-15 */
#define DAY 86400ll
static int good, bad;
static web_jar_t *J;
static char out[70000];

#define CHECK(ok, ...) do { if (ok) good++; else { bad++; printf("BAD %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static bool set_as(const char *url, const char *line, int flags) { return web_jar_set(J, url, line, strlen(line), flags, NOW); }
static bool set(const char *url, const char *line) { return set_as(url, line, WEB_COOKIE_SAME_SITE); }
static const char *get_as(const char *url, int flags, i64 now)
{
    size_t n = web_jar_get(J, url, flags, now, out, sizeof out);
    CHECK(n == strlen(out), "length %zu", n);
    return out;
}
static const char *get(const char *url) { return get_as(url, WEB_COOKIE_SAME_SITE, NOW); }
static void fresh(void) { web_jar_free(J); J = web_jar_new(); }
#define IS(got, want) do { const char *g_ = got; CHECK(!strcmp(g_, want), "\"%.80s\", not \"%.80s\"", g_, want); } while (0)
/* after one cookie from `url`, what is sent to `to` */
#define ONE(url, line, to, want) do { fresh(); set(url, line); IS(get(to), want); } while (0)

static void syntax(void)
{
    const char *u = "http://example.com/a/b";
    ONE(u, "a=1", u, "a=1");
    ONE(u, "  a  =  1 2  ; path=/", u, "a=1 2");
    ONE(u, "a=\"q\"", u, "a=\"q\"");
    ONE(u, "a=b=c", u, "a=b=c");
    ONE(u, "a=", u, "a=");
    ONE(u, "novalue", u, "novalue");
    ONE(u, "", u, "");
    ONE(u, "=", u, "");
    ONE(u, ";a=1", u, "");
    ONE(u, "=a=b", u, "");
    ONE(u, "=__Host-a=b", u, "");
    ONE(u, "__secure-x", u, "");
    ONE(u, "a=1\r\nX-Injected: 1", u, "");
    ONE(u, "a=1\nb", u, "");
    ONE(u, "a\001=1", u, "");
    ONE(u, "a=1; Path=/\r\nX: 1", u, "");
    ONE(u, "a=1\tb", u, "a=1\tb");
    ONE(u, "a=\xe3\x81\x82", u, "a=\xe3\x81\x82");
    fresh();
    CHECK(!web_jar_set(J, u, "a=1\0b", 5, 0, NOW), "a zero byte");
    /* sizes */
    char *big = malloc(9000);
    memset(big, 'x', 9000);
    big[1] = '=';
    CHECK(web_jar_set(J, u, big, 4097, 0, NOW), "4096 bytes are allowed");
    CHECK(!web_jar_set(J, u, big, 4098, 0, NOW), "one more is not");
    /* an attribute that is too long does not count */
    memcpy(big, "a=1; path=/", 11);
    CHECK(web_jar_set(J, u, big, 3000, 0, NOW), "a long path");
    CHECK(strstr(get("http://example.com/a/x"), "a=1") && !strstr(get("http://example.com/q"), "a=1"), "is left out");
    free(big);
    CHECK(!set("file:///sd/x", "a=1") && !set("web:start", "a=1") && !set("http://", "a=1") && !set("http://u@h/", "a=1"), "other addresses");
    /* the same name again keeps its place */
    fresh();
    set(u, "a=1"), set(u, "b=2"), set(u, "a=3");
    IS(get(u), "a=3; b=2");
    /* a small buffer holds whole cookies only */
    size_t n = web_jar_get(J, u, WEB_COOKIE_SAME_SITE, NOW, out, 7);
    CHECK(n == 3 && !strcmp(out, "a=3"), "cut: %s", out);
    CHECK(web_jar_get(J, u, 0, NOW, out, 0) == 0, "no buffer");
}

static void domains(void)
{
    const char *u = "http://www.example.com/";
    ONE(u, "a=1", "http://www.example.com:81/x", "a=1");
    ONE(u, "a=1", "http://example.com/", "");
    ONE(u, "a=1", "http://x.www.example.com/", "");
    ONE(u, "a=1; Domain=example.com", "http://example.com/", "a=1");
    ONE(u, "a=1; Domain=.EXAMPLE.com", "http://b.c.example.com/", "a=1");
    ONE(u, "a=1; Domain=example.com", "http://evilexample.com/", "");
    ONE(u, "a=1; Domain=example.com", "http://example.com.evil.org/", "");
    ONE(u, "a=1; Domain=example.com", "http://example.org/", "");
    ONE(u, "a=1; Domain=", "http://example.com/", "");
    ONE(u, "a=1; Domain=www.example.com", "http://x.www.example.com/", "a=1");
    ONE("http://example.com/", "a=1; Domain=example.com", "http://www.example.com/", "a=1");
    static const char *const refused[][2] = {
        { "http://www.example.com/", "x.www.example.com" }, { "http://www.example.com/", "other.example.com" }, { "http://www.example.com/", "com" },
        { "http://www.example.com/", ".com" }, { "http://www.example.com/", "ample.com" }, { "http://www.example.com/", "example.com." },
        { "http://www.example.com/", "..example.com" }, { "http://evilexample.com/", "example.com" },
        { "http://a.b.co.jp/", "co.jp" }, { "http://a.b.co.jp/", "jp" }, { "http://a.b.com.au/", "com.au" }, { "http://a.b.ne.jp/", "ne.jp" },
        { "http://a.b.co.uk/", "co.uk" }, { "http://a.b.tokyo.jp/", "tokyo.jp" }, { "http://a.b.tokyo.jp/", "b.tokyo.jp" }, { "http://a.k12.ca.us/", "ca.us" },
        { "http://a.k12.ca.us/", "k12.ca.us" }, { "http://me.github.io/", "github.io" }, { "http://me.pages.dev/", "pages.dev" }, { "http://x.vercel.app/", "vercel.app" },
        { "http://x.netlify.app/", "netlify.app" }, { "http://b.s3.amazonaws.com/", "s3.amazonaws.com" }, { "http://b.s3.amazonaws.com/", "amazonaws.com" },
        { "http://10.0.2.2/", "0.2.2" }, { "http://10.0.2.2/", "2.2" }, { "http://110.0.2.2/", "10.0.2.2" }, { "http://a.localhost/", "localhost" },
        { "http://[::1]/", "1]" }, { "http://a.example.com./", "example.com" }, { "http://a.example.com./", "example.com." }, { "http://www.t.co/", "t.co" } };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(refused); i++) {
        char line[100];
        fresh();
        snprintf(line, sizeof line, "a=1; Domain=%s", refused[i][1]);
        CHECK(!set(refused[i][0], line), "%s sets %s", refused[i][0], line);
        IS(get(refused[i][0]), "");
    }
    /* a name that is all there is: for itself only */
    static const char *const own[][2] = { { "http://10.0.2.2/", "10.0.2.2" }, { "http://localhost/", "localhost" }, { "http://[::1]/", "[::1]" }, { "http://co.jp/", "co.jp" },
                                          { "http://github.io/", "github.io" }, { "http://t.co/", "t.co" } };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(own); i++) {
        char line[100], below[100];
        fresh();
        snprintf(line, sizeof line, "a=1; Domain=%s", own[i][1]);
        snprintf(below, sizeof below, "http://x.%s/", own[i][1]);
        CHECK(set(own[i][0], line), "%s sets %s", own[i][0], line);
        IS(get(own[i][0]), "a=1");
        IS(get(below), "");
    }
    ONE("http://me.github.io/", "a=1; Domain=me.github.io", "http://x.me.github.io/", "a=1");
    ONE("http://a.b.co.jp/", "a=1; Domain=b.co.jp", "http://b.co.jp/", "a=1");
    ONE("http://EXAMPLE.com/", "a=1", "http://example.com/", "a=1");
    fresh();
    CHECK(!set("http://a.example.com/", "a=1; Domain=ex\xc3\xa4mple.com"), "a domain beyond ASCII");
}

static void owners(void)
{
    static const char *const t[][2] = {
        { "www.example.com", "example.com" }, { "example.com", "example.com" }, { "a.b.example.co.jp", "example.co.jp" }, { "example.co.jp", "example.co.jp" },
        { "co.jp", "co.jp" }, { "com", "com" }, { "", "" }, { "a.b.example.de", "example.de" }, { "x.y.github.io", "y.github.io" }, { "a.b.c.s3.amazonaws.com", "a.b.c.s3.amazonaws.com" },
        { "1.2.3.4", "1.2.3.4" }, { "[::1]", "[::1]" }, { "a..example.com", "a..example.com" }, { ".example.com", ".example.com" }, { "a.b.c.d.e.f.g.h.i.example.com", "example.com" },
        { "shop.a.chiyoda.tokyo.jp", "a.chiyoda.tokyo.jp" }, { "a.b.test", "b.test" }, { "printer.local", "printer.local" } };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(t); i++)
        IS(web_owned(t[i][0]), t[i][1]);
    CHECK(web_same_owner("https://a.example.com/x", "https://b.example.com:8443/"), "one owner");
    CHECK(!web_same_owner("http://a.example.com/", "https://a.example.com/"), "another scheme");
    CHECK(!web_same_owner("https://example.com/", "https://evilexample.com/"), "a longer name");
    CHECK(!web_same_owner("https://a.github.io/", "https://b.github.io/"), "two people at one host");
    CHECK(!web_same_owner("http://10.0.2.2/", "http://10.0.2.3/") && web_same_owner("http://10.0.2.2:80/", "http://10.0.2.2:81/"), "numbers");
    CHECK(!web_same_owner("file:///sd/a", "file:///sd/a") && !web_same_owner("web:start", "web:start"), "no sites");
}

static void paths(void)
{
    const char *u = "http://h.test/shop/cart/x?q=/z/y";
    ONE(u, "a=1", "http://h.test/shop/cart", "a=1");
    ONE(u, "a=1", "http://h.test/shop/cart/y/z?k", "a=1");
    ONE(u, "a=1", "http://h.test/shop/", "");
    ONE(u, "a=1", "http://h.test/shop/carts", "");
    ONE(u, "a=1; Path=/shop", "http://h.test/shop?x", "a=1");
    ONE(u, "a=1; Path=/shop", "http://h.test/shopping", "");
    ONE(u, "a=1; Path=/shop/", "http://h.test/shop", "");
    ONE(u, "a=1; Path=/shop/", "http://h.test/shop/x", "a=1");
    ONE(u, "a=1; Path=shop", "http://h.test/shop/cart/", "a=1");
    ONE(u, "a=1; Path=/x; Path=/", "http://h.test/", "a=1");
    ONE(u, "a=1; Path=/x", "http://h.test/?/x", "");
    ONE("http://h.test", "a=1", "http://h.test", "a=1");
    ONE("http://h.test?x", "a=1", "http://h.test/x/y", "a=1");
    fresh();
    set(u, "a=root; Path=/"), set(u, "a=shop; Path=/shop"), set(u, "b=root; Path=/");
    IS(get(u), "a=shop; a=root; b=root");
}

static void rights(void)
{
    const char *s = "https://h.test/", *p = "http://h.test/";
    ONE(s, "a=1; Secure", s, "a=1");
    ONE(s, "a=1; Secure", p, "");
    ONE(p, "a=1; Secure", s, "");
    ONE(s, "a=1", p, "a=1");
    fresh();
    set(s, "a=1; Secure");
    CHECK(!set(p, "a=2") && !set(p, "a=2; Path=/x"), "http covers a secure cookie");
    CHECK(set(p, "a=2; Path=/") == false, "http replaces a secure cookie");
    IS(get(s), "a=1");
    /* HttpOnly */
    fresh();
    set(p, "a=1; HttpOnly"), set(p, "b=2");
    IS(get_as(p, WEB_COOKIE_SCRIPT | WEB_COOKIE_SAME_SITE, NOW), "b=2");
    IS(get(p), "a=1; b=2");
    CHECK(!set_as(p, "a=x", WEB_COOKIE_SCRIPT), "a script replaces it");
    CHECK(!set_as(p, "a=x; Max-Age=0", WEB_COOKIE_SCRIPT), "a script deletes it");
    CHECK(!set_as(p, "c=x; HttpOnly", WEB_COOKIE_SCRIPT), "a script makes one");
    IS(get(p), "a=1; b=2");
    /* SameSite: from elsewhere only a navigation asks */
    fresh();
    set(s, "none=1; SameSite=None; Secure"), set(s, "lax=1; SameSite=Lax"), set(s, "strict=1; SameSite=Strict"), set(s, "dflt=1"), set(s, "odd=1; SameSite=Odd");
    IS(get(s), "none=1; lax=1; strict=1; dflt=1; odd=1");
    IS(get_as(s, 0, NOW), "none=1; lax=1; dflt=1; odd=1");
    IS(get_as(s, WEB_COOKIE_POST, NOW), "none=1");
    /* the same by who caused it: links and forms, also those that scripts send */
    static const struct { const char *from, *method, *want; } who[] = {
#define ALL "none=1; lax=1; strict=1; dflt=1; odd=1"
#define LAX "none=1; lax=1; dflt=1; odd=1"
        { NULL, "GET", ALL }, { NULL, "POST", ALL }, { "https://h.test/a", "GET", ALL }, { "https://h.test/a", "POST", ALL }, { "https://www.h.test/", "POST", ALL }, { "https://h.test:8443/", "POST", ALL },
        { "https://evil.test/", "GET", LAX }, { "https://evil.test/", "HEAD", LAX }, { "https://evil.test/", "POST", "none=1" },
        { "https://evil.test/", "PUT", "none=1" }, { "https://evil.test/", "get", "none=1" }, { "https://evilh.test/", "POST", "none=1" }, { "http://h.test/", "POST", "none=1" },
        { "file:///sd/web/a.html", "POST", "none=1" }, { "web:start", "POST", "none=1" }, { "", "POST", "none=1" },
    };
    for (size_t i = 0; i < sizeof who / sizeof *who; i++)
        IS(get_as(s, web_cookie_rights(s, who[i].from, who[i].method), NOW), who[i].want);
    CHECK(!set(s, "a=1; SameSite=None"), "None without Secure");
    /* prefixes */
    CHECK(!set(s, "__Secure-a=1") && set(s, "__Secure-a=1; Secure") && !set(p, "__Secure-a=1; Secure"), "__Secure-");
    CHECK(set(s, "__Host-a=1; Secure; Path=/") && !set(s, "__Host-b=1; Secure") && !set(s, "__Host-b=1; Path=/"), "__Host-");
    CHECK(!set(s, "__Host-b=1; Secure; Path=/; Domain=h.test") && !set(s, "__Host-b=1; Secure; Path=/x") && !set(s, "__hOsT-b=1; Path=/"), "__Host- with more");
}

static void times(void)
{
    static const struct { const char *s; i64 at; } t[] = {
        { "Wed, 09 Jun 2021 10:18:14 GMT", 1623233894 }, { "Wednesday, 09-Jun-21 10:18:14 GMT", 1623233894 }, { "Wed Jun  9 10:18:14 2021", 1623233894 },
        { "09 Jun 2021 10:18:14", 1623233894 }, { "10:18:14 2021 June 9", 1623233894 }, { "9 jUNe 21 10:18:14", 1623233894 }, { "Thu, 01 Jan 1970 00:00:00 GMT", 0 },
        { "Thu, 01-Jan-70 00:00:10 GMT", 10 }, { "Tue, 29 Feb 2000 1:2:3 GMT", 951786123 }, { "Fri, 31 Dec 9999 23:59:59 GMT", 253402300799 }, { "1 Jan 1601 00:00:00", 0 },
        { "Mon, 29 Feb 2021 00:00:00 GMT", -1 }, { "Wed, 31 Apr 2021 00:00:00 GMT", -1 }, { "09 Jun 2021", -1 }, { "09 Jun 10:18:14", -1 }, { "Jun 2021 10:18:14", -1 },
        { "09 Foo 2021 10:18:14", -1 }, { "09 Jun 2021 24:00:00", -1 }, { "09 Jun 2021 10:60:00", -1 }, { "09 Jun 2021 10:18", -1 }, { "09 Jun 1600 10:18:14", -1 },
        { "", -1 }, { "0", -1 }, { "-1", -1 }, { "09 Jun 20211 10:18:14", -1 }, { ",,,;;", -1 } };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(t); i++) {
        i64 got = web_cookie_date(t[i].s, strlen(t[i].s));
        CHECK(got == t[i].at, "%s: %lld, not %lld", t[i].s, (long long)got, (long long)t[i].at);
    }
    const char *u = "http://h.test/";
    fresh();
    set(u, "a=1; Max-Age=10");
    IS(get_as(u, 2, NOW + 9), "a=1");
    IS(get_as(u, 2, NOW + 10), "");
    ONE(u, "a=1; Max-Age=0", u, "");
    ONE(u, "a=1; Max-Age=-5", u, "");
    ONE(u, "a=1; Max-Age=x1", u, "a=1");
    ONE(u, "a=1; Max-Age=; Expires=", u, "a=1");
    ONE(u, "a=1; Expires=Thu, 01 Jan 1970 00:00:00 GMT", u, "");
    ONE(u, "a=1; Expires=Thu, 01 Jan 1970 00:00:00 GMT; Max-Age=60", u, "a=1");
    fresh();
    set(u, "a=1"), set(u, "b=2"), set(u, "a=; Expires=Thu, 01 Jan 1970 00:00:00 GMT");
    IS(get(u), "b=2");
    /* 400 days at most */
    fresh();
    set(u, "a=1; Max-Age=99999999999999999999999999"), set(u, "b=1; Expires=Fri, 31 Dec 9999 23:59:59 GMT");
    IS(get_as(u, 2, NOW + 399 * DAY), "a=1; b=1");
    IS(get_as(u, 2, NOW + 400 * DAY), "");
}

static void limits(void)
{
    char url[80], line[4200];
    fresh();
    for (int i = 0; i < 60; i++) {
        snprintf(line, sizeof line, "c%d=1", i);
        set(i % 2 ? "http://a.many.test/" : "http://b.many.test/", line);
        if (i == 40)
            set("http://other.test/", "keep=1");
        get("http://a.many.test/");
    }
    int count = 0, sites = 0;
    char site[64];
    while (web_jar_site(J, sites, site, sizeof site, &count)) {
        CHECK(count == (strcmp(site, "many.test") ? 1 : 50), "%s has %d", site, count);
        sites++;
    }
    CHECK(sites == 2, "%d sites", sites);
    IS(get("http://other.test/"), "keep=1");
    CHECK(strstr(get("http://a.many.test/"), "c59=1") != NULL, "the newest is gone");
    /* 500 in all: what was used last stays */
    fresh();
    set("http://used.test/", "u=1"), set("http://unused.test/", "v=1");
    for (int i = 0; i < 600; i++) {
        snprintf(url, sizeof url, "http://s%d.test/", i);
        set(url, "a=1");
        if (i % 50 == 0)
            get("http://used.test/");
    }
    count = 0;
    for (sites = 0; web_jar_site(J, sites, site, sizeof site, &count);)
        sites++;
    CHECK(sites == 500, "%d cookies", sites);
    IS(get("http://used.test/"), "u=1");
    IS(get("http://unused.test/"), "");
    /* the memory of all */
    fresh();
    memset(line, 'x', sizeof line);
    line[1] = '=';
    for (int i = 0; i < 300; i++) {
        snprintf(url, sizeof url, "http://s%d.test/", i);
        web_jar_set(J, url, line, 4000, 0, NOW);
    }
    for (sites = 0; web_jar_site(J, sites, site, sizeof site, &count);)
        sites++;
    CHECK(sites > 100 && sites * 4000 <= WEB_COOKIES_KB * 1024, "%d large ones", sites);
    CHECK(web_jar_forget(J, "s299.test") == 1 && web_jar_forget(J, "299.test") == 0 && web_jar_forget(J, NULL) == sites - 1, "forget");
    fresh();
    set("http://a.x.test/", "a=1"), set("http://x.test/", "b=1"), set("http://ax.test/", "c=1");
    CHECK(web_jar_forget(J, "x.test") == 2, "forget a site and what is below it");
    IS(get("http://ax.test/"), "c=1");
}

static void files(void)
{
    const char *u = "https://h.test/p/q";
    fresh();
    CHECK(!web_jar_changed(J), "changed from the start");
    set(u, "s=session");
    CHECK(!web_jar_changed(J), "one that is not kept counts");
    set(u, "a=1%09\t%25; Max-Age=100; HttpOnly; Secure"), set(u, "b=2; Max-Age=100; Domain=h.test; Path=/; SameSite=Strict"), set(u, "=x; Max-Age=50");
    CHECK(web_jar_changed(J), "not changed");
    size_t n;
    char *text = web_jar_save(J, NOW, &n);
    CHECK(text && n == strlen(text) && !strstr(text, "session") && !web_jar_changed(J), "%s", text);
    fresh();
    web_jar_load(J, text, n, NOW);
    IS(get(u), "a=1%09\t%25; x; b=2");
    IS(get_as(u, WEB_COOKIE_SAME_SITE | WEB_COOKIE_SCRIPT, NOW), "x; b=2");
    IS(get("https://x.h.test/"), "b=2");
    IS(get("http://h.test/p/"), "x; b=2");
    IS(get_as(u, 0, NOW), "a=1%09\t%25; x");
    IS(get_as(u, WEB_COOKIE_SAME_SITE, NOW + 50), "a=1%09\t%25; b=2");
    IS(get_as(u, WEB_COOKIE_SAME_SITE, NOW + 100), "");
    /* cut off anywhere, and with every byte changed: nothing to crash on, no line breaks in what comes out */
    for (size_t i = 0; i <= n; i++) {
        fresh();
        web_jar_load(J, text, i, NOW);
        get(u);
    }
    for (size_t i = 0; i < n * 8; i++) {
        char *t = malloc(n);
        memcpy(t, text, n);
        t[i / 8] ^= (char)(1 << (i & 7));
        fresh();
        web_jar_load(J, t, n, NOW);
        CHECK(!strpbrk(get(u), "\r\n"), "a line break");
        free(t);
    }
    free(text);
    /* too many, too long */
    size_t cap = 700 * 5000;
    text = malloc(cap);
    size_t l = (size_t)sprintf(text, "czcookies 1\n");
    for (int i = 0; i < 700; i++)
        l += (size_t)sprintf(text + l, "%lld\t12\th%d.test\t/\ta\t%0*d\n", (long long)NOW + 9, i, i % 2 ? 4090 : 5000 - 100, 1);
    fresh();
    web_jar_load(J, text, l, NOW);
    int sites = 0, count;
    char site[64];
    while (web_jar_site(J, sites, site, sizeof site, &count))
        sites++;
    CHECK(sites > 50 && sites <= 250, "%d from a file of large ones", sites);
    free(text);
}

static void addresses(void)
{
    static const char *const t[][2] = {
        { "HTTP://Example.COM:80/A/b?Q#f", "http://example.com/A/b?Q" }, { "https://h:443", "https://h" }, { "https://h:80/", "https://h:80/" }, { "http://h:8080/", "http://h:8080/" },
        { "http://h/a/../b", "http://h/b" }, { "http://h/a/./b/", "http://h/a/b/" }, { "http://h/../../x", "http://h/x" }, { "http://h/a/..", "http://h/" },
        { "http://h/a/b/.", "http://h/a/b/" }, { "http://h/a/b/..", "http://h/a/" }, { "http://h/a?b=/../c", "http://h/a?b=/../c" }, { "http://h/..a/...", "http://h/..a/..." },
        { "http://h//a//../b", "http://h//a/b" }, { "http://[::1]:80/", "http://[::1]/" }, { "file:///sd/../x#y", "file:///sd/../x" }, { "web:start", "web:start" }, { "", "" } };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(t); i++) {
        char u[100];
        snprintf(u, sizeof u, "%s", t[i][0]);
        web_url_tidy(u);
        IS(u, t[i][1]);
    }
    static const char *const r[][4] = {
        { "http://a/x?q#f", "http://a/y", "", "http://a/x?q" }, { "http://a/x?q#f", "http://b/y", "", "http://a/" }, { "https://a/x", "http://a/x", "", "" },
        { "http://a/x", "https://a/x", "", "http://a/" }, { "http://a", "http://a/", "", "http://a/" }, { "http://a:1/x", "http://a:2/", "", "http://a:1/" },
        { "file:///sd/x", "http://a/", "", "" }, { "web:start", "http://a/", "", "" }, { "http://a/x", "http://a/", "n", "" }, { "http://a/x", "http://a/", "o", "http://a/" },
        { "http://a/x", "http://b/", "s", "" }, { "http://a/x", "http://a/", "s", "http://a/x" } };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(r); i++) {
        char o[100];
        web_referrer(r[i][0], r[i][1], r[i][2][0], o, sizeof o);
        IS(o, r[i][3]);
    }
    char o[12];
    web_referrer("http://a/longer", "http://a/", 0, o, sizeof o);
    IS(o, "");
    web_referrer(NULL, "http://a/", 0, o, sizeof o);
    IS(o, "");
}

/* Pieces of cookies in any order, from many hosts: ASan looks, and what goes out has no line breaks. */
static void noise(void)
{
    static const char *const piece[] = { "a", "=", ";", " ", "\t", "Domain", "Path", "/", ".", "test", "h.test", "Expires", "Max-Age", "-", "1", "99999999999999999999", "Secure",
        "SameSite", "None", "__Host-", "__Secure-", "Jan", "10:10:10", "2030", "\r", "\n", "\x7f", "\xff", ",", "HttpOnly", "example.com", "%09", "%" };
    static const char *const host[] = { "http://h.test/", "https://a.h.test/x/y", "http://example.com", "https://a.example.com/a/../b", "http://1.2.3.4/", "http://[::1]/" };
    unsigned x = 1;
    fresh();
    for (int i = 0; i < 200000; i++) {
        char line[600] = "";
        for (int k = 0, n = (int)((x = x * 1103515245 + 12345) >> 16) % 14; k < n; k++)
            strcat(line, piece[((x = x * 1103515245 + 12345) >> 16) % CZ_ARRAY_SIZE(piece)]);
        const char *u = host[((x = x * 1103515245 + 12345) >> 16) % CZ_ARRAY_SIZE(host)];
        web_jar_set(J, u, line, strlen(line), (int)(x >> 20) & 7, NOW);
        if (i % 16 == 0 && strpbrk(get(u), "\r\n\x7f"))
            CHECK(false, "a line break goes out");
        if (i % 5000 == 0) {
            size_t n;
            char *text = web_jar_save(J, NOW, &n);
            web_jar_load(J, text, n, NOW);
            free(text);
        }
    }
    good++;
}

int main(void)
{
    syntax();
    domains();
    owners();
    paths();
    rights();
    times();
    limits();
    files();
    addresses();
    noise();
    web_jar_free(J);
    printf("cookies: %d good, %d bad\n", good, bad);
    return bad != 0;
}
