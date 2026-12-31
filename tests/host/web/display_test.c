/* What pages look like (docs/modules/web.md, "Tests"): pairs of pages, one with a feature and one made of plain boxes,
 * that must have the same pixels; then pages that mean harm, made by hand and by a random generator with a fixed seed.
 * The kernel gives the CPU away in the renderer's allocations only: the longest way between them counts.
 * usage: display_test [OUT_PREFIX] [ROUNDS] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "czweb_lib.h"

unsigned char *web_font(int which, size_t *len);
void *cz_malloc(size_t n) { return malloc(n); }
void *cz_realloc(void *p, size_t n) { return realloc(p, n); }
void cz_free(void *p) { free(p); }
int cz_away(int (*fn)(void *), void *arg, size_t stack) { (void)stack; return fn(arg); }
void cz_breathe(void) { }

#define W 320
#define H 147
#define PX (W * H * 4)

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* As lib/web/posix.c: a look at the clock at every 32nd allocation, and at large ones. */
static double g_last, g_longest;
static unsigned g_allocs;
static void tick(size_t n)
{
    if (++g_allocs & 31 && n < 65536) return;
    double t = now();
    if (t - g_last > g_longest) g_longest = t - g_last;
    g_last = t;
}
void *__real_malloc(size_t n);
void *__real_calloc(size_t a, size_t b);
void *__real_realloc(void *p, size_t n);
int __real_posix_memalign(void **p, size_t a, size_t n);
void *__wrap_malloc(size_t n) { tick(n); return __real_malloc(n); }
void *__wrap_calloc(size_t a, size_t b) { tick(a * b); return __real_calloc(a, b); }
void *__wrap_realloc(void *p, size_t n) { tick(n); return __real_realloc(p, n); }
int __wrap_posix_memalign(void **p, size_t a, size_t n) { tick(n); return __real_posix_memalign(p, a, n); }

typedef struct { const char *name; const char *data; size_t len; } file_t;
static const char *g_out;
static const char *g_page;
static size_t g_npage;
static file_t g_file[12];
static int g_nfile, g_step, g_fail, g_nload;
static char *g_body;
static unsigned char g_px[PX];
static const char *g_shot, *g_mode = "2";
static int g_fonts, g_again;     /* draws of an unchanged page that differ */

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    g_fail += !ok;
}

int32_t czweb_next(uint32_t *arg, size_t n)
{
    static const int ops[] = { 1, 2, 3, 8, 2, 2, 2, 0 };    /* open, draw, pictures, fonts, draw three times */
    (void)n;
    arg[0] = arg[1] = 0;
    return ops[g_step++];
}

static int64_t give(const char *p, size_t n)
{
    g_body = __real_malloc(n + 1);
    memcpy(g_body, p, n);
    return (int64_t)n;
}

int64_t czweb_load(uint32_t kind, const uint8_t *url, size_t n)
{
    char u[256];
    snprintf(u, sizeof u, "%.*s", (int)n, (const char *)url);
    g_nload++;
    if (kind == 0) return give(g_page, g_npage);
    if (kind == 3) {
        size_t len = 0;
        if (!strcmp(u, "card")) return -1;
        g_body = (char *)web_font(!n ? 2 : !strcmp(u, "bold"), &len);
        return g_body ? (int64_t)len : -1;
    }
    for (int i = 0; i < g_nfile; i++)
        if (!strncmp(u, "http://site.test/", 17) && !strcmp(u + 17, g_file[i].name)) return give(g_file[i].data, g_file[i].len);
    return -1;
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
    const char *t = what == 0 ? "http://site.test/page.html" : what == 1 ? "utf-8" : what == 4 ? "1" : what == 5 ? g_mode : "";
    size_t l = strlen(t);
    memcpy(out, t, l < n ? l : n);
    return (int32_t)l;
}

