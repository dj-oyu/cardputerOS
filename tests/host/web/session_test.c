/* The page renderer of lib/web (Blood) on the host: loads tests/host/web/site and checks the
 * page, its links, pictures, fragments, scrolling and the recovery after a trap.
 * usage: session_test SITE_DIR [OUT_PREFIX] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "czweb_lib.h"

/* lib/web/font.c and what it needs of the kernel */
unsigned char *web_font(int which, size_t *len);
void *cz_malloc(size_t n) { return malloc(n); }
void *cz_realloc(void *p, size_t n) { return realloc(p, n); }
void cz_free(void *p) { free(p); }

#define W 320
#define H 147

typedef struct { int op; unsigned arg; const char *file, *fragment; const char *shot; } step_t;
/* For op 6: n[0] the operation; R(i): the node register i holds.  `to` >= 0: the answer goes there. */
typedef struct { unsigned n[4]; const char *s, *t; int rc; const char *text; int to; } dom_t;
#define R(i) (0xfffff000u + (i))
#define ANY  (-1000)
#define ANYTEXT NULL

static const char *g_dir, *g_out;
static const step_t *g_steps;
static int g_at, g_fail;
static char *g_body;
static long g_len;
static int g_height, g_place, g_links, g_missing;
static const dom_t *g_dom;
static unsigned g_reg[8];
static char g_html[65536];
static int g_live;
static char g_title[128], g_urls[4096];
static unsigned char g_px[4][W * H * 4];
static int g_draws;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    g_fail += !ok;
}

static long slurp(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) { g_missing++; return -1; }
    fseek(f, 0, SEEK_END);
    g_len = ftell(f);
    rewind(f);
    g_body = malloc((size_t)g_len + 1);
    g_len = (long)fread(g_body, 1, (size_t)g_len, f);
    fclose(f);
    return g_len;
}

int32_t czweb_next(uint32_t *arg, size_t n)
{
    (void)n;
    const step_t *s = &g_steps[g_at++];
    arg[0] = s->arg;
    if (s->op == 6) {
        const dom_t *d = &g_dom[s->arg];
        for (int i = 0; i < 4; i++) arg[i] = d->n[i] >= 0xfffff000u && d->n[i] != ~0u ? g_reg[d->n[i] & 7] : d->n[i];
        arg[4] = d->s ? (uint32_t)strlen(d->s) : 0;
        arg[5] = d->t ? (uint32_t)strlen(d->t) : 0;
    }
    if (s->op == 5) { g_links = 0; g_urls[0] = 0; }
    if (s->op == 1 || s->op == 3 || s->op == 4) { g_links = 0; g_urls[0] = 0; }
    return s->op;
}

int64_t czweb_load(uint32_t kind, const uint8_t *url, size_t n)
{
    char u[512];
    snprintf(u, sizeof u, "%.*s", (int)n, (const char *)url);
    if (kind == 0 && !strcmp(g_steps[g_at - 1].file, "@html")) {
        g_body = strdup(g_html);
        return g_len = (long)strlen(g_html);
    }
    if (kind == 0) return slurp(g_steps[g_at - 1].file);
    if (kind == 3) {
        size_t len = 0;
        g_body = (char *)web_font(!n ? 2 : !strcmp(u, "bold"), &len);
        return g_len = g_body ? (long)len : -1;
    }
    const char *base = "http://site.test/";
    return strncmp(u, base, strlen(base)) ? -1 : slurp(u + strlen(base));
}

int32_t czweb_take(uint8_t *out, size_t n)
{
    memcpy(out, g_body, n);
    free(g_body);
    g_body = NULL;
    return 0;
}

int32_t czweb_about(uint32_t what, uint8_t *out, size_t n)
{
    const step_t *s = &g_steps[g_at - 1];
    char t[512] = "";
    if (what == 0) snprintf(t, sizeof t, "http://site.test/%s", s->file);
    if (what == 3 && g_live) strcpy(t, "1");
    if (what == 2 && s->fragment) snprintf(t, sizeof t, "%s", s->fragment);
    size_t l = strlen(t);
    memcpy(out, t, l < n ? l : n);
    return (int32_t)l;
}

