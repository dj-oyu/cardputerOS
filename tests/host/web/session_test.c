/* The page renderer of lib/web (Blood) on the host: loads tests/host/web/site and checks the
 * page, its links, pictures, fragments, scrolling and the recovery after a trap.
 * usage: session_test SITE_DIR [OUT_PREFIX] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "czweb_lib.h"
#include "../../../lib/web/strips.c"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "../../../third_party/stb_image/stb_image.h"
#pragma clang diagnostic pop

/* lib/web/font.c and what it needs of the kernel */
unsigned char *web_font(int which, size_t *len);
void *cz_malloc(size_t n) { return malloc(n); }
void *cz_realloc(void *p, size_t n) { return realloc(p, n); }
void cz_free(void *p) { free(p); }
int cz_away(int (*fn)(void *), void *arg, size_t stack) { (void)stack; return fn(arg); }
void cz_breathe(void) { }

#define W 320
#define H 147

typedef struct { int op; unsigned arg; const char *file, *fragment; const char *shot; unsigned left, how; const char *node; unsigned rows; } step_t;     /* node: the end of a link's address */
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
static int g_wide, g_slides, g_nslid, g_slid[32], g_nx;
static struct { unsigned id; int x, w; char url[64]; } g_x[64];  /* the links of the last report */
static const dom_t *g_dom;
static unsigned g_reg[8];
static char g_html[65536];
static int g_live;
static char g_title[128], g_urls[4096];
static unsigned char g_px[4][W * H * 4];
static int g_draws, g_bars;
static unsigned char g_large[1300 * 800 * 4];     /* the last picture, of any size */
static size_t g_nlarge;
static int g_card, g_cards, g_japanese;   /* a font on the card (the bold letters); how often it and the Japanese one were read */
static unsigned g_sum[16];       /* of each picture */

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
    arg[1] = s->left;
    arg[2] = s->how;
    arg[3] = s->op == 2 ? s->rows : ~0u;
    for (int i = 0; s->node && i < g_nx; i++)
        if (strstr(g_x[i].url, s->node)) arg[3] = g_x[i].id;
    if (s->op && s->op != 2 && s->op != 6 && s->op != 9) g_nx = 0;
    if (s->op == 10 || s->op == 11) { g_links = 0; g_urls[0] = 0; }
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
        if (!strcmp(u, "card")) {
            g_cards++;
            if (!g_card) return -1;
        }
        g_japanese += !n;
        g_body = (char *)web_font(!n ? 2 : !strcmp(u, "bold") || !strcmp(u, "card"), &len);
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

int32_t czweb_wide(int32_t w, int32_t slides) { g_wide = w; g_slides = slides; return 0; }
int32_t czweb_slid(int32_t yes) { if (g_steps[g_at - 1].op == 2) g_bars = yes; else g_slid[g_nslid++ % 32] = yes; return 0; }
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
    if (g_nx < 64) {
        g_x[g_nx].id = id, g_x[g_nx].x = x, g_x[g_nx].w = w;
        snprintf(g_x[g_nx++].url, sizeof g_x[0].url, "%.*s", (int)n, (const char *)url);
    }
    return 0;
}