int32_t czweb_page(int32_t height, int32_t at, const uint8_t *title, size_t n) { (void)height; (void)at; (void)title; (void)n; return 0; }
int32_t czweb_link(uint32_t id, uint32_t info, int32_t x, int32_t y, int32_t w, int32_t h, const uint8_t *url, size_t n)
{ (void)id; (void)info; (void)x; (void)y; (void)w; (void)h; (void)url; (void)n; return 0; }
int32_t czweb_rest(void) { return 0; }
int32_t czweb_wide(int32_t w, int32_t slides) { (void)w; (void)slides; return 0; }
int32_t czweb_slid(int32_t yes) { (void)yes; return 0; }
int32_t czweb_arrived(int32_t n) { (void)n; return 0; }
int32_t czweb_fonts(uint32_t n) { g_fonts = (int)n; return 0; }
int32_t czweb_want(uint32_t kind, const uint8_t *url, size_t n) { (void)kind; (void)url; (void)n; return 0; }
int32_t czweb_word(uint32_t which, uint8_t *out, size_t n) { (void)which; memset(out, 0, n); return 0; }
int32_t czweb_answer(int32_t rc, const uint8_t *text, size_t n) { (void)rc; (void)text; (void)n; return 0; }

int32_t czweb_pixels(const uint8_t *px, size_t n)
{
    if (n == PX && g_step > 5) g_again += memcmp(g_px, px, n) != 0;
    if (n == PX) memcpy(g_px, px, n);
    if (g_out && g_shot && g_step == 5) {
        char path[512];
        snprintf(path, sizeof path, "%s%s.ppm", g_out, g_shot);
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6 %d %d 255\n", W, H);
            for (size_t i = 0; i + 3 < n; i += 4) fwrite(px + i, 1, 3, f);
            fclose(f);
        }
    }
    return 0;
}

/* 1, or 0 after a trap */
static int show(const char *html, size_t n)
{
    g_page = html;
    g_npage = n;
    g_step = g_nload = 0;
    g_longest = 0;
    g_last = now();
    int ok = czweb_session(W, H, 1.0f) == 1;
    double t = now();
    if (t - g_last > g_longest) g_longest = t - g_last;
    return ok;
}

static void file(const char *name, const char *data) { g_file[g_nfile++] = (file_t){ name, data, strlen(data) }; }