int32_t czweb_page(int32_t height, int32_t at, const uint8_t *title, size_t n)
{
    g_height = height;
    g_place = at;
    snprintf(g_title, sizeof g_title, "%.*s", (int)n, (const char *)title);
    return 0;
}

int32_t czweb_link(uint32_t id, uint32_t info, int32_t x, int32_t y, int32_t w, int32_t h, const uint8_t *url, size_t n)
{
    size_t l = strlen(g_urls);
    printf("     link %u (%x) at %d,%d %dx%d %.*s\n", id, info, x, y, w, h, (int)n, (const char *)url);
    snprintf(g_urls + l, sizeof g_urls - l, "%.*s ", (int)n, (const char *)url);
    g_links++;
    return 0;
}

int32_t czweb_pixels(const uint8_t *px, size_t n)
{
    if (n == sizeof g_px[0]) memcpy(g_px[g_draws % 4], px, n);
    const char *shot = g_steps[g_at - 1].shot;
    if (g_out && shot) {
        char path[512];
        snprintf(path, sizeof path, "%s%s.ppm", g_out, shot);
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6 %d %d 255\n", W, H);
            for (size_t i = 0; i + 3 < n; i += 4) fwrite(px + i, 1, 3, f);
            fclose(f);
        }
    }
    g_draws++;
    return 0;
}

int32_t czweb_rest(void) { return 0; }
int32_t czweb_fonts(uint32_t n) { (void)n; return 0; }
int32_t czweb_want(uint32_t kind, const uint8_t *url, size_t n) { (void)kind; (void)url; (void)n; return 0; }

int32_t czweb_word(uint32_t which, uint8_t *out, size_t n)
{
    const dom_t *d = &g_dom[g_steps[g_at - 1].arg];
    memcpy(out, which ? d->t : d->s, n);
    return 0;
}

int32_t czweb_answer(int32_t rc, const uint8_t *text, size_t n)
{
    int at = (int)g_steps[g_at - 1].arg;
    const dom_t *d = &g_dom[at];
    char got[65536];
    snprintf(got, sizeof got, "%.*s", (int)n, (const char *)text);
    if (d->n[0] == 14 && d->to == 7) snprintf(g_html, sizeof g_html, "<!doctype html>%s", got);
    else if (d->to >= 0) g_reg[d->to] = n ? (unsigned)strtoul(got, NULL, 10) : (unsigned)rc;
    if ((d->rc != ANY && d->rc != rc) || (d->text && strcmp(d->text, got))) {
        printf("FAIL operation %d (%u): answered %d \"%.200s\", expected %d \"%s\"\n", at, d->n[0], rc, got, d->rc, d->text ? d->text : "");
        g_fail++;
    }
    return 0;
}