static void again_drawn(const char *how, const unsigned char *px);
int32_t czweb_pixels(const uint8_t *px, size_t n)
{
    if (n == sizeof g_px[0]) memcpy(g_px[g_draws % 4], px, n);
    if (n <= sizeof g_large) memcpy(g_large, px, g_nlarge = n);
    unsigned sum = 2166136261u;
    for (size_t i = 0; i < n; i++) sum = (sum ^ px[i]) * 16777619u;
    if (g_draws < 16) g_sum[g_draws] = sum;
    const char *shot = g_steps[g_at - 1].shot;
    if (shot && *shot == '@') { again_drawn(shot, px); return g_draws++, 0; }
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
/* Pictures near what is shown: the first g_late that are asked for are still on their way. */
static int g_late, g_asked, g_came[16], g_ncame;
static char g_near[1024];
int32_t czweb_arrived(int32_t n) { g_came[g_ncame++ % 16] = n; return 0; }
int32_t czweb_want(uint32_t kind, const uint8_t *url, size_t n)
{
    if (kind != 8) return 0;
    size_t l = strlen(g_near);
    snprintf(g_near + l, sizeof g_near - l, "%.*s ", (int)n, (const char *)url);
    return g_asked++ >= g_late;
}

int32_t czweb_word(uint32_t which, uint8_t *out, size_t n)
{
    const dom_t *d = &g_dom[g_steps[g_at - 1].arg];
    memcpy(out, which ? d->t : d->s, n);
    return 0;
}

/* Files of the page (operations 168 and 169): strips of a JPEG are put together as lib/web/save.c does. */
static unsigned char g_file[1 << 20];
static size_t g_nfile;
static int g_bad_strips;
static unsigned char g_strip[1 << 18];   /* the last one */
static size_t g_nstrip;
static web_strips_t g_strips;
static int to_file(void *arg, const void *p, size_t n)
{
    (void)arg;
    if (n > sizeof g_file - g_nfile) return -2;
    memcpy(g_file + g_nfile, p, n);
    g_nfile += n;
    return 0;
}

static void again_answer(const uint8_t *text, size_t n);
int32_t czweb_answer(int32_t rc, const uint8_t *text, size_t n)
{
    int at = (int)g_steps[g_at - 1].arg;
    const dom_t *d = &g_dom[at];
    if (d->n[0] == 169 && rc >= 0) {
        g_bad_strips += web_strips_add(&g_strips, text, n) < 0;
        if ((size_t)n <= sizeof g_strip) memcpy(g_strip, text, g_nstrip = (size_t)n);
        return 0;
    }
    if (d->n[0] == 178) { again_answer(text, n); return 0; }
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

/* Is picture b, columns 0 to n, the same as picture a from column `from` on? */
static int moved_by(int a, int b, int from, int n)
{
    for (int y = 0; y < H; y++)
        if (memcmp(g_px[a] + (y * W + from) * 4, g_px[b] + y * W * 4, (size_t)n * 4)) return 0;
    return 1;
}
static int link_x(const char *end) { for (int i = 0; i < g_nx; i++) if (strstr(g_x[i].url, end)) return g_x[i].w ? g_x[i].x : -1; return -2; }

static int run(const step_t *steps)
{
    g_steps = steps;
    g_at = g_draws = g_missing = 0;
    return czweb_session(W, H, 1.0f);
}

#ifndef AGAIN_SEEDS
#define AGAIN_SEEDS 3
#endif
#include "again.h"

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
    check(g_cards == 1, "the card is asked for a font");
    check(g_missing == 1, "a missing style sheet is asked for once and left out");

    /* The same page, one with Japanese and a font of its own, the first one again. */
    static const step_t carded[] = { { 1, 0, "index.html", NULL, NULL }, { 2, 0, NULL, NULL, "card" }, { 1, 0, "@html", NULL, NULL }, { 2, 0, NULL, NULL, "card-ja" },
        { 1, 0, "index.html", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 0 } };
    static unsigned char bare[W * H * 4];
    run(page);
    memcpy(bare, g_px[0], sizeof bare);
    strcpy(g_html, "<meta charset=utf-8><style>@font-face { font-family: F; src: url(none.ttf) } i { font-family: F }</style><p>Text <i>of</i> \xe6\xbc\xa2\xe5\xad\x97</p>");
    g_card = 1;
    g_cards = g_japanese = 0;
    check(run(carded) == 1 && g_draws == 3, "with a font on the card");
    check(memcmp(g_px[0], bare, sizeof bare) != 0, "it is used for letters");
    check(g_japanese == 1, "and the kernel's for what it lacks");
    check(g_cards == 1 && memcmp(g_px[0], g_px[2], sizeof bare) == 0, "it is read once, and still there after a page with fonts");
    g_card = 0;

    /* Another screen while the page is open (OP_SIZE), and parts of a picture. */
    strcpy(g_html, "<title>T</title><style>body{margin:0}p{margin:0;height:20px;background:#fff}#a{display:block;height:900px;background:linear-gradient(red,blue)}"
                   "@media (min-width:600px){p{height:50px;background:#00ff00}}</style><p></p><a id=a href=http://site.test/a>words</a>");
    static const step_t sizes[] = { { 1, 0, "@html", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 11, 640, NULL, NULL, NULL, 300, 1 }, { 2, 0, NULL, NULL, NULL }, { 0 } };
    static const step_t back[] = { { 1, 0, "@html", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 11, 640, NULL, NULL, NULL, 300, 2 }, { 2, 0, NULL, NULL, NULL },
        { 11, W, NULL, NULL, NULL, H, 1 }, { 2, 0, NULL, NULL, NULL }, { 2, 40, NULL, NULL, NULL }, { 2, 40, NULL, NULL, NULL, 0, 100, NULL, 30 }, { 0 } };
    for (g_live = 0; g_live < 2; g_live++) {
        check(run(sizes) == 1 && g_height == 950 && g_nlarge == 640 * 300 * 4 && g_links == 1, "a page on another screen is laid out for that");
        check(g_large[0] == 0 && g_large[1] == 255 && g_large[100 * 640 * 4] > 200, "with its media queries");
        check(run(back) == 1 && g_height == 920, "and back");
        check(!memcmp(g_px[0], g_px[2], sizeof g_px[0]), "as it was, from two dots for a pixel");
        int off = g_nlarge == W * 30 * 4 ? 0 : 999;
        for (size_t i = 0; off < 999 && i < g_nlarge; i++) off = abs(g_large[i] - g_px[3][100 * W * 4 + i]) > off ? abs(g_large[i] - g_px[3][100 * W * 4 + i]) : off;
        check(off <= 1, "some rows are those of the whole picture, but for the rounding of the gradient");
        printf("     off by %d\n", off);
    }
    g_live = 0;
    /* A box that moves sideways, on the second screen: its bar wants a whole picture. */
    strcpy(g_html, "<style>body{margin:0;height:2000px}div{margin-top:300px;overflow-x:auto;width:200px}p{width:900px;height:50px;margin:0}</style><div><p>wide</p></div>");
    static const step_t unbarred[] = { { 1, 0, "@html", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 2, 40, NULL, NULL, NULL, 0, 107, NULL, 40 }, { 0 } };
    static const step_t barred[] = { { 1, 0, "@html", NULL, NULL }, { 2, 170, NULL, NULL, NULL }, { 2, 210, NULL, NULL, NULL, 0, 107, NULL, 40 }, { 0 } };
    check(run(unbarred) == 1 && g_slides == 1 && !g_bars && g_nlarge == W * 40 * 4, "rows while no box that moves is in sight");
    check(run(barred) == 1 && g_bars && g_nlarge == W * H * 4, "all of it when one is");
    run(page);

    static const step_t pics[] = { { 1, 0, "index.html", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 3, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, "images" }, { 0 } };
    int before = g_height;
    check(run(pics) == 1 && g_height > before, "a picture makes the page longer");

    /* what floats: a bar below goes behind the end, what waits off the screen is nowhere, key H hides the rest */
#define TEXT "<!doctype html><body style='margin:0'><p>Text</p><div style='height:%dpx;background:#abc'>x</div><p>End</p><div style='position:%s;bottom:0;height:20px;background:#080'></div>"
    static const step_t plain[] = { { 1, 0, "@html", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 2, 150, NULL, NULL, NULL }, { 0 } };
    static const step_t bars[] = { { 1, 0, "@html", NULL, NULL }, { 2, 0, NULL, NULL, "bars" }, { 2, 150, NULL, NULL, NULL }, { 2, 1000, NULL, NULL, "bars2" }, { 0 } };
    static const step_t over[] = { { 1, 0, "@html", NULL, NULL }, { 2, 0, NULL, NULL, "over" }, { 5, 1, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 5, 1, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 0 } };
    snprintf(g_html, sizeof g_html, TEXT, 900, "static");
    check(run(plain) == 1, "a page where nothing floats");
    unsigned top = g_sum[0], second = g_sum[1];
    int high = g_height;
    snprintf(g_html, sizeof g_html, TEXT "<div style='position:fixed;bottom:0;left:0;right:0;height:300px;background:#fc0'><a href=/bar>Bar</a>"
             "<b style='position:absolute;top:-20px;left:0;height:20px'>Balloon</b></div>"
             "<div style='position:fixed;bottom:-150px;height:100px;width:99px;background:red'><a href=/waits>Waits</a></div>", 900, "sticky");
    check(run(bars) == 1 && g_height == high + 320 && g_links == 1, "bars come after the end of the page");
    check(g_sum[0] == top && g_sum[1] == second, "and cover nothing, on no screen");
    snprintf(g_html, sizeof g_html, TEXT "<div style='position:fixed;inset:0;background:#000'><a href=/no>No</a></div>", 900, "sticky");
    check(run(over) == 1 && g_sum[0] != top && g_height == high, "a dialog over all of it stays");
    check(g_sum[1] == top && g_sum[2] == g_sum[0] && g_links == 1, "until it is hidden, and it comes back");

    static const step_t frames[] = { { 1, 0, "frames.html", NULL, NULL }, { 2, 0, NULL, NULL, "frames" }, { 2, 0, NULL, NULL, "frames1" }, { 2, 400, NULL, NULL, "frames2" }, { 0 } };
    check(run(frames) == 1 && g_draws == 3 && g_links == 6, "frames: those one can see and open");
    check(strstr(g_urls, "https://video.example/embed/1?a=b ") && strstr(g_urls, "http://site.test/map.html ") && strstr(g_urls, "https://a-long-name-of-a-site.example/ ") && !strstr(g_urls, "hidden"), "their addresses");
    check(strstr(g_urls, "https://subject.example/a?b=1 ") && strstr(g_urls, "http://site.test/map2.html ") && strstr(g_urls, "http://site.test/map3.html "), "a card leads to what it is about");
    check(memcmp(g_px[0], g_px[1], sizeof g_px[0]) == 0, "their boxes stay");

    /* the same by themselves: only what is in sight or a screen below it, and nothing twice */
    static const step_t near[] = { { 1, 0, "@html", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 9, 0, NULL, NULL, NULL }, { 9, 0, NULL, NULL, NULL }, { 5, 0, "", NULL, NULL },
        { 2, 0, NULL, NULL, "near" }, { 9, 0, NULL, NULL, NULL }, { 9, 900, NULL, NULL, NULL }, { 9, 900, NULL, NULL, NULL }, { 3, 0, "", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 0 } };
    strcpy(g_html, "<!doctype html><style>div{width:40px;height:40px}.a{background:url(http://site.test/square.png?a)}.a:before{content:url(http://site.test/square.png)}"
           ".n{display:none;background:url(http://site.test/hidden.png)}.f{margin-top:900px;background:url(http://site.test/far.png)}</style>"
           "<img src=http://site.test/square.png><img src=http://site.test/square.png><img src=http://site.test/lost.png><div class=n></div><p><span class=a>x</span></p><div class=f></div>");
    g_late = 5;
    check(run(near) == 1 && g_ncame == 5, "pictures near what is shown");
    check(g_came[0] == 0 && g_came[1] == 2 && g_came[2] == 0 && g_came[3] == 0 && g_came[4] == 0, "they come once they are there");
    printf("     asked: %s\n", g_near);
    check(g_asked == 5 + 4 + 1 && !strstr(g_near, "hidden") && strstr(g_near, "far.png "), "only those, and nothing twice");
    check(memcmp(g_px[0], g_px[1], sizeof g_px[0]) != 0 && memcmp(g_px[1], g_px[2], sizeof g_px[0]) == 0, "they are shown, and asking for all changes nothing more");

    /* one that takes the room kept for it is only painted, and the next layout is the same; an SVG file is drawn once for all frames */
    static const step_t room[] = { { 1, 0, "@html", NULL, NULL }, { 9, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, "room" }, { 2, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL },
        { 3, 0, "", NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 0 } };
    strcpy(g_html, "<!doctype html><style>img{max-width:100%;height:auto}i{display:block;width:40px;height:30px;background:url(\"data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 4 3'>"
           "<circle cx='2' cy='1.5' r='1.3' fill='%23a30' opacity='.6'/></svg>\")}</style><p>a <img src=http://site.test/square.png width=30 height=30> b</p><i></i>");
    g_ncame = g_asked = g_late = 0;
    check(run(room) == 1 && g_came[0] == 1, "a picture whose room was kept needs no layout");
    int most = 0;
    for (int k = 1; k < 4; k++)
        for (size_t i = 0; i < sizeof g_px[0]; i++) most = abs(g_px[k][i] - g_px[0][i]) > most ? abs(g_px[k][i] - g_px[0][i]) : most;
    check(most <= 2 && g_sum[1] == g_sum[2], "it stays where it is, and a copy of an SVG file looks like the file");

    /* the page as Markdown and as JPEG */
    static const dom_t save[] = {
        { { 168, 0, 0, 0 }, 0, 0, 0, "[Home](http://site.test/home)\n\n# Title & more\n\nSome **bold** text with a [link](http://site.test/x?a=1).\n\n- one\n- two\n\n"
          "| A | B |\n| --- | --- |\n| 1 | 2 |\n", -1 },
        { { 169, 0, 0, 512 }, 0, 0, ANY, NULL, -1 }, { { 169, 0, 512, 512 }, 0, 0, ANY, NULL, -1 }, { { 169, 0, 1024, 100 }, 0, 0, ANY, NULL, -1 },
        { { 169, 0, 0, 513 }, 0, 0, -1, "", -1 }, { { 169, 0, 0, 0 }, 0, 0, -1, "", -1 },
    };
    static const step_t saved[] = { { 1, 0, "@html", NULL, NULL }, { 6, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 2, 460, NULL, NULL, NULL }, { 2, 977, NULL, NULL, "save-end" },
        { 6, 1, NULL, NULL, NULL }, { 6, 2, NULL, NULL, NULL }, { 6, 3, NULL, NULL, NULL }, { 6, 4, NULL, NULL, NULL }, { 6, 5, NULL, NULL, NULL }, { 0 } };
    strcpy(g_html, "<!doctype html><title>t</title><style>.no{display:none}</style><nav><a href=/home>Home</a></nav><h1>Title &amp; more</h1>"
           "<p>Some <b>bold</b> text with a <a href='x?a=1'>link</a>.</p><p class=no>hidden</p><ul><li>one<li>two</ul><table><tr><th>A<th>B<tr><td>1<td>2</table><script>no</script>"
           "<div style='height:900px;background:linear-gradient(#fff,#28c)'></div>");
    g_dom = save;
    int bad = g_fail;
    web_strips_start(&g_strips, to_file, NULL, 512, 1124);
    check(run(saved) == 1 && g_draws == 3 && g_fail == bad && !g_bad_strips && web_strips_end(&g_strips) == 0, "the page as Markdown, and its strips as one JPEG");
    int jw = 0, jh = 0, jc = 0, off = 0;
    unsigned char *jpg = stbi_load_from_memory(g_file, (int)g_nfile, &jw, &jh, &jc, 4);
    static const int tops[] = { 0, 460, 977 };
    for (int k = 0; jpg && jw == W && jh == 1124 && k < 3; k++)
        for (size_t i = 0; i < sizeof g_px[0]; i++) off = abs(jpg[tops[k] * W * 4 + i] - g_px[k][i]) > off ? abs(jpg[tops[k] * W * 4 + i] - g_px[k][i]) : off;
    printf("     JPEG %dx%d, %zu bytes, off by %d at most\n", jw, jh, g_nfile, off);
    check(jpg && jw == W && jh == 1124 && off <= 48, "it looks like the page, also across the seams");
    if (g_out) {
        char path[512];
        snprintf(path, sizeof path, "%spage.jpg", g_out);
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(g_file, 1, g_nfile, f); fclose(f); }
    }
    stbi_image_free(jpg);
    unsigned char *cut = malloc(g_nfile);
    memcpy(cut, g_file, g_nfile);
    int refused = 0;
    for (size_t n = 0; n < 700; n++) { web_strips_start(&g_strips, to_file, NULL, 512, 8); g_nfile = 0; refused += web_strips_add(&g_strips, cut, n) < 0; }
    check(refused == 700, "what is no JPEG is refused");
    int limit[2];
    for (int k = 0; k < 2; k++) { web_strips_start(&g_strips, to_file, NULL, 512, 65500 + (unsigned)k); g_nfile = 0; limit[k] = web_strips_add(&g_strips, g_strip, g_nstrip); }
    check(limit[0] >= 0 && limit[1] < 0, "no higher than libjpeg opens");
    free(cut);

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
        { { 7, R(0) }, "Changed by a script", 0, ANY, NULL, 2 },     /* 2: r2 = the new text */
        { { 6, R(2) }, 0, 0, 0, "Changed by a script", -1 },
        { { 3, R(0) }, "style", "color: red; font-size: 30px", 0, NULL, -1 },
        { { 8, 0, 1, 0 }, "p", 0, ANY, NULL, 1 },                    /* 5: r1 = p */
        { { 15, R(1) }, "new <b class=x>text</b> <button>Press</button><script>no</script>", 0, ANY, NULL, 2 },
        { { 9, R(1), R(2), NO }, 0, 0, 0, NULL, -1 },
        { { 1, R(0), 0 }, 0, 0, ANY, NULL, 3 },                      /* 8: r3 = body */
        { { 9, R(3), R(1), NO }, 0, 0, 0, NULL, -1 },
        { { 9, R(1), R(3), NO }, 0, 0, -1, NULL, -1 },               /* 10: body into its own child */
        { { 9, R(3), R(3), NO }, 0, 0, -1, NULL, -1 },
        { { 9, 999999, R(1), NO }, 0, 0, -1, NULL, -1 },
        { { 9, R(3), 999999, NO }, 0, 0, -1, NULL, -1 },
        { { 11, 0, 0, 0 }, ":::", 0, -2, NULL, -1 },                 /* 14 */
        { { 8, 0, 1, 0 }, "style", 0, ANY, NULL, 4 },
        { { 7, R(4) }, ".menu { background: #fd0; padding: 9px }", 0, ANY, NULL, -1 },
        { { 9, R(3), R(4), R(0) }, 0, 0, 0, NULL, -1 },
        { { 11, 0, 1, 0 }, "ul", 0, 0, NULL, 5 },                    /* 18: r5 = ul */
        { { 12, R(5) }, ".menu, #none", 0, 1, NULL, -1 },
        { { 2, R(5) }, "class", 0, 1, "menu", -1 },
        { { 2, R(5) }, "nothing", 0, 0, "", -1 },
        { { 11, 0, 1, 0 }, "li:last-child", 0, 0, NULL, 6 },         /* 22 */
        { { 10, R(6) }, 0, 0, 0, NULL, -1 },
        { { 22, 0, R(6) }, 0, 0, 0, NULL, -1 },
        { { 22, 0, R(5) }, 0, 0, 1, NULL, -1 },
        { { 19, R(0) }, "font-size", 0, 0, "30px", -1 },             /* 26 */
        { { 18, R(0) }, 0, 0, 1, NULL, -1 },
        { { 20, R(5), 1 }, 0, 0, 0, NULL, -1 },
        { { 11, 0, 1, 0 }, "html", 0, 0, NULL, 6 },
        { { 14, R(6), 1 }, 0, 0, 0, NULL, 7 },                       /* 30: the page as text */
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

    /* a canvas shown smaller than it is: a copy of it is kept while it does not change */
    static char red[64 * 64 * 4 + 1], blue[64 * 64 * 4 + 1];
    for (int i = 0; i < 64 * 64; i++) {
        memcpy(red + i * 4, i / 5 & 1 ? "\xff\x01\x01\xff" : "\xff\xff\x01\xff", 4);
        memcpy(blue + i * 4, i / 7 & 1 ? "\x01\x01\xff\xff" : "\x01\xff\x01\xff", 4);
    }
    const dom_t puts[] = { { { 11, 0, 1, 0 }, "canvas", 0, 0, NULL, 0 }, { { 28, R(0) }, red, "64 64 0 0 64 64 5 5", 1, NULL, -1 }, { { 28, R(0) }, blue, "64 64 0 0 64 64 5 5", 1, NULL, -1 } };
    static const step_t kept[] = { { 1, 0, "@html", NULL, NULL }, { 6, 0, NULL, NULL, NULL }, { 6, 1, NULL, NULL, NULL },
        { 2, 0, NULL, NULL, "canvas" }, { 2, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 2, 9, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL },
        { 6, 2, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL },
        { 6, 1, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 2, 0, NULL, NULL, NULL }, { 2, 9, NULL, NULL, NULL }, { 0 } };
    strcpy(g_html, "<!doctype html><style>body{background:#cde}canvas{width:131px;height:70px;border:3px solid;border-radius:9px;opacity:.7}</style><canvas></canvas><p style='height:900px'>");
    g_dom = puts;
    fails = g_fail;
    check(run(kept) == 1 && g_draws == 11 && g_fail == fails, "a canvas shown smaller");
    check(g_sum[0] == g_sum[1] && g_sum[0] == g_sum[2] && g_sum[0] == g_sum[4] && g_sum[0] != g_sum[3], "it stays the same, also after scrolling");
    check(g_sum[5] != g_sum[0] && g_sum[5] == g_sum[6] && g_sum[5] == g_sum[7], "it changes at once");
    check(g_sum[8] == g_sum[0] && g_sum[9] == g_sum[0] && g_sum[10] == g_sum[3], "and back");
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

#define DRAW(left)     { 2, 0, NULL, NULL, NULL, left, 0, NULL }
#define SLIDE(how, n)  { 10, 0, NULL, NULL, NULL, 0, how, n }
#define WIDE "<!doctype html><title>Wide</title><body style='margin:0;font:16px/20px monospace'><p style='margin:0'>Some text at the left edge, and more</p>" \
    "<div id=a style='overflow-x:auto;width:300px'><div style='width:600px;height:40px;background:#fcc'><a href=/in style='margin-left:500px'>in</a></div></div>" \
    "<div style='width:500px;height:20px;background:#cfc'><a href=/far style='margin-left:440px'>far</a></div>" \
    "<div style='overflow:hidden;width:200px'><div style='width:900px;height:20px'>hidden</div></div><div style='height:600px'></div>"
    snprintf(g_html, sizeof g_html, "%s", WIDE);
    static const step_t wide[] = { { 1, 0, "@html", NULL, NULL }, DRAW(0), DRAW(180), { 0 } };
    check(run(wide) == 1 && g_wide == 500 && g_slides == 1, "a page wider than the screen, with one box to move");
    check(moved_by(0, 1, 180, 140) && !moved_by(0, 1, 0, 320), "painted from another column on it is the same page");
    check(link_x("/far") == 440 && link_x("/in") == -1, "a link outside of its box is not in sight");
    static const step_t slides[] = { { 1, 0, "@html", NULL, NULL }, DRAW(0), SLIDE(0, 0), SLIDE(1, 0), SLIDE(1, 0), SLIDE(1, 0), SLIDE(1, 0), SLIDE(1, 0), DRAW(0),
        { 5, 0, NULL, NULL, NULL }, DRAW(0), SLIDE(0, 0), SLIDE(0, 0), SLIDE(0, 0), SLIDE(0, 0), SLIDE(0, 0), DRAW(0), { 0 } };
    g_nslid = 0;
    check(run(slides) == 1 && g_nslid == 11 && !memcmp(g_slid, (int[]){ 0, 1, 1, 1, 1, 0, 1, 1, 1, 1, 0 }, 11 * sizeof(int)), "a box moves to its end and back");
    check(g_sum[1] != g_sum[0] && g_sum[2] == g_sum[1] && g_sum[3] == g_sum[0], "it stays there over a layout, and comes back to the same picture");
    static const step_t shown[] = { { 1, 0, "@html", NULL, NULL }, SLIDE(2, "/in"), DRAW(0), { 0 } };
    check(run(shown) == 1 && link_x("/in") > 100 && link_x("/in") < 290 && link_x("/far") == 440, "a chosen link comes into sight in its box");
    /* a line that belongs to the box itself */
    snprintf(g_html, sizeof g_html, "%s", "<!doctype html><body style='margin:0;font:16px/20px monospace'><pre style='overflow-x:auto;width:300px;margin:0'>A line of code that is much wider than its box and goes on to "
             "<a id=in href=/in>in</a></pre>");
    static const dom_t in_line[] = { { { 21, 0, 292, 5 }, 0, 0, ANY, NULL, 1 }, { { 0, R(1) }, 0, 0, 0, "1 a", -1 }, { { 21, 0, 200, 5 }, 0, 0, ANY, NULL, 1 }, { { 0, R(1) }, 0, 0, 0, "1 pre", -1 } };
    static const step_t line[] = { { 1, 0, "@html", NULL, NULL }, SLIDE(2, "/in"), SLIDE(2, "/in"), DRAW(0), { 6, 0, NULL, NULL, NULL }, { 6, 1, NULL, NULL, NULL },
        { 6, 2, NULL, NULL, NULL }, { 6, 3, NULL, NULL, NULL }, { 0 } };
    g_dom = in_line;
    fails = g_fail;
    check(run(line) == 1 && link_x("/in") > 200 && link_x("/in") < 300 && g_fail == fails, "a link in a line of the box itself, also under the pointer");
    snprintf(g_html, sizeof g_html, "<!doctype html><body style='overflow-x:hidden'><div style='width:900px'>x</div><div dir=rtl style='overflow-x:scroll'><div style='width:600px;height:30px'>x</div></div>");
    static const step_t rtl[] = { { 1, 0, "@html", NULL, NULL }, SLIDE(1, 0), SLIDE(0, 0), SLIDE(1, 0), { 0 } };
    g_nslid = 0;
    check(run(rtl) == 1 && g_wide == 320 && g_slides == 1, "a page that hides what is beside it");
    check(!g_slid[0] && g_slid[1] && g_slid[2], "a box that runs to the left");

    again_tests();

    static const step_t trap[] = { { 1, 0, "index.html", NULL, NULL }, { 99, 0, NULL, NULL, NULL }, { 0 } };
    int r = run(trap);
    printf("     trap: returned %d, code %d, \"%s\"\n", r, blood_last_trap_code(), blood_last_trap_msg() ? blood_last_trap_msg() : "");
    check(r == 0 && blood_last_trap_code() != 0, "a trap comes back as 0 with a reason");
    check(run(page) == 1 && g_draws == 3, "a new session works after it");
    blood_thread_leave();
    printf("%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail != 0;
}