/* ---- pairs ---- */
#define SVG "<svg xmlns='http://www.w3.org/2000/svg' "
static const struct { const char *name, *with, *plain; } pairs[] = {
    { "imports", "<style>@import 'a.css'; p{height:9px}</style><p><p class=b><p class=c>",
      "<style>p{height:9px;margin:4px;background:#080}.b{background:#00f}.c{background:#f00}</style><p><p class=b><p class=c>" },
    { "media", "<style media=print>p{display:none}</style><style media='(max-width:400px)'>p{margin:3px;background:red;height:20px}</style><p>",
      "<style>p{margin:3px;background:red;height:20px}</style><p>" },
    { "background", "<style>body{margin:0}div{width:100px;height:60px;background:url(dot.svg) 20px 10px/10px 10px no-repeat,url(dot.svg) right bottom/20px 30px no-repeat,#ff0}</style><div></div>",
      "<style>body{margin:0}div{position:absolute;background:#00f}</style><div style='width:100px;height:60px;background:#ff0'></div>"
      "<div style='left:20px;top:10px;width:10px;height:10px'></div><div style='left:80px;top:30px;width:20px;height:30px'></div>" },
    { "repeat", "<style>body{margin:0}div{width:60px;height:10px;background:url(half.svg) repeat-x}</style><div></div>",
      "<style>body{margin:0}div{position:absolute;background:#0a0;width:10px;height:10px;top:0}</style><div></div><div style='left:20px'></div><div style='left:40px'></div>" },
    { "mask", "<style>body{margin:0}div{width:40px;height:20px;background:#a0a;-webkit-mask:url(half.svg) no-repeat;mask:url(half.svg) no-repeat}</style><div></div>",
      "<style>body{margin:0}div{width:10px;height:10px;background:#a0a}</style><div></div>" },
    { "inline svg", "<body style='margin:0;color:#0a0'>" SVG "width=100 height=60 viewBox='0 0 200 120' style='display:block'><defs><g id=g><rect width=20 height=20 /></g></defs>"
      "<use href='#g' x=20 y=20 fill=red /><g transform='translate(100 0)' fill=currentColor><rect width=100 height=40 /></g><rect x=100 y=60 width=40 height=40 fill=none stroke=blue stroke-width=4 /></svg>",
      "<style>body{margin:0}div{position:absolute}</style><div style='left:10px;top:10px;width:10px;height:10px;background:red'></div><div style='left:50px;top:0;width:50px;height:20px;background:#0a0'></div>"
      "<div style='left:49px;top:29px;width:18px;height:18px;border:2px solid blue'></div>" },
    { "fonts", "<style>@media screen{@font-face{font-family:'My \\46 ont';src:url(none.eot),url(bad.ttf),url(bold.ttf) format('truetype')}}@media print{@font-face{font-family:Other;src:url(bold.ttf)}}"
      "@font-face{font-family:R;src:url(bold.ttf);unicode-range:U+41-5a,u+6?}</style><p style='font-family:my font'>Text in it<p style='font-family:Other'>not<p style='font-family:R'>ABCabcxyz",
      "<p style='font-weight:bold'>Text in it<p>not<p><b>ABCabc</b>xyz" },
    { "sprites", "<style>body{margin:0;color:#080}svg{display:block}</style><svg width=30 height=20><use href='icons.svg#a'/></svg><svg width=10 height=10><use xlink:href='icons.svg#b'/></svg><svg><use href='icons.svg#none'/></svg>",
      "<style>body{margin:0}div{background:#080;width:30px;height:20px}</style><div></div><div style='width:10px;height:10px;background:#00f'></div>" },
    { "tiles smaller than a pixel", "<style>body{margin:0}div{width:60px;height:20px;background:url(speck.svg)}</style><div></div><div style='background-size:.3px 7px'></div>",
      "<style>body{margin:0}div{width:60px;height:40px;background:#0a0}</style><div></div>" },
    { "aspect ratio", "<style>body{margin:0}img{display:block}</style><img src=meet.svg width=40 height=20><img src=slice.svg width=40 height=20><img src=none.svg width=40 height=20>",
      "<style>body{margin:0}div{position:absolute;background:#00f}</style><div style='left:10px;top:0;width:20px;height:20px'></div><div style='top:20px;width:40px;height:40px'></div>" },
    { "content", "<style>body{margin:0;font-size:0}b:before{content:url(dot.svg) url(half.svg)}</style><b></b>",
      "<style>body{margin:0}div{position:absolute}</style><div style='width:10px;height:10px;background:#00f'></div><div style='left:10px;width:10px;height:10px;background:#0a0'></div>" },
};

