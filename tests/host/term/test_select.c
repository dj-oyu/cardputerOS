/* Host unit tests: selecting text (gui/term/select.c), OSC 52 writes, the
 * paste encoder and the clipboard. */
#include <cz/clipboard.h>
#include <cz/term_vt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void feed(cz_vt_t *vt, const char *s) { cz_vt_feed(vt, s, strlen(s)); }

static bool copies(cz_vt_t *vt, int l0, int c0, int l1, int c1, int unit, const char *want)
{
    cz_vt_pos_t a, b;
    size_t n;
    cz_vt_sel_range(vt, (cz_vt_pos_t){ l0, c0 }, (cz_vt_pos_t){ l1, c1 }, unit, &a, &b);
    char *s = cz_vt_copy_text(vt, a, b, &n);
    bool ok = s && !strcmp(s, want) && n == strlen(want);
    if (!ok)
        printf("  got \"%s\"\n  want \"%s\"\n", s ? s : "(null)", want);
    free(s);
    return ok;
}

static void test_text(void)
{
    cz_vt_t *vt = cz_vt_create(10, 4, 100);
    feed(vt, "hello world, wrapped\r\nab  \r\nx");         /* rows: hello worl|d, wrapped|ab|x */
    CHECK(copies(vt, 0, 0, 0, 4, CZ_VT_SEL_CHAR, "hello"));
    CHECK(copies(vt, 0, 4, 0, 0, CZ_VT_SEL_CHAR, "hello"));             /* backwards */
    CHECK(copies(vt, 0, 6, 1, 9, CZ_VT_SEL_CHAR, "world, wrapped"));    /* joined */
    CHECK(copies(vt, 1, 3, 3, 9, CZ_VT_SEL_CHAR, "wrapped\nab\nx"));    /* blanks trimmed */
    CHECK(copies(vt, 0, 0, 0, 5, CZ_VT_SEL_CHAR, "hello "));            /* a blank inside the line stays */
    CHECK(copies(vt, 0, 8, 0, 8, CZ_VT_SEL_WORD, "world,"));            /* over the wrap */
    CHECK(copies(vt, 1, 0, 1, 0, CZ_VT_SEL_WORD, "world,"));
    CHECK(copies(vt, 1, 5, 1, 5, CZ_VT_SEL_LINE, "hello world, wrapped"));
    CHECK(copies(vt, 0, 1, 2, 0, CZ_VT_SEL_LINE, "hello world, wrapped\nab"));
    CHECK(cz_vt_line_end(vt, 2) == 1 && cz_vt_line_end(vt, 3) == 0);
    /* rewriting the end of the row ends the join; an exactly full row is not wrapped */
    feed(vt, "\x1b[1;10HL");
    CHECK(copies(vt, 0, 6, 1, 1, CZ_VT_SEL_CHAR, "worL\nd,"));
    feed(vt, "\x1b[2J\x1b[H0123456789\r\nnext");
    CHECK(copies(vt, 0, 0, 1, 9, CZ_VT_SEL_CHAR, "0123456789\nnext"));
    cz_vt_destroy(vt);
}

static void test_scrolled(void)
{
    cz_vt_t *vt = cz_vt_create(10, 3, 4);
    char b[32];
    for (int i = 0; i < 9; i++) {
        snprintf(b, sizeof(b), "%sline %d", i ? "\r\n" : "", i);
        feed(vt, b);
    }
    /* lines 6..8 on the screen, 2..5 in the scrollback, 0..1 gone */
    CHECK(cz_vt_line_first(vt) == 2 && cz_vt_line_last(vt) == 8);
    CHECK(cz_vt_line(vt, 1) == NULL && cz_vt_line(vt, 9) == NULL);
    CHECK(copies(vt, 5, 0, 6, 9, CZ_VT_SEL_CHAR, "line 5\nline 6"));
    CHECK(copies(vt, 0, 0, 2, 9, CZ_VT_SEL_CHAR, "line 2"));            /* clamped */
    feed(vt, "\r\nline 9");
    CHECK(copies(vt, 5, 0, 6, 9, CZ_VT_SEL_CHAR, "line 5\nline 6"));    /* same text after scrolling */
    feed(vt, "\x1b[?1049halt");
    CHECK(cz_vt_line_first(vt) == 7);                                   /* no scrollback there */
    cz_vt_destroy(vt);
    vt = cz_vt_create(4, 2, 10);                 /* a wrapped line half in the scrollback */
    feed(vt, "abcdefghij");
    CHECK(copies(vt, 0, 0, 2, 3, CZ_VT_SEL_CHAR, "abcdefghij"));
    CHECK(copies(vt, 2, 1, 2, 1, CZ_VT_SEL_WORD, "abcdefghij"));
    cz_vt_destroy(vt);
}

