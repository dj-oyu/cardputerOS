/* lib/web/plain.c: Markdown without what only a browser needs, no text of a page makes it slow, and which addresses are private. */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "plain.h"

static int good, bad;
static void ok(int is, const char *what)
{
    if (is)
        good++;
    else
        bad++, printf("BAD %s\n", what);
}

static char *plain(const char *src, size_t n, bool links)
{
    char *s = malloc(n + !n);                /* exactly as long: ASan sees a step too far */
    memcpy(s, src, n);
    size_t l = web_plain(s, n, links);
    char *out = malloc(l + 1);
    memcpy(out, s, l);
    out[l] = 0;
    free(s);
    return out;
}

static void is(const char *src, const char *want, const char *want_links)
{
    for (int links = 0; links < 2; links++) {
        char *got = plain(src, strlen(src), links);
        if (strcmp(got, links ? want_links : want))
            printf("BAD %s: \"%s\"\n", src, got), bad++;
        else
            good++;
        free(got);
    }
}
#define SAME(s) is(s, s, s)

static void hard(const char *piece, const char *name)
{
    size_t l = strlen(piece), n = 4u << 20;
    char *s = malloc(n);
    for (size_t i = 0; i < n; i++)
        s[i] = piece[i % l];
    clock_t t = clock();
    free(plain(s, n, false));
    double ms = (double)(clock() - t) * 1000 / CLOCKS_PER_SEC;
    if (ms > 1500)
        printf("%s: %.0f ms\n", name, ms);
    ok(ms < 1500, name);
    free(s);
}

static int private(const char *a)
{
    cz_ipaddr_t ip = { .family = strchr(a, ':') ? 6 : 4 };
    if (inet_pton(ip.family == 6 ? AF_INET6 : AF_INET, a, ip.family == 6 ? (void *)ip.v6 : (void *)&ip.v4) != 1)
        abort();
    return web_is_private(&ip);
}

int main(void)
{
    SAME("");
    SAME("# Title\n\ntext *em* **strong** [not a link] a](b)\n");
    is("a [b](http://c/) d\n", "a b d\n", "a [b](http://c/) d\n");
    is("[b](http://c/x_(y) \"a ) title\") d", "b d", "[b](http://c/x_(y) \"a ) title\") d");
    is("a ![alt](p.png) b", "a  b", "a  b");
    is("[![alt](p.png)](http://c/) b", " b", " b");
    is("| [![](p.png)](l)<br>Pi 5 |\n", "| <br>Pi 5 |\n", "| <br>Pi 5 |\n");
    is("[![i](p.png) word](http://c/)", " word", "[ word](http://c/)");
    is("![x](data:image/png;base64,AA(A) z", " z", " z");
    is("\\[a](b) [c\\]d](e)", "\\[a](b) c\\]d", "\\[a](b) [c\\]d](e)");
    is("a [b\n\nc](d) [e](f)", "a [b\n\nc](d) e", "a [b\n\nc](d) [e](f)");
    SAME("```\n[a](b) ![c](d)\n\n\n- \n```\n");
    is("```\n[a](b)\n```\n[a](b)\n", "```\n[a](b)\n```\na\n", "```\n[a](b)\n```\n[a](b)\n");
    is("a\n\n- ![x](y)\n- b\n\n\n\nc\n\n", "a\n\n- b\n\nc\n", "a\n\n- b\n\nc\n");
    SAME("a\n\n---\n\nb");
    is("[a](b", "[a](b", "[a](b");
    SAME("[");
    SAME("![");
    SAME("\\");
    is("[[[[[[[[[[a](b)](c)](d)](e)](f)](g)](h)](i)](j)](k)", "[[a](j)](k)", "[[[[[[[[[[a](b)](c)](d)](e)](f)](g)](h)](i)](j)](k)");
    hard("[", "open brackets");
    hard("[a](b", "addresses without an end");
    hard("[a](data:b", "data without an end");
    hard("[a]((", "round brackets");
    hard("[a]((b) ", "an address that never ends");
    hard("[a](b)", "links");
    hard("![[a](b)", "pictures without an end");
    hard("```\n", "fences");
    srand(1);
    static const char bits[] = "[]()!\\`\"\n -*>a:data ";
    for (int i = 0; i < 200000; i++) {
        char s[48];
        size_t n = (size_t)(rand() % 48);
        for (size_t k = 0; k < n; k++)
            s[k] = bits[(size_t)rand() % (sizeof bits - 1)];
        char *got = plain(s, n, i & 1);
        if (strlen(got) > n + 1)
            ok(0, "longer than before");
        free(got);
    }
    ok(web_plain_cut("abc", 3, 3) == 3 && web_plain_cut("abc", 3, 2) == 2 && web_plain_cut("a\nbc", 4, 3) == 2, "cut");
    ok(web_plain_cut("\xe3\x81\x82\xe3\x81\x84", 6, 5) == 3 && web_plain_cut("\xe3\x81\x82", 3, 2) == 0, "cut inside a character");
    static const char *const inside[] = { "10.1.2.3", "127.0.0.1", "192.168.1.1", "172.16.0.1", "172.31.255.1", "169.254.1.1", "100.64.0.1", "0.0.0.0", "224.0.0.1",
        "255.255.255.255", "::1", "::", "fe80::1", "fd00::1", "ff02::1", "::ffff:192.168.0.1", "64:ff9b::a00:1", "2002:c0a8:1::1", "::127.0.0.1" };
    static const char *const outside[] = { "8.8.8.8", "172.32.0.1", "192.169.0.1", "100.128.0.1", "2001:4860:4860::8888", "::ffff:8.8.8.8", "64:ff9b::808:808" };
    for (size_t i = 0; i < sizeof inside / sizeof *inside; i++)
        ok(private(inside[i]), inside[i]);
    for (size_t i = 0; i < sizeof outside / sizeof *outside; i++)
        ok(!private(outside[i]), outside[i]);
    printf("plain: %d ok, %d bad\n", good, bad);
    return bad != 0;
}