static void looks(void)
{
    static unsigned char a[PX], blank[PX];
    char what[120], shot[80];
    file("a.css", "@import 'in/b.css'; @import 'print.css' print; .c{background:#f00}");
    file("in/b.css", "@import '../c.css'; @import '../a.css'; p{background:#080} .b{background:#00f}");
    file("c.css", "p{margin:4px;background:#ccc}");
    file("print.css", "p{display:none}");
    file("dot.svg", SVG "width='10' height='10' viewBox='0 0 1 1' preserveAspectRatio='none'><rect width='1' height='1' fill='#00f'/></svg>");
    file("half.svg", "<?xml version='1.0'?>" SVG "width='20' height='10'><rect width='10' height='10' fill='#0a0'/></svg>");
    file("speck.svg", SVG "width='.01' height='.01'><rect width='9' height='9' fill='#0a0'/></svg>");
    file("icons.svg", SVG "><symbol id='a' viewBox='0 0 3 2'><path d='M0 0h3v2H0z' fill='currentColor'/></symbol><symbol id='b' viewBox='0 0 1 1'><rect width='1' height='1' fill='#00f'/></symbol></svg>");
    size_t nbold;
    char *bold = (char *)web_font(1, &nbold);
    file("bad.ttf", "this is no font, whatever its name says it is");
    g_file[g_nfile++] = (file_t){ "bold.ttf", bold, nbold };
    show("<body>", 6);
    memcpy(blank, g_px, PX);
    for (size_t i = 0; i < sizeof pairs / sizeof *pairs; i++) {
        if (!strcmp(pairs[i].name, "aspect ratio")) {
            g_nfile = 0;
            file("meet.svg", SVG "viewBox='0 0 10 10'><rect width='10' height='10' fill='#00f'/></svg>");
            file("slice.svg", SVG "viewBox='0 0 10 10' preserveAspectRatio='xMidYMid slice'><rect width='10' height='10' fill='#00f'/></svg>");
            file("none.svg", SVG "viewBox='0 0 10 10' preserveAspectRatio='none'><rect width='10' height='10' fill='#00f'/></svg>");
        } else if (!strcmp(pairs[i].name, "content")) {
            g_nfile = 0;
            file("dot.svg", SVG "width='10' height='10'><rect width='10' height='10' fill='#00f'/></svg>");
            file("half.svg", SVG "width='20' height='10'><rect width='10' height='10' fill='#0a0'/></svg>");
        }
        snprintf(shot, sizeof shot, "look-%zu-with", i);
        g_shot = shot;
        int ok = show(pairs[i].with, strlen(pairs[i].with));
        memcpy(a, g_px, PX);
        shot[strlen(shot) - 4] = 0;
        strcat(shot, "plain");
        ok &= show(pairs[i].plain, strlen(pairs[i].plain));
        int differ = 0;
        for (int k = 0; k < W * H; k++) differ += memcmp(a + k * 4, g_px + k * 4, 4) != 0;
        snprintf(what, sizeof what, "looks like plain boxes: %s (%d pixels differ)", pairs[i].name, differ);
        check(ok && !differ && memcmp(a, blank, PX), what);
    }
    check(!g_again, "drawn again, the pages stay the same");
    g_shot = NULL;
    g_nfile = 0;
    /* what the setting says */
    static const char face[] = "<style>@font-face{font-family:F;src:url(bold.ttf)}@font-face{font-family:Icons;src:url(bold.ttf)}</style><p style='font-family:F'>Letters", icons[] =
        "<style>@font-face{font-family:F;src:url(bold.ttf)}@font-face{font-family:'My Icons';src:url(bold.ttf)}</style><p style='font-family:My Icons'>Letters";
    static const char plain[] = "<p>Letters", heavy[] = "<p><b>Letters</b>";
    g_file[g_nfile++] = (file_t){ "bold.ttf", bold, nbold };
    for (int i = 0; i < 5; i++) {
        static const struct { const char *mode, *page, *like, *what; } t[] = {
            { "2", face, heavy, "all fonts" }, { "1", face, plain, "icon fonts only: not for letters" }, { "1", icons, heavy, "icon fonts only: by its name" },
            { "0", icons, plain, "no fonts" }, { "", face, plain, "no answer" } };
        g_mode = t[i].mode;
        show(t[i].page, strlen(t[i].page));
        memcpy(a, g_px, PX);
        show(t[i].like, strlen(t[i].like));
        check(!memcmp(a, g_px, PX), t[i].what);
    }
    g_mode = "2";
    g_nfile = 0;
    free(bold);
}

/* ---- pages that mean harm ---- */
typedef struct { char *p; size_t n, cap; } buf_t;
static void put(buf_t *b, const char *s)
{
    size_t l = strlen(s);
    if (b->n + l + 1 > b->cap) b->p = __real_realloc(b->p, b->cap = (b->n + l + 1) * 2);
    memcpy(b->p + b->n, s, l + 1);
    b->n += l;
}

#define SLOW 0.25            /* s on this PC; the device is about 25 times slower and gives up after 10 s */
static double g_worst;
static void harm(const char *name, buf_t *b)
{
    char what[160];
    double t = now();
    int ok = show(b->p, b->n);
    snprintf(what, sizeof what, "%s: %.2f s, %.3f s without an allocation%s", name, now() - t, g_longest, ok ? "" : ", a trap");
    check(g_longest < SLOW && now() - t < 20, what);
    if (g_longest > g_worst) g_worst = g_longest;
    free(b->p);
    *b = (buf_t){ 0 };
}

