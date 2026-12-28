/* Host tests: services/player/m3u.c (.m3u / .m3u8 parsing and path resolution). */
#include <stdio.h>
#include <string.h>
#include "../../../services/player/m3u.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const char *const files[] = {
    "/sd/music/a.mp3", "/sd/music/Album/01 x.flac", "/sd/music/Album/02 y.flac", "/sd/other/z.ogg",
    "/sd/music/ü ñ.mp3", "/sd/music/Artist/Album/03 z.mp3", "/sd/music/b c.mp3",
};
static bool exists(void *ctx, const char *p)
{
    (void)ctx;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        if (!strcmp(files[i], p))
            return true;
    return false;
}

typedef struct { char got[16][256]; char title[16][96]; int n; int skipped; } res_t;
static int entry(void *ctx, const char *p, const char *t)
{
    res_t *r = ctx;
    if (r->n < 16) {
        snprintf(r->got[r->n], 256, "%s", p);
        snprintf(r->title[r->n], 96, "%s", t);
    }
    r->n++;
    return 0;
}
static void skipped(void *ctx, const char *line) { (void)line; ((res_t *)ctx)->skipped++; }

static int parse(const char *text, const char *dir, res_t *r)
{
    memset(r, 0, sizeof(*r));
    m3u_cb_t cb = { .ctx = r, .exists = exists, .entry = entry, .skipped = skipped };
    return czp_m3u_parse(text, strlen(text), dir, &cb);
}

int main(void)
{
    res_t r;
    /* BOM, CRLF, comments, EXTINF titles, relative paths, blank lines */
    int n = parse("\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:123,Artist - Song\r\na.mp3\r\n\r\n  Album/01 x.flac  \r\n"
                  "# comment\r\nAlbum\\02 y.flac\r\n../other/z.ogg\r\nmissing.mp3\r\nhttp://example.com/s.mp3\r\n",
                  "/sd/music", &r);
    CHECK(n == 4, "n=%d", n);
    CHECK(!strcmp(r.got[0], "/sd/music/a.mp3"), "%s", r.got[0]);
    CHECK(!strcmp(r.title[0], "Artist - Song"), "%s", r.title[0]);
    CHECK(!strcmp(r.got[1], "/sd/music/Album/01 x.flac"), "%s", r.got[1]);
    CHECK(r.title[1][0] == 0, "title after use: %s", r.title[1]);
    CHECK(!strcmp(r.got[2], "/sd/music/Album/02 y.flac"), "%s", r.got[2]);
    CHECK(!strcmp(r.got[3], "/sd/other/z.ogg"), "%s", r.got[3]);
    CHECK(r.skipped == 2, "skipped=%d", r.skipped);

    /* absolute: as is, under /sd (the card seen from a PC), drive letters, file:// URLs */
    n = parse("/sd/music/a.mp3\n/music/Album/01 x.flac\nC:\\music\\b c.mp3\nfile:///sd/music/%C3%BC%20%C3%B1.mp3\n"
              "file:///D:/other/z.ogg\nfile://localhost/sd/music/a.mp3\n", "/sd/music", &r);
    CHECK(n == 6, "n=%d", n);
    CHECK(!strcmp(r.got[0], "/sd/music/a.mp3"), "%s", r.got[0]);
    CHECK(!strcmp(r.got[1], "/sd/music/Album/01 x.flac"), "%s", r.got[1]);
    CHECK(!strcmp(r.got[2], "/sd/music/b c.mp3"), "%s", r.got[2]);
    CHECK(!strcmp(r.got[3], "/sd/music/\xC3\xBC \xC3\xB1.mp3"), "%s", r.got[3]);
    CHECK(!strcmp(r.got[4], "/sd/other/z.ogg"), "%s", r.got[4]);
    CHECK(!strcmp(r.got[5], "/sd/music/a.mp3"), "%s", r.got[5]);

    /* a path from another machine: its tail below the playlist's folder */
    n = parse("/Users/me/Music/Artist/Album/03 z.mp3\nC:\\Users\\me\\Music\\a.mp3\n/home/x/nothing/here.mp3\n",
              "/sd/music", &r);
    CHECK(n == 2, "n=%d", n);
    CHECK(!strcmp(r.got[0], "/sd/music/Artist/Album/03 z.mp3"), "%s", r.got[0]);
    CHECK(!strcmp(r.got[1], "/sd/music/a.mp3"), "%s", r.got[1]);

    /* normalisation: ./ ../ // ; .. above the root stays at the root */
    n = parse("./Album//01 x.flac\nAlbum/../a.mp3\n../../../sd/other/z.ogg\n", "/sd/music", &r);
    CHECK(n == 3, "n=%d", n);
    CHECK(!strcmp(r.got[0], "/sd/music/Album/01 x.flac"), "%s", r.got[0]);
    CHECK(!strcmp(r.got[1], "/sd/music/a.mp3"), "%s", r.got[1]);
    CHECK(!strcmp(r.got[2], "/sd/other/z.ogg"), "%s", r.got[2]);

    /* playlist in the root folder; empty and comment-only input */
    n = parse("sd/music/a.mp3", "/", &r);
    CHECK(n == 1 && !strcmp(r.got[0], "/sd/music/a.mp3"), "n=%d %s", n, r.got[0]);
    CHECK(parse("", "/sd", &r) == 0, "empty");
    CHECK(parse("#EXTM3U\n#EXTINF:1,x\n", "/sd", &r) == 0, "comments only");

    /* an over-long line is skipped, the next one still parsed */
    char big[700];
    memset(big, 'x', 600);
    strcpy(big + 600, "\na.mp3\n");
    n = parse(big, "/sd/music", &r);
    CHECK(n == 1 && !strcmp(r.got[0], "/sd/music/a.mp3"), "n=%d", n);

    /* without an exists callback every entry is taken as it resolves */
    memset(&r, 0, sizeof(r));
    m3u_cb_t cb = { .ctx = &r, .entry = entry };
    n = czp_m3u_parse("x/y.mp3\n/abs.mp3\n", 16, "/sd", &cb);
    CHECK(n == 2 && !strcmp(r.got[0], "/sd/x/y.mp3") && !strcmp(r.got[1], "/abs.mp3"), "n=%d %s %s", n, r.got[0], r.got[1]);

    printf("m3u: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