static int run(const step_t *steps)
{
    g_steps = steps;
    g_at = g_draws = g_missing = 0;
    return czweb_session(W, H, 1.0f);
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : "tests/host/web/site";
    g_out = argc > 2 ? argv[2] : NULL;
    blood_thread_enter();

    static const step_t page[] = {
        { 1, 0, "index.html", NULL, NULL }, { 2, 0, NULL, NULL, "index" }, { 2, 60, NULL, NULL, "scrolled" }, { 2, 0, NULL, NULL, NULL }, { 0 } };
    check(run(page) == 1 && g_draws == 3, "a page opens, paints three times, and the session ends");
    check(!strcmp(g_title, "Test site"), "title");
    check(g_height > H && g_place == -1, "height, no fragment");
    check(strstr(g_urls, "http://site.test/second.html#deep ") && strstr(g_urls, "https://other.test/a?b=1 "), "link addresses are absolute");
    check(memcmp(g_px[0], g_px[1], sizeof g_px[0]) != 0, "scrolling changes the picture");
    check(memcmp(g_px[0], g_px[2], sizeof g_px[0]) == 0, "scrolling back restores it");
    check(g_px[0][0] == 0x10 && g_px[0][1] == 0x20 && g_px[0][2] == 0x30, "the linked style sheet counts");
    check(g_missing == 1, "a missing style sheet is asked for once and left out");

    static const step_t pics[] = { { 1, 0, "index.html", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 3, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, "images" }, { 0 } };
    int before = g_height;
    check(run(pics) == 1 && g_height > before, "a picture makes the page longer");

    static const step_t deep[] = { { 1, 0, "second.html", "deep", NULL }, { 2, 0, NULL, NULL, NULL }, { 4, 0, "second.html", "name%64", NULL }, { 0 } };
    check(run(deep) == 1 && g_place > 0, "a fragment finds its element, also by name and escaped");

    static const step_t none[] = { { 2, 0, NULL, NULL, NULL }, { 3, 0, NULL, NULL, NULL }, { 4, 0, NULL, NULL, NULL }, { 0 } };
    check(run(none) == 1 && g_draws == 0, "commands without a page do nothing");

    static const step_t empty[] = { { 1, 0, "empty.html", NULL, NULL }, { 2, 5000, NULL, NULL, NULL }, { 0 } };
    check(run(empty) == 1 && g_draws == 1, "an empty page, painted far below its end");

    /* what scripts do; then the page they leave is parsed anew and has to look the same */
    enum { NO = 0xffffffffu };
    static const dom_t ops[] = {
        { { 11, 0, 1, 0 }, "h1", 0, 0, NULL, 0 },                    /* 0: r0 = h1 */
        { { 0, R(0) }, 0, 0, 0, "1 h1", -1 },
        { { 7, R(0) }, "Changed by a script", 0, 0, NULL, -1 },
        { { 3, R(0) }, "style", "color: red; font-size: 30px", 0, NULL, -1 },
        { { 8, 0, 1, 0 }, "p", 0, ANY, NULL, 1 },                    /* 4: r1 = p */
        { { 15, R(1) }, "new <b class=x>text</b> <button>Press</button><script>no</script>", 0, ANY, NULL, 2 },
        { { 9, R(1), R(2), NO }, 0, 0, 0, NULL, -1 },
        { { 1, R(0), 0 }, 0, 0, ANY, NULL, 3 },                      /* 7: r3 = body */
        { { 9, R(3), R(1), NO }, 0, 0, 0, NULL, -1 },
        { { 9, R(1), R(3), NO }, 0, 0, -1, NULL, -1 },               /* 9: body into its own child */
        { { 9, R(3), R(3), NO }, 0, 0, -1, NULL, -1 },
        { { 9, 999999, R(1), NO }, 0, 0, -1, NULL, -1 },
        { { 9, R(3), 999999, NO }, 0, 0, -1, NULL, -1 },
        { { 11, 0, 0, 0 }, ":::", 0, -2, NULL, -1 },                 /* 13 */
        { { 8, 0, 1, 0 }, "style", 0, ANY, NULL, 4 },
        { { 7, R(4) }, ".menu { background: #fd0; padding: 9px }", 0, 0, NULL, -1 },
        { { 9, R(3), R(4), R(0) }, 0, 0, 0, NULL, -1 },
        { { 11, 0, 1, 0 }, "ul", 0, 0, NULL, 5 },                    /* 17: r5 = ul */
        { { 12, R(5) }, ".menu, #none", 0, 1, NULL, -1 },
        { { 2, R(5) }, "class", 0, 1, "menu", -1 },
        { { 2, R(5) }, "nothing", 0, 0, "", -1 },
        { { 11, 0, 1, 0 }, "li:last-child", 0, 0, NULL, 6 },         /* 21 */
        { { 10, R(6) }, 0, 0, 0, NULL, -1 },
        { { 22, 0, R(6) }, 0, 0, 0, NULL, -1 },
        { { 22, 0, R(5) }, 0, 0, 1, NULL, -1 },
        { { 19, R(0) }, "font-size", 0, 0, "30px", -1 },             /* 25 */
        { { 18, R(0) }, 0, 0, 1, NULL, -1 },
        { { 20, R(5), 1 }, 0, 0, 0, NULL, -1 },
        { { 11, 0, 1, 0 }, "html", 0, 0, NULL, 6 },
        { { 14, R(6), 1 }, 0, 0, 0, NULL, 7 },                       /* 29: the page as text */
        { { 21, 0, 20, 20 }, 0, 0, ANY, NULL, 2 },
        { { 0, R(2) }, 0, 0, 0, "1 h1", -1 },
        { { 77, 0 }, 0, 0, -1, NULL, -1 },
        { { 5, R(5) }, 0, 0, 0, "class\n", -1 },
        { { 17, 0 }, "none", 0, -1, NULL, -1 },
        { { 13, R(0) }, "body", 0, ANY, NULL, 2 },
    };
    enum { NOPS = sizeof ops / sizeof *ops };
    static step_t dom[NOPS + 8];
    int k = 0;
    g_dom = ops;
    g_live = 1;
    dom[k++] = (step_t){ 1, 0, "index.html", NULL, NULL };
    dom[k++] = (step_t){ 2, 0, NULL, NULL, "before" };
    for (int i = 0; i < NOPS; i++) dom[k++] = (step_t){ 6, (unsigned)i, NULL, NULL, NULL };
    dom[k++] = (step_t){ 5, 0, NULL, NULL, NULL };
    dom[k++] = (step_t){ 2, 0, NULL, NULL, "changed" };
    dom[k++] = (step_t){ 1, 0, "@html", NULL, NULL };
    dom[k++] = (step_t){ 2, 0, NULL, NULL, "anew" };
    dom[k++] = (step_t){ 0 };
    int fails = g_fail;
    check(run(dom) == 1 && g_draws == 3 && g_fail == fails, "operations of scripts answer as they should");
    check(memcmp(g_px[0], g_px[1], sizeof g_px[0]) != 0, "they change the picture");
    check(memcmp(g_px[1], g_px[2], sizeof g_px[0]) == 0, "the changed page looks like the same page parsed anew");
    g_live = 0;

    /* forms, on a page without scripts */
#define FIND(id, reg) { { 11, 0, 1, 0 }, id, 0, 0, NULL, reg }
#define INS(r, text, rc) { { 42, R(r), 0 }, text, 0, rc, NULL, -1 }
#define EDIT(r, how, rc) { { 42, R(r), how }, 0, 0, rc, NULL, -1 }
#define VALUE(r, text) { { 33, R(r) }, 0, 0, ANY, text, -1 }
#define DATA(r, by, how, rc, text) { { 46, R(r), by, how }, 0, 0, rc, text, -1 }
    static const dom_t forms[] = {
        FIND("#f", 0), FIND("#q", 1), FIND("#t", 2), FIND("#s", 3), FIND("#r1", 4), FIND("#b", 5),
        { { 32, R(1) }, 0, 0, 0x1001, "text", -1 }, { { 32, R(2) }, 0, 0, 0x1002, "textarea", -1 },
        { { 32, R(3) }, 0, 0, 0x1005, "select-one", -1 }, { { 32, R(0) }, 0, 0, 13, "", -1 },
        DATA(0, NO, 0, 1, "q=ab&p=pw&c=on&r=2&s=Two+words&h=%26%3D%2B+%C3%A9&t=one%0Atwo&n=3&outside="),
        DATA(0, NO, 5, -5, ANYTEXT), { { 43, 999999 }, 0, 0, -1, NULL, -1 }, { { 38, 999999 }, 0, 0, 0, "-1", -1 },
        /* typing: 6 characters at most, one line; UTF-16 counts */
        { { 38, R(1) }, 0, 0, 2, "-1", -1 }, INS(1, "c\nd", 1), VALUE(1, "abcd"), INS(1, "\xf0\x9f\x98\x80zz", 1), VALUE(1, "abcd\xf0\x9f\x98\x80"),
        { { 41, R(1) }, 0, 0, 0, "6 6", -1 }, EDIT(1, 1, 1), VALUE(1, "abcd"), EDIT(1, 3, 2), EDIT(1, 3 + 256, 2), { { 41, R(1) }, 0, 0, 0, "2 3", -1 },
        EDIT(1, 2, 1), VALUE(1, "abd"), EDIT(1, 5, 2), EDIT(1, 5, 0), EDIT(1, 1, 0), INS(1, "", 0), EDIT(1, 9, 2), INS(1, "&\xe3\x81\x82", 1), EDIT(1, 77, -1),
        { { 40, R(1), 1, 9 }, 0, 0, 0, NULL, -1 }, { { 41, R(1) }, 0, 0, 0, "1 2", -1 },
        /* 34: the caret goes up and down in a text */
        { { 38, R(2) }, 0, 0, 3, NULL, -1 }, VALUE(2, "one\ntwo"), EDIT(2, 7, 2), { { 41, R(2) }, 0, 0, 0, "3 3", -1 }, EDIT(2, 8, 2), EDIT(2, 5, 2),
        INS(2, "\r\n", 1), VALUE(2, "one\n\ntwo"), { { 34, R(2), 0 }, "a\r\nb", 0, 1, NULL, -1 },
        /* choices */
        { { 42, R(4), 11 }, 0, 0, 1, NULL, -1 }, { { 42, R(3), 10 }, 0, 0, 1, NULL, -1 }, VALUE(3, "x"), { { 42, R(3), 10 }, 0, 0, 0, NULL, -1 },
        { { 36, R(3), 1, 0 }, 0, 0, 1, NULL, -1 }, VALUE(3, "No"),
        DATA(0, R(5), 1, 2, "GET\nhttp://site.test/find?q=%26%E3%81%82&p=pw&c=on&r=2&h=%26%3D%2B+%C3%A9&t=a%0D%0Ab&n=3&go=yes&outside=#part\n\n"),
        { { 36, R(3), NO, 0 }, 0, 0, 1, NULL, -1 }, VALUE(3, ""),
        { { 34, R(0), 2 }, 0, 0, 0, NULL, -1 }, VALUE(1, "ab"), VALUE(3, "Two words"),
        DATA(0, NO, 0, 1, "q=ab&p=pw&c=on&r=2&s=Two+words&h=%26%3D%2B+%C3%A9&t=one%0Atwo&n=3&outside="),
        /* a label, Tab, numbers */
        FIND("#l", 6), FIND("#c", 7), { { 44, R(6), 1 }, 0, 0, ANY, NULL, 6 }, { { 35, R(6), 0 }, 0, 0, 0, NULL, -1 }, { { 32, R(7) }, 0, 0, 0x1003, "checkbox", -1 },
        FIND("#p", 6), { { 44, R(1), 3 }, 0, 0, ANY, NULL, 7 }, { { 32, R(7) }, 0, 0, 0x3001, "password", -1 }, { { 44, R(7), 4 }, 0, 0, ANY, NULL, 7 },
        { { 33, R(7) }, 0, 0, 0, "ab", -1 }, { { 44, R(1), 4 }, 0, 0, -1, NULL, -1 }, { { 44, NO, 3 }, 0, 0, ANY, NULL, 7 }, { { 33, R(7) }, 0, 0, 0, "ab", -1 },
        FIND("#n", 6), { { 42, R(6), 10 }, 0, 0, 1, NULL, -1 }, VALUE(6, "5"), { { 34, R(6), 0 }, "8", 0, 1, NULL, -1 }, { { 47, R(6) }, 0, 0, 128, "It must go in steps of 2.", -1 },
        { { 34, R(6), 0 }, "11", 0, 1, NULL, -1 }, { { 47, R(6) }, 0, 0, 64, "It must be at most 9.", -1 }, { { 34, R(6), 0 }, "1e", 0, 1, "", -1 }, VALUE(6, ""),
        { { 34, R(6), 0 }, "3", 0, 1, NULL, -1 }, { { 47, R(6), 1 }, "Mine", 0, 0, NULL, -1 }, { { 47, R(6) }, 0, 0, 512, "Mine", -1 }, { { 47, R(6), 1 }, "", 0, 0, NULL, -1 },
        /* another form: POST */
        FIND("#g", 0), FIND("#m", 1), { { 34, R(1), 1 }, "x\"y", 0, 1, NULL, -1 }, { { 47, R(1) }, 0, 0, 2, NULL, -1 }, { { 44, R(1), 0 }, 0, 0, ANY, NULL, 7 }, { { 32, R(7) }, 0, 0, 13, "", -1 },
        { { 44, R(0), 2 }, 0, 0, -1, NULL, -1 },
        DATA(0, NO, 1, 1, "POST\nhttp://site.test/to\nmultipart/form-data; boundary=----CardputerWebForm0\n------CardputerWebForm0\r\nContent-Disposition: form-data; "
             "name=\"m%22x\"\r\n\r\nx\"y\r\n------CardputerWebForm0--\r\n"),
        { { 46, R(0), NO, 3 }, "a=1&b+c=%C3%A9", 0, 1, "POST\nhttp://site.test/to\nmultipart/form-data; boundary=----CardputerWebForm0\n------CardputerWebForm0\r\n"
             "Content-Disposition: form-data; name=\"a\"\r\n\r\n1\r\n------CardputerWebForm0\r\nContent-Disposition: form-data; name=\"b c\"\r\n\r\n\xc3\xa9\r\n------CardputerWebForm0--\r\n", -1 },
        FIND("#k", 0), DATA(0, NO, 5, 1, "POST\nhttp://site.test/form.html\ntext/plain\na=b\r\n"),
        FIND("datalist input", 1), { { 47, R(1) }, 0, 0, 1024, "", -1 }, { { 42, R(0), 0 }, "x", 0, -1, NULL, -1 }, { { 46, R(1), NO, 1 }, 0, 0, -1, NULL, -1 },
        FIND("#q", 1), { { 38, R(1) }, 0, 0, ANY, NULL, -1 }, { { 42, R(1), 9 }, 0, 0, ANY, NULL, -1 }, INS(1, "abcdef", 1), { { 42, R(1), 3 + 256 }, 0, 0, 2, NULL, -1 },
    };
    enum { NFORMS = sizeof forms / sizeof *forms };
    static step_t steps[NFORMS + 8];
    k = 0;
    g_dom = forms;
    steps[k++] = (step_t){ 1, 0, "form.html", NULL, NULL };
    steps[k++] = (step_t){ 2, 0, NULL, NULL, "form" };
    for (int i = 0; i < NFORMS; i++) steps[k++] = (step_t){ 6, (unsigned)i, NULL, NULL, NULL };
    steps[k++] = (step_t){ 5, 0, NULL, NULL, NULL };
    steps[k++] = (step_t){ 2, 0, NULL, NULL, "typed" };
    steps[k++] = (step_t){ 0 };
    fails = g_fail;
    check(run(steps) == 1 && g_draws == 2 && g_fail == fails, "forms: typing, choices, what is sent");
    check(memcmp(g_px[0], g_px[1], sizeof g_px[0]) != 0, "the caret and the text show");
    check(g_links == 13, "every control can be reached");

    static const step_t trap[] = { { 1, 0, "index.html", NULL, NULL }, { 99, 0, NULL, NULL, NULL }, { 0 } };
    int r = run(trap);
    printf("     trap: returned %d, code %d, \"%s\"\n", r, blood_last_trap_code(), blood_last_trap_msg() ? blood_last_trap_msg() : "");
    check(r == 0 && blood_last_trap_code() != 0, "a trap comes back as 0 with a reason");
    check(run(page) == 1 && g_draws == 3, "a new session works after it");
    blood_thread_leave();
    printf("%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail != 0;
}