static void bombs(void)
{
    buf_t b = { 0 };
    char s[256];
    put(&b, SVG "width=300 height=140><defs><g id=a0><path d='M0 0h300v140h-300z'/></g>");
    for (int i = 1; i < 12; i++) {
        snprintf(s, sizeof s, "<g id=a%d>", i);
        put(&b, s);
        for (int k = 0; k < 10; k++) snprintf(s, sizeof s, "<use href='#a%d'/>", i - 1), put(&b, s);
        put(&b, "</g>");
    }
    put(&b, "</defs><use href='#a11'/></svg>");
    harm("SVG that uses itself 10^11 times", &b);
    put(&b, SVG "width=300 height=140>");
    for (int i = 0; i < 15000; i++) put(&b, "<desc/>");
    put(&b, "<g id=a><path d='M0 0h1v1z'/></g><g id=b>");
    for (int i = 0; i < 300; i++) put(&b, "<use href='#a'/>");
    put(&b, "</g>");
    for (int i = 0; i < 400; i++) put(&b, "<use href='#b'/>");
    harm("120000 uses in a long file", &b);
    put(&b, SVG "width=300 height=140><path d='M0 0L1e6 1e6L0 1e5' stroke=red fill=none stroke-width=1 stroke-dasharray='.0001 .0001'/><circle r=1e7 stroke=red stroke-dasharray='.001'/></svg>");
    harm("dashes", &b);
    put(&b, SVG "width=300 height=140><pattern id=p width=.001 height=.001 patternUnits=userSpaceOnUse><rect width=1 height=1 /></pattern><rect width=300 height=140 fill='url(#p)'/></svg>");
    harm("a tiny pattern", &b);
    put(&b, SVG "width=300 height=140><filter id=f x=-100 y=-100 width=300 height=300><feGaussianBlur stdDeviation=99999 /><feMorphology operator=dilate radius=5000 />"
            "<feTurbulence numOctaves=99999 baseFrequency=.5 /><feConvolveMatrix order=99 /></filter><g filter='url(#f)'><rect width=300 height=140 /></g></svg>");
    harm("filters", &b);
    put(&b, SVG "width=300 height=140>");
    for (int i = 0; i < 20000; i++) put(&b, "<g opacity=.9>");
    put(&b, "<rect width=300 height=140 />");
    harm("deep groups", &b);
    put(&b, SVG "width=1e9 height=1e9 viewBox='0 0 1e-9 1e-9'><rect width=1e30 height=1e30 stroke=red stroke-width=1e30 /><circle r=1e30 /><path d='M1e38 1e38L-1e38 NaN 1e999 -1e999A0 1e30 1e30 1 1 3 3'/></svg>");
    harm("huge numbers", &b);
    put(&b, SVG "width=300 height=140><path stroke=red stroke-linejoin=round stroke-width=30 d='M0 0");
    for (int i = 0; i < 120000; i++) snprintf(s, sizeof s, "L%d %d", i * 7919 % 300, i * 104729 % 140), put(&b, s);
    put(&b, "'/></svg>");
    harm("a path of 120000 lines", &b);
    put(&b, "<style>div{width:300px;height:140px;background:");
    for (int i = 0; i < 400; i++) put(&b, i ? ",radial-gradient(red,transparent)" : "radial-gradient(red,transparent)");
    put(&b, "}p{background:url(\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='.01' height='.01'%3E%3Crect width='1' height='1'/%3E%3C/svg%3E\");height:140px}</style><div></div>");
    harm("400 layers", &b);
    put(&b, "<style>p{background:url(\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='.01' height='.01'%3E%3Crect width='1' height='1'/%3E%3C/svg%3E\");height:140px;margin:0}</style><p>");
    harm("tiles of a hundredth of a pixel", &b);
    put(&b, "<style>p{height:140px;margin:0;background:");
    for (int i = 0; i < 30; i++) snprintf(s, sizeof s, "%surl(\"data:image/svg+xml,%%3Csvg xmlns='http://www.w3.org/2000/svg' width='.0%d' height='.01'%%3E%%3Crect width='1' height='1'/%%3E%%3C/svg%%3E\")", i ? "," : "", i + 1), put(&b, s);
    put(&b, "}</style><p>");
    harm("30 layers of them", &b);
    static const char *const same[] = { ".01", "1", "1.37", "3" };
    for (int k = 0; k < 4; k++) {
        put(&b, "<style>p{height:140px;margin:0;background:");
        for (int i = 0; i < 30; i++) snprintf(s, sizeof s, "%surl(\"data:image/svg+xml,%%3Csvg xmlns='http://www.w3.org/2000/svg' width='%s' height='%s'%%3E%%3Crect width='1' height='1'/%%3E%%3C/svg%%3E\")", i ? "," : "", same[k], same[k]), put(&b, s);
        put(&b, "}</style><p>");
        snprintf(s, sizeof s, "30 layers of one tile of %s pixels", same[k]);
        harm(s, &b);
    }
    put(&b, SVG "width=300 height=140>");
    for (int i = 0; i < 30000; i++) put(&b, "<circle cx=150 cy=70 r=300 stroke=red stroke-width=99 fill-opacity=.5 />");
    put(&b, "</svg>");
    harm("30000 large circles", &b);
    for (int i = 0; i < 8; i++) {
        static char name[8][16], text[8][256];
        snprintf(name[i], 16, "%d.css", i);
        snprintf(text[i], 256, "@import '%d.css';@import '%d.css' layer;@import '%d.css' layer(a.b);@import '%d.css' print;p{color:red}", (i + 1) % 8, (i + 2) % 8, (i + 3) % 8, (i + 4) % 8);
        file(name[i], text[i]);
    }
    put(&b, "<link rel=stylesheet href=0.css><link rel=stylesheet href=1.css><p>x");
    harm("sheets that import each other", &b);
    check(g_nload <= 20, "each of them is asked for once");
    g_nfile = 0;
    put(&b, "<style>");
    for (int i = 0; i < 5000; i++) snprintf(s, sizeof s, "@import 'x%d.css';", i), put(&b, s);
    put(&b, "</style>");
    harm("5000 imports", &b);
    check(g_nload < 60, "the number of sheets has a limit");
}

