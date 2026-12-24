/* Host tests for apps/about/ak_util.c */
#include "appkit.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(a, b) do { checks++; if (strcmp((a), (b))) { fails++; \
    printf("FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)

static void test_size(void)
{
    char b[32];
    ak_fmt_size(b, sizeof b, 0); CHECK_STR(b, "0 B");
    ak_fmt_size(b, sizeof b, 1023); CHECK_STR(b, "1023 B");
    ak_fmt_size(b, sizeof b, 1024); CHECK_STR(b, "1.0 KiB");
    ak_fmt_size(b, sizeof b, 1536); CHECK_STR(b, "1.5 KiB");
    ak_fmt_size(b, sizeof b, 10 * 1024); CHECK_STR(b, "10 KiB");
    ak_fmt_size(b, sizeof b, 999 * 1024); CHECK_STR(b, "999 KiB");
    ak_fmt_size(b, sizeof b, 5ull * 1024 * 1024 + 300 * 1024); CHECK_STR(b, "5.3 MiB");
    ak_fmt_size(b, sizeof b, 31914983424ull); CHECK_STR(b, "30 GiB");
    ak_fmt_size(b, sizeof b, 1900ull * 1024 * 1024); CHECK_STR(b, "1.9 GiB");
    ak_fmt_duration(b, sizeof b, 45); CHECK_STR(b, "45s");
    ak_fmt_duration(b, sizeof b, 185); CHECK_STR(b, "3m 05s");
    ak_fmt_duration(b, sizeof b, 7380); CHECK_STR(b, "2h 03m");
    ak_fmt_duration(b, sizeof b, 86400 * 4 + 7200); CHECK_STR(b, "4d 02h");
    ak_fmt_uptime(b, sizeof b, 3723); CHECK_STR(b, "01:02:03");
    ak_fmt_uptime(b, sizeof b, 90000); CHECK_STR(b, "1d 01:00:00");
    ak_fmt_tz(b, sizeof b, 0); CHECK_STR(b, "UTC");
    ak_fmt_tz(b, sizeof b, 330); CHECK_STR(b, "UTC+05:30");
    ak_fmt_tz(b, sizeof b, -180); CHECK_STR(b, "UTC-03:00");
}

static void test_time(void)
{
    ak_tm_t t;
    ak_time_split(0, &t);
    CHECK(t.year == 1970 && t.mon == 1 && t.mday == 1 && t.wday == 4 && t.yday == 0);
    ak_time_split(1798675200 + 3600 * 13 + 60 * 5 + 9, &t);   /* 2026-12-31 13:05:09 */
    CHECK(t.year == 2026 && t.mon == 12 && t.mday == 31 && t.hour == 13 && t.min == 5 && t.sec == 9);
    CHECK(t.wday == 4 && t.yday == 364);
    ak_time_split(951782400, &t);                              /* 2000-02-29 */
    CHECK(t.year == 2000 && t.mon == 2 && t.mday == 29 && t.wday == 2);
    CHECK(ak_time_make(&t) == 951782400);
    ak_time_split(-1, &t);
    CHECK(t.year == 1969 && t.mon == 12 && t.mday == 31 && t.hour == 23 && t.sec == 59);
    /* round trip over a range of days */
    for (i64 s = 0; s < 200ll * 365 * 86400; s += 86400 * 13 + 3607) {
        ak_time_split(s, &t);
        if (ak_time_make(&t) != s) {
            CHECK(!"round trip");
            break;
        }
    }
    CHECK_STR(ak_wday_name(6, true), "Saturday");
    CHECK_STR(ak_month_name(12, false), "Dec");
    CHECK_STR(ak_month_name(13, false), "?");

    ak_tm_t p;
    ak_time_split(0, &p);
    CHECK(ak_parse_datetime("2026-12-19 08:30", &p) == 0);
    CHECK(p.year == 2026 && p.mon == 12 && p.mday == 19 && p.hour == 8 && p.min == 30 && p.sec == 0);
    CHECK(p.wday == 6);
    CHECK(ak_parse_datetime("23:59:58", &p) == 0);
    CHECK(p.year == 2026 && p.mday == 19 && p.hour == 23 && p.min == 59 && p.sec == 58);
    CHECK(ak_parse_datetime("2025-02-29 10:00", &p) < 0);
    CHECK(ak_parse_datetime("2024-02-29", &p) == 0 && p.hour == 0);
    CHECK(ak_parse_datetime("25:00", &p) < 0);
    CHECK(ak_parse_datetime("12:5", &p) < 0);
    CHECK(ak_parse_datetime("hello", &p) < 0);
    CHECK(ak_parse_datetime("12:00 x", &p) < 0);
}

static void test_paths(void)
{
    char b[64];
    CHECK_STR(ak_basename("/sd/music/a.mp3"), "a.mp3");
    CHECK_STR(ak_basename("/sd"), "sd");
    CHECK_STR(ak_basename("/"), "/");
    CHECK_STR(ak_basename("name"), "name");
    ak_dirname(b, sizeof b, "/sd/music/a.mp3"); CHECK_STR(b, "/sd/music");
    ak_dirname(b, sizeof b, "/sd"); CHECK_STR(b, "/");
    ak_dirname(b, sizeof b, "/"); CHECK_STR(b, "/");
    CHECK(ak_path_join(b, sizeof b, "/sd", "x") == 0); CHECK_STR(b, "/sd/x");
    CHECK(ak_path_join(b, sizeof b, "/", "sd") == 0); CHECK_STR(b, "/sd");
    CHECK(ak_path_join(b, 8, "/sd/abc", "def") < 0);
    CHECK_STR(ak_ext("/sd/a.b/song.MP3"), "MP3");
    CHECK_STR(ak_ext("/sd/a.b/README"), "");
    CHECK_STR(ak_ext("/sd/.hidden"), "");
    CHECK(ak_path_inside("/sd/a/b", "/sd/a"));
    CHECK(ak_path_inside("/sd/a", "/sd/a"));
    CHECK(!ak_path_inside("/sd/ab", "/sd/a"));
    CHECK(ak_path_inside("/sd/a", "/"));
    CHECK(ak_valid_filename("hello.txt"));
    CHECK(!ak_valid_filename(""));
    CHECK(!ak_valid_filename(".."));
    CHECK(!ak_valid_filename("a/b"));
    CHECK(!ak_valid_filename("a:b"));
    CHECK(!ak_valid_filename("trail."));
    CHECK(ak_file_type("x.flac", false) == AK_FT_AUDIO);
    CHECK(ak_file_type("x.TXT", false) == AK_FT_TEXT);
    CHECK(ak_file_type("x", true) == AK_FT_DIR);
    CHECK(ak_file_type("kernel8.img", false) == AK_FT_BIN);
    CHECK(ak_file_type("README", false) == AK_FT_TEXT);
    CHECK(ak_file_type("foo.xyz", false) == AK_FT_OTHER);
}

static int natcmp_sort(const void *a, const void *b)
{
    return ak_natcmp(*(const char *const *)a, *(const char *const *)b);
}

static void test_natcmp(void)
{
    CHECK(ak_natcmp("track2", "track10") < 0);
    CHECK(ak_natcmp("Track10", "track2") > 0);
    CHECK(ak_natcmp("abc", "ABC") == 0);
    CHECK(ak_natcmp("a", "ab") < 0);
    CHECK(ak_natcmp("x007", "x7") == 0);
    CHECK(ak_natcmp("b", "a") > 0);
    const char *v[] = { "z", "file10", "File2", "file1", "a" };
    qsort(v, 5, sizeof v[0], natcmp_sort);
    CHECK_STR(v[0], "a");
    CHECK_STR(v[1], "file1");
    CHECK_STR(v[2], "File2");
    CHECK_STR(v[3], "file10");
    CHECK_STR(v[4], "z");
}

static void test_fit(void)
{
    char b[64];
    ak_fit(b, sizeof b, "hello", 10); CHECK_STR(b, "hello");
    ak_fit(b, sizeof b, "hello world", 7); CHECK_STR(b, "hello..");
    ak_fit(b, sizeof b, "hello", 5); CHECK_STR(b, "hello");
    ak_fit(b, sizeof b, "hello", 2); CHECK_STR(b, "..");
    ak_fit(b, sizeof b, "h\xc3\xa9llo world", 5); CHECK_STR(b, "h\xc3\xa9l..");
    ak_fit(b, 6, "abcdefghij", 20); CHECK_STR(b, "abcde");
    ak_fit_left(b, sizeof b, "/sd/music/album", 10); CHECK_STR(b, "..ic/album");
    ak_fit_left(b, sizeof b, "/sd", 10); CHECK_STR(b, "/sd");
}

static void test_wrap(void)
{
    u32 st[32];
    u16 ln[32];
    const char *t = "hello world foo\nsecond\n\nfourth line is long";
    int n = ak_wrap_lines(t, strlen(t), 10, st, ln, 32);
    /* "hello " "world foo" "second" "" "fourth " "line is " "long" */
    CHECK(n == 7);
    CHECK(ln[0] == 6 && !strncmp(t + st[0], "hello ", 6));
    CHECK(ln[1] == 9 && !strncmp(t + st[1], "world foo", 9));
    CHECK(ln[2] == 6 && !strncmp(t + st[2], "second", 6));
    CHECK(ln[3] == 0);
    CHECK(!strncmp(t + st[4], "fourth ", ln[4]) && ln[4] == 7);
    CHECK(!strncmp(t + st[6], "long", 4) && ln[6] == 4);
    const char *u = "abcdefghijklmnopqrstuvwxyz";
    n = ak_wrap_lines(u, strlen(u), 10, st, ln, 32);
    CHECK(n == 3 && ln[0] == 10 && ln[1] == 10 && ln[2] == 6);
    const char *crlf = "a\r\nb\r\n";
    n = ak_wrap_lines(crlf, strlen(crlf), 10, st, ln, 32);
    CHECK(n == 2 && ln[0] == 1 && ln[1] == 1);
    n = ak_wrap_lines("", 0, 10, st, ln, 32);
    CHECK(n == 1 && ln[0] == 0);
    const char *tabs = "\tx\ty";       /* cols: 4 + 1 + 3 + 1 = 9 */
    n = ak_wrap_lines(tabs, strlen(tabs), 9, st, ln, 32);
    CHECK(n == 1);
    n = ak_wrap_lines(t, strlen(t), 10, st, ln, 2);   /* counting beyond max */
    CHECK(n == 7);
    const char *utf = "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9";   /* 4 chars, 8 bytes */
    n = ak_wrap_lines(utf, strlen(utf), 3, st, ln, 32);
    CHECK(n == 2 && ln[0] == 6 && ln[1] == 2);

    /* the same wrapping, one line at a time over text cut into parts */
    {
        const char *w = "hello world foo\r\nsecond\n\nfourth line is long \xc3\xa9\xc3\xa9";
        size_t wl = strlen(w), e, nx;
        u32 ws[32];
        u16 wn[32];
        int wn_all = ak_wrap_lines(w, wl, 10, ws, wn, 32);
        for (size_t cut = 1; cut < wl; cut++) {
            size_t i = 0;
            int k = 0;
            bool ok = true;
            while (i < wl && ok) {
                /* a part ends at `cut` bytes after the line start, or the file end */
                size_t have = CZ_MIN(wl, i + cut);
                if (!ak_wrap_one(w, have, i, have == wl, 10, &e, &nx)) {
                    CHECK(have < wl);
                    have = wl;          /* "read more": supply the rest */
                    ok = ak_wrap_one(w, have, i, true, 10, &e, &nx);
                }
                CHECK(ok && k < wn_all && ws[k] == i && wn[k] == e - i);
                k++;
                i = nx;
            }
            CHECK(k == wn_all);
        }
        CHECK(!ak_wrap_one("ab\r", 3, 0, false, 10, &e, &nx));      /* CR may be half of a CRLF */
        CHECK(!ak_wrap_one("a\xc3", 2, 0, false, 10, &e, &nx));      /* cut inside a character */
        CHECK(ak_wrap_one("ab cd ef", 8, 0, false, 4, &e, &nx) && e == 3 && nx == 3);
    }

    CHECK(ak_is_text((const u8 *)"hello\nworld\t!", 13));
    CHECK(!ak_is_text((const u8 *)"he\0llo", 6));
    u8 bin[100];
    for (int i = 0; i < 100; i++)
        bin[i] = (u8)(i % 31 + 1);
    CHECK(!ak_is_text(bin, sizeof bin));
}

static void test_misc(void)
{
    CHECK(ak_rssi_bars(-40) == 4);
    CHECK(ak_rssi_bars(-60) == 3);
    CHECK(ak_rssi_bars(-70) == 2);
    CHECK(ak_rssi_bars(-80) == 1);
    CHECK(ak_rssi_bars(-95) == 0);
    CHECK(ak_rssi_bars(0) == 0);
}

int main(void)
{
    test_size();
    test_time();
    test_paths();
    test_natcmp();
    test_fit();
    test_wrap();
    test_misc();
    printf("test_appkit: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