static void test_wide(void)
{
    cz_vt_t *vt = cz_vt_create(5, 3, 10);
    feed(vt, "日本語");                          /* 日本 + a blank last cell | 語 */
    CHECK(copies(vt, 0, 0, 1, 4, CZ_VT_SEL_CHAR, "日本語"));
    CHECK(copies(vt, 0, 1, 0, 1, CZ_VT_SEL_CHAR, "日"));                /* right half -> whole */
    CHECK(copies(vt, 0, 2, 0, 2, CZ_VT_SEL_CHAR, "本"));
    CHECK(copies(vt, 1, 0, 1, 0, CZ_VT_SEL_WORD, "日本語"));
    cz_vt_pos_t p = cz_vt_pos_clamp(vt, (cz_vt_pos_t){ 0, 3 });
    CHECK(p.col == 2);
    p = cz_vt_pos_clamp(vt, (cz_vt_pos_t){ -5, 99 });
    CHECK(p.line == 0 && p.col == 4);
    cz_vt_destroy(vt);
}

static void test_words(void)
{
    cz_vt_t *vt = cz_vt_create(40, 3, 10);
    feed(vt, "cp /sd/a-b.txt (x=1) end\r\n  two");
    CHECK(copies(vt, 0, 5, 0, 5, CZ_VT_SEL_WORD, "/sd/a-b.txt"));
    CHECK(copies(vt, 0, 15, 0, 15, CZ_VT_SEL_WORD, "("));
    CHECK(copies(vt, 0, 0, 0, 5, CZ_VT_SEL_WORD, "cp /sd/a-b.txt"));
    cz_vt_pos_t p = { 0, 0 };
    static const int cols[] = { 3, 15, 16, 19, 21 };
    for (int i = 0; i < 5; i++) {
        p = cz_vt_word_next(vt, p, 1);
        CHECK(p.line == 0 && p.col == cols[i]);
    }
    p = cz_vt_word_next(vt, p, 1);
    CHECK(p.line == 1 && p.col == 2);
    p = cz_vt_word_next(vt, p, -1);
    CHECK(p.line == 0 && p.col == 21);
    p = cz_vt_word_next(vt, p, -1);
    CHECK(p.col == 19);
    for (int i = 0; i < 9; i++)
        p = cz_vt_word_next(vt, p, -1);
    CHECK(p.line == 0 && p.col == 0);
    for (int i = 0; i < 99; i++)
        p = cz_vt_word_next(vt, p, 1);           /* ends at the end of the screen */
    CHECK(p.line == 2 && p.col == 39);
    cz_vt_destroy(vt);
}

static char   got[70000];
static size_t got_n;
static int    got_calls;
static void on_clip(void *ctx, const char *d, size_t n)
{
    (void)ctx;
    got_calls++;
    got_n = n;
    memcpy(got, d, CZ_MIN(n, sizeof(got)));
}
static char reply_buf[64];
static void on_reply(void *ctx, const char *d, size_t n)
{
    (void)ctx;
    snprintf(reply_buf, sizeof(reply_buf), "%.*s", (int)n, d);
}