static unsigned g_seed = 20261;
static unsigned rnd(unsigned n)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed % n;
}

static const char *const seeds[] = {
    SVG "width='300' height='140' viewBox='0 0 100 50' preserveAspectRatio='xMinYMax slice'><defs><linearGradient id='g' x1='0' x2='1' gradientTransform='rotate(30)' spreadMethod='reflect'><stop offset='0' stop-color='red'/>"
    "<stop offset='.5' stop-color='#0f08'/></linearGradient><radialGradient id='r' href='#g' cx='.5' fx='.1' r='.9'/><symbol id='s' viewBox='0 0 9 9'><path d='M1 1h7v7zq3 3 1 2t4 4s1 2 3 4a5 6 30 1 0 3 3'/></symbol>"
    "<clipPath id='c'><circle cx='20' cy='20' r='15'/></clipPath><mask id='m'><rect width='50' height='50' fill='#fff'/></mask><marker id='k' markerWidth='4' markerHeight='4' orient='auto'><rect width='4' height='4'/></marker>"
    "<pattern id='p' width='5' height='5' patternUnits='userSpaceOnUse'><circle r='3'/></pattern><filter id='f'><feGaussianBlur stdDeviation='2'/><feOffset dx='3' dy='3'/><feColorMatrix type='saturate' values='.3'/></filter></defs>"
    "<rect width='30' height='20' rx='4' fill='url(#g)' stroke='url(#r)' stroke-width='3' stroke-dasharray='3 1 2' stroke-linecap='round'/><use href='#s' x='30' y='3' width='20' height='20' clip-path='url(#c)'/>"
    "<g transform='matrix(1 .2 .1 1 3 4) skewX(10)' opacity='.6' mask='url(#m)' filter='url(#f)'><ellipse cx='40' cy='20' rx='10' ry='5' fill='url(#p)'/></g><polyline points='1,1 50,40 90,3' marker-mid='url(#k)' fill='none' stroke='blue'/>"
    "<text x='10' y='40' font-size='8' text-anchor='middle'>Text<tspan dx='3'>more</tspan></text><style>.a{fill:red}</style><foreignObject width='20' height='20'><p>html</p></foreignObject></svg>",
    "<style>@charset 'utf-8';@layer a,b;@import url(x.css) layer(a.b) supports(display:grid) screen and (min-width:10px);@import 'y.css' supports(not (color:red));@media (min-width:1px){@supports (display:flex){p{color:red;"
    "background:url(\"data:image/svg+xml;base64,PHN2ZyB4bWxucz0iaHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmciIHdpZHRoPSI3IiBoZWlnaHQ9IjUiLz4=\") 10% calc(1px + 2em)/cover repeat space,linear-gradient(45deg,red 10%,blue 20px),"
    "conic-gradient(from 3deg at 10% 20%,red,blue)}}}p::before{content:url(a.svg) 'x' counter(n) attr(id);mask:radial-gradient(circle,#000,transparent)}@layer a.b{li{list-style-image:url(a.svg)}}"
    "div{display:grid;grid-template:1fr 2fr/repeat(3,minmax(10px,1fr));gap:3px}</style><p id=x>text<div><li>a<li>b<li>c</div>",
};

static void fuzz(int rounds)
{
    static const char *const nasty[] = { "1e30", "-1", "0", "NaN", "65536", "999999999999", "%", "url(#a", "'", "\"", ">", "<", "/*", "}", "{", "(", ")", "\\", "@import 'x.css';", "<use href='#s'/>", "e-40", "\xff", "\xf0\x9f" };
    int traps = 0, total = 0;
    double t0 = now(), longest = 0, slowest = 0;
    file("x.css", "@import 'y.css';p{color:blue}");
    file("y.css", "@import 'x.css' layer;p{margin:1px}");
    file("a.svg", seeds[0]);
    for (int kind = 0; kind < 2; kind++)
        for (int i = 0; i < rounds && now() - t0 < 60 * (kind + 1); i++, total++) {
            size_t n = strlen(seeds[kind]), cap = n * 4 + 4096;
            char *p = __real_malloc(cap);
            memcpy(p, seeds[kind], n);
            for (unsigned k = 1 + rnd(6); k; k--) {
                size_t at = rnd((unsigned)n), l = 1 + rnd(60);
                if (at + l > n) l = n - at;
                switch (rnd(4)) {
                case 0: p[at] = (char)rnd(256); break;
                case 1: memmove(p + at, p + at + l, n - at - l); n -= l; break;
                case 2:                               /* a part again */
                    if (n + l < cap) { memmove(p + at + l, p + at, n - at); n += l; }
                    break;
                default: {
                    const char *s = nasty[rnd(sizeof nasty / sizeof *nasty)];
                    size_t sl = strlen(s);
                    while (at < n && (p[at] < '0' || p[at] > '9')) at++;      /* mostly instead of a number */
                    if (n + sl < cap) { memmove(p + at + sl, p + at, n - at); memcpy(p + at, s, sl); n += sl; }
                } }
            }
            double t = now();
            if (!show(p, n)) {
                traps++;
                printf("     round %d of %d: %s\n", i, kind, blood_last_trap_msg() ? blood_last_trap_msg() : "?");
            }
            t = now() - t;
            if (t > slowest) slowest = t;
            if (g_longest > longest) longest = g_longest;
            free(p);
        }
    g_nfile = 0;
    char what[160];
    snprintf(what, sizeof what, "%d random pages: %d traps, slowest %.2f s, at most %.3f s without an allocation", total, traps, slowest, longest);
    check(!traps && longest < SLOW && total == 2 * rounds, what);
}