static void test_osc52(void)
{
    cz_vt_t *vt = cz_vt_create(20, 3, 0);
    cz_vt_set_reply(vt, on_reply, NULL);
    feed(vt, "\x1b]52;c;aGVsbG8=\x07");          /* no callback: ignored */
    CHECK(got_calls == 0);
    cz_vt_set_clip(vt, on_clip, NULL);
    feed(vt, "\x1b]52;c;aGVsbG8=\x07");
    CHECK(got_calls == 1 && got_n == 5 && !memcmp(got, "hello", 5));
    feed(vt, "\x1b]52;;aGk\x1b\\ok");            /* no padding, ST, empty selection name */
    CHECK(got_calls == 2 && got_n == 2 && !memcmp(got, "hi", 2));
    CHECK(cz_vt_row(vt, 0)[0].cp == 'o');
    feed(vt, "\x1b]52;c;?\x07");                 /* a read: no answer, no change */
    feed(vt, "\x1b]52;c;a*b=\x07");
    feed(vt, "\x1b]52;c;\x07\x1b]52;\x07\x1b]52\x07");
    CHECK(got_calls == 2 && !reply_buf[0]);
    feed(vt, "\x1b]52;c;aGVs\x18");              /* aborted */
    feed(vt, "\x1b]0;title\x07");
    CHECK(got_calls == 2 && !strcmp(cz_vt_title(vt), "title"));
    /* 64 KiB is fine, more is refused */
    for (int big = 0; big < 2; big++) {
        feed(vt, "\x1b]52;c;");
        for (int i = 0; i < (big ? 100000 : 65536 / 3); i++)
            feed(vt, "QUFB");
        feed(vt, "\x07");
        CHECK(got_calls == 3 && got_n == 65536 / 3 * 3 && got[0] == 'A' && got[got_n - 1] == 'A');
    }
    feed(vt, "\x1b]52;c;aGVs");                  /* freed with the terminal */
    cz_vt_destroy(vt);
}

static void test_paste(void)
{
    char out[128];
    size_t n = cz_term_paste_encode("a\nb\r\nc\td", 8, false, out);
    CHECK(n == 7 && !memcmp(out, "a\rb\rc\td", 7));
    /* ESC, C0, DEL and C1 go; UTF-8 stays (é = C3 A9, CSI = C2 9B, nbsp = C2 A0) */
    static const char evil[] = "x\x1b[201~\x03\x7f\xc2\x9b" "31m\xc3\xa9\xc2\xa0";
    n = cz_term_paste_encode(evil, sizeof(evil) - 1, false, out);
    CHECK(n == 13 && !memcmp(out, "x[201~31m\xc3\xa9\xc2\xa0", 13));
    n = cz_term_paste_encode(evil, sizeof(evil) - 1, true, out);
    CHECK(n == 25 && !memcmp(out, "\x1b[200~x[201~31m\xc3\xa9\xc2\xa0\x1b[201~", 25));
    CHECK(cz_term_paste_encode("", 0, true, out) == 12);
}

static void test_clipboard(void)
{
    char b[16];
    size_t n = 1;
    CHECK(cz_clipboard_len() == 0 && !cz_clipboard_dup(&n) && n == 0 && cz_clipboard_get(b, sizeof(b)) == 0);
    u32 s = cz_clipboard_seq();
    CHECK(cz_clipboard_set("日本語", 9) == 0 && cz_clipboard_len() == 9 && cz_clipboard_seq() != s);
    CHECK(cz_clipboard_get(b, 6) == 3 && !strcmp(b, "日"));             /* never half a character */
    char *p = cz_clipboard_dup(&n);
    CHECK(p && n == 9 && !strcmp(p, "日本語"));
    free(p);
    CHECK(cz_clipboard_set("a\xff\0b\xe6", 5) == 0);                    /* repaired, NUL dropped */
    CHECK(cz_clipboard_get(b, sizeof(b)) == 8 && !strcmp(b, "a\xef\xbf\xbd" "b\xef\xbf\xbd"));
    char *big = malloc(CZ_CLIPBOARD_MAX + 1);
    memset(big, 'x', CZ_CLIPBOARD_MAX + 1);
    CHECK(cz_clipboard_set(big, CZ_CLIPBOARD_MAX + 1) == -CZ_ENOSPC && cz_clipboard_len() == 8);
    CHECK(cz_clipboard_set(big, CZ_CLIPBOARD_MAX) == 0 && cz_clipboard_len() == CZ_CLIPBOARD_MAX);
    memset(big, 0xff, CZ_CLIPBOARD_MAX);
    CHECK(cz_clipboard_set(big, CZ_CLIPBOARD_MAX) == -CZ_ENOSPC);       /* the repaired text is too long */
    free(big);
    CHECK(cz_clipboard_set(NULL, 0) == 0 && cz_clipboard_len() == 0);
}

int test_select(void)
{
    test_text();
    test_scrolled();
    test_wide();
    test_words();
    test_osc52();
    test_paste();
    test_clipboard();
    printf("select: %d checks, %d failures\n", checks, fails);
    return fails;
}