/* A font in a WOFF file, its tables as they are. */
static unsigned rd(const unsigned char *p, int n) { unsigned v = 0; while (n--) v = v << 8 | *p++; return v; }
static void wr(unsigned char *p, unsigned v) { for (int i = 3; i >= 0; i--, v >>= 8) p[i] = (unsigned char)v; }
static size_t woff(const unsigned char *f, size_t n, unsigned char *out)
{
    unsigned nt = rd(f + 4, 2);
    size_t at = 44 + 20 * nt;
    memset(out, 0, at);
    memcpy(out, "wOFF", 4);
    memcpy(out + 4, f, 4);
    memcpy(out + 12, f + 4, 2);
    wr(out + 16, (unsigned)n);
    for (unsigned i = 0; i < nt; i++) {
        const unsigned char *t = f + 12 + 16 * i;
        unsigned char *e = out + 44 + 20 * i;
        unsigned len = rd(t + 12, 4);
        memcpy(e, t, 4);
        wr(e + 4, (unsigned)at);
        wr(e + 8, len);
        wr(e + 12, len);
        memcpy(e + 16, t + 4, 4);
        memcpy(out + at, f + rd(t + 8, 4), len);
        at += (len + 3) & ~3u;
    }
    wr(out + 8, (unsigned)at);
    return at;
}

static void fuzz_fonts(int rounds)
{
    static const char page[] = "<style>@font-face{font-family:F;src:url(f)}p{font-family:F}</style><p>Letters, 0123 <p style='font-size:40px'>fi\u0301 &#xe000;<b><i>x";
    size_t len, wn;
    unsigned char *font = web_font(0, &len), *w = __real_calloc(1, len + 4096), *p = __real_malloc(len + 4096);
    wn = woff(font, len, w);
    int traps = 0, changed = 0;
    double longest = 0, slowest = 0, t0 = now();
    static unsigned char plain[PX];
    show("<p>Letters, 0123 <p style='font-size:40px'>fi\u0301 &#xe000;<b><i>x", 66);
    memcpy(plain, g_px, PX);
    g_nfile = 0;
    int i = 0;
    for (; i < rounds && now() - t0 < 60; i++) {
        size_t n = i & 1 ? wn : len;
        memcpy(p, i & 1 ? w : font, n);
        for (unsigned k = 1 + rnd(8); k && i > 1; k--) {
            size_t at = rnd(rnd(2) ? 400 : (unsigned)n);          /* the directory gets its share */
            static const unsigned char v[] = { 0, 1, 0x7f, 0x80, 0xff };
            if (rnd(8) == 0) n = 1 + rnd((unsigned)n);
            else p[at] = rnd(2) ? v[rnd(sizeof v)] : (unsigned char)rnd(256);
        }
        g_file[0] = (file_t){ "f", (char *)p, n };
        g_nfile = 1;
        double t = now();
        if (!show(page, sizeof page - 1)) {
            traps++;
            printf("     font %d: %s\n", i, blood_last_trap_msg() ? blood_last_trap_msg() : "?");
        }
        t = now() - t;
        if (t > slowest) slowest = t;
        if (g_longest > longest) longest = g_longest;
        changed += memcmp(g_px, plain, PX) != 0;
        if (i < 2 && !g_nload) traps++;
    }
    g_nfile = 0;
    free(p);
    free(w);
    free(font);
    char what[160];
    snprintf(what, sizeof what, "%d damaged fonts, %d of them used: %d traps, slowest %.2f s, at most %.3f s without an allocation", i, changed, traps, slowest, longest);
    check(!traps && longest < SLOW && i == rounds && changed > rounds / 10, what);
}

int main(int argc, char **argv)
{
    g_out = argc > 1 && argv[1][0] ? argv[1] : NULL;
    setvbuf(stdout, NULL, _IOLBF, 0);
    blood_thread_enter();
    looks();
    bombs();
    fuzz(argc > 2 ? atoi(argv[2]) : 300);
    fuzz_fonts(argc > 2 ? atoi(argv[2]) : 600);
    blood_thread_leave();
    printf("%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail != 0;
}
