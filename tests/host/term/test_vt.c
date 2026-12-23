/* Host unit tests for the terminal emulator core (gui/term/vt.c, keys.c). */
#include <cz/term_vt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CZ_RGB(r, g, b) ((u16)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

static int fails, checks;
static char replybuf[512];
static size_t replylen;

#define CHECK(cond) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void on_reply(void *ctx, const char *d, size_t n)
{
    (void)ctx;
    if (replylen + n < sizeof(replybuf)) {
        memcpy(replybuf + replylen, d, n);
        replylen += n;
        replybuf[replylen] = 0;
    }
}

static cz_vt_t *mk(int cols, int rows)
{
    cz_vt_t *vt = cz_vt_create(cols, rows, 500);
    cz_vt_set_reply(vt, on_reply, NULL);
    replylen = 0;
    replybuf[0] = 0;
    return vt;
}

static void feed(cz_vt_t *vt, const char *s) { cz_vt_feed(vt, s, strlen(s)); }

static const char *row(cz_vt_t *vt, int r)
{
    static char buf[8][1024];
    static int k;
    char *b = buf[k++ & 7];
    cz_vt_row_text(vt, r, b, 1024);
    return b;
}

#define ROW(vt, r, s) do { const char *__t = row(vt, r); checks++; if (strcmp(__t, s)) { fails++; \
    printf("FAIL %s:%d: row %d = \"%s\", want \"%s\"\n", __FILE__, __LINE__, r, __t, s); } } while (0)
#define CUR(vt, x, y) do { int __x, __y; cz_vt_cursor(vt, &__x, &__y); checks++; \
    if (__x != (x) || __y != (y)) { fails++; printf("FAIL %s:%d: cursor %d,%d want %d,%d\n", \
    __FILE__, __LINE__, __x, __y, x, y); } } while (0)
#define REPLY(s) do { checks++; if (strcmp(replybuf, s)) { fails++; \
    printf("FAIL %s:%d: reply \"%s\" want \"%s\"\n", __FILE__, __LINE__, &replybuf[replybuf[0] == 27], &(s)[(s)[0] == 27]); } \
    replylen = 0; replybuf[0] = 0; } while (0)

static void test_basic(void)
{
    cz_vt_t *vt = mk(10, 4);
    feed(vt, "hello\r\nworld");
    ROW(vt, 0, "hello");
    ROW(vt, 1, "world");
    CUR(vt, 5, 1);
    feed(vt, "\b\bXY");
    ROW(vt, 1, "worXY");
    feed(vt, "\r\n\n\n\nlast");            /* scrolls 2 lines */
    ROW(vt, 0, "");
    ROW(vt, 3, "last");
    CHECK(cz_vt_scrollback_count(vt) == 2);
    cz_vt_destroy(vt);
}

static void test_wrap(void)
{
    cz_vt_t *vt = mk(5, 3);
    feed(vt, "abcde");
    CUR(vt, 4, 0);                         /* pending wrap: cursor stays on last column */
    feed(vt, "\r");
    CUR(vt, 0, 0);
    feed(vt, "\x1b[5Gx");                  /* overwrite last col, pending */
    ROW(vt, 0, "abcdx");
    feed(vt, "f");
    ROW(vt, 1, "f");
    CUR(vt, 1, 1);
    /* autowrap off */
    feed(vt, "\x1b[?7l\x1b[3;1H123456");
    ROW(vt, 2, "12346");
    CUR(vt, 4, 2);
    feed(vt, "\x1b[?7h");
    /* cursor movement cancels pending wrap */
    feed(vt, "\x1b[2J\x1b[1;1Habcde\x1b[D!");
    ROW(vt, 0, "abc!e");
    /* BS from pending wrap goes to cols-2 */
    feed(vt, "\x1b[1;1Habcde\bX");
    ROW(vt, 0, "abcXe");
    /* wide char at the last column wraps */
    feed(vt, "\x1b[2J\x1b[1;1Habcd\xe4\xb8\xad");
    ROW(vt, 0, "abcd");
    ROW(vt, 1, "\xe4\xb8\xad");
    CUR(vt, 2, 1);
    cz_vt_destroy(vt);
}

static void test_cursor(void)
{
    cz_vt_t *vt = mk(20, 10);
    feed(vt, "\x1b[5;10H");  CUR(vt, 9, 4);
    feed(vt, "\x1b[2A");     CUR(vt, 9, 2);
    feed(vt, "\x1b[99A");    CUR(vt, 9, 0);
    feed(vt, "\x1b[3B");     CUR(vt, 9, 3);
    feed(vt, "\x1b[99B");    CUR(vt, 9, 9);
    feed(vt, "\x1b[4D");     CUR(vt, 5, 9);
    feed(vt, "\x1b[C");      CUR(vt, 6, 9);
    feed(vt, "\x1b[99C");    CUR(vt, 19, 9);
    feed(vt, "\x1b[3G");     CUR(vt, 2, 9);
    feed(vt, "\x1b[4d");     CUR(vt, 2, 3);
    feed(vt, "\x1b[2E");     CUR(vt, 0, 5);
    feed(vt, "\x1b[5C\x1b[F"); CUR(vt, 0, 4);
    feed(vt, "\x1b[H");      CUR(vt, 0, 0);
    feed(vt, "\x1b[3;4f");   CUR(vt, 3, 2);
    feed(vt, "\x1b[;7H");    CUR(vt, 6, 0);
    feed(vt, "\x1b[0;0H");   CUR(vt, 0, 0);
    feed(vt, "\x1b[5`");     CUR(vt, 4, 0);
    feed(vt, "\x1b[2a");     CUR(vt, 6, 0);
    feed(vt, "\x1b[3e");     CUR(vt, 6, 3);
    /* C0 inside a CSI sequence is executed */
    feed(vt, "\x1b[1;1H\x1b[2\nB");  CUR(vt, 0, 3);
    /* CAN aborts a sequence */
    feed(vt, "\x1b[1;1H\x1b[5\x18" "A");
    ROW(vt, 0, "A");
    cz_vt_destroy(vt);
}

static void test_origin_and_region(void)
{
    cz_vt_t *vt = mk(10, 10);
    for (int i = 0; i < 10; i++) {
        char b[16];
        snprintf(b, sizeof b, "\x1b[%d;1Hline%d", i + 1, i);
        feed(vt, b);
    }
    feed(vt, "\x1b[3;6r");                 /* region rows 3..6 (idx 2..5) */
    CUR(vt, 0, 0);
    feed(vt, "\x1b[6;1H\n");               /* LF at bottom margin scrolls region */
    ROW(vt, 1, "line1");
    ROW(vt, 2, "line3");
    ROW(vt, 5, "");
    ROW(vt, 6, "line6");
    CHECK(cz_vt_scrollback_count(vt) == 0);
    feed(vt, "\x1b[3;1H\x1bM");            /* RI at top margin scrolls down */
    ROW(vt, 2, "");
    ROW(vt, 3, "line3");
    ROW(vt, 5, "line5");
    /* CUU stops at the top margin when inside the region */
    feed(vt, "\x1b[5;1H\x1b[10A");
    CUR(vt, 0, 2);
    feed(vt, "\x1b[10B");
    CUR(vt, 0, 5);
    /* origin mode: CUP relative to region and clamped to it */
    feed(vt, "\x1b[?6h");
    CUR(vt, 0, 2);
    feed(vt, "\x1b[2;3H");
    CUR(vt, 2, 3);
    feed(vt, "\x1b[99;1H");
    CUR(vt, 0, 5);
    replylen = 0;
    feed(vt, "\x1b[6n");
    REPLY("\x1b[4;1R");
    feed(vt, "\x1b[?6l");
    CUR(vt, 0, 0);
    /* IL/DL inside the region */
    feed(vt, "\x1b[r\x1b[2J");
    for (int i = 0; i < 10; i++) {
        char b[16];
        snprintf(b, sizeof b, "\x1b[%d;1Hl%d", i + 1, i);
        feed(vt, b);
    }
    feed(vt, "\x1b[2;5r\x1b[3;3H\x1b[L");
    ROW(vt, 2, "");
    ROW(vt, 3, "l2");
    ROW(vt, 4, "l3");
    ROW(vt, 5, "l5");                      /* outside region untouched */
    CUR(vt, 0, 2);
    feed(vt, "\x1b[2M");
    ROW(vt, 2, "l3");
    ROW(vt, 3, "");
    ROW(vt, 4, "");
    ROW(vt, 5, "l5");
    /* SU / SD on the region */
    feed(vt, "\x1b[r\x1b[2J\x1b[H1\r\n2\r\n3\r\n4\x1b[1;3r\x1b[S");
    ROW(vt, 0, "2");
    ROW(vt, 1, "3");
    ROW(vt, 2, "");
    ROW(vt, 3, "4");
    feed(vt, "\x1b[2T");
    ROW(vt, 0, "");
    ROW(vt, 1, "");
    ROW(vt, 2, "2");
    cz_vt_destroy(vt);
}

static void test_erase(void)
{
    cz_vt_t *vt = mk(10, 3);
    feed(vt, "0123456789\r\nabcdefghij\r\nABCDEFGHIJ");
    feed(vt, "\x1b[2;5H\x1b[K");    ROW(vt, 1, "abcd");
    feed(vt, "\x1b[3;3H\x1b[1K");   ROW(vt, 2, "   DEFGHIJ");
    feed(vt, "\x1b[1;4H\x1b[2X");   ROW(vt, 0, "012  56789");
    feed(vt, "\x1b[1;2H\x1b[2P");   ROW(vt, 0, "0  56789");
    feed(vt, "\x1b[1;2H\x1b[3@");   ROW(vt, 0, "0     5678");
    feed(vt, "\x1b[2K");            ROW(vt, 0, "");
    feed(vt, "\x1b[3;1HXYZ\x1b[2;1Hqq\x1b[1;1Hzz\x1b[2;2H\x1b[J");
    ROW(vt, 0, "zz");
    ROW(vt, 1, "q");
    ROW(vt, 2, "");
    feed(vt, "\x1b[1;1Habc\x1b[2;1Hdef\x1b[3;1Hghi\x1b[2;2H\x1b[1J");
    ROW(vt, 0, "");
    ROW(vt, 1, "  f");
    ROW(vt, 2, "ghi");
    feed(vt, "\x1b[2J");
    ROW(vt, 2, "");
    /* BCE: erased cells take the current background */
    feed(vt, "\x1b[44m\x1b[2K\x1b[0m");
    CHECK(cz_vt_row(vt, 1)[5].bg == cz_vt_palette(4));
    /* DECALN */
    feed(vt, "\x1b#8");
    ROW(vt, 2, "EEEEEEEEEE");
    cz_vt_destroy(vt);
}

static void test_tabs(void)
{
    cz_vt_t *vt = mk(30, 2);
    feed(vt, "a\tb\tc");
    ROW(vt, 0, "a       b       c");
    feed(vt, "\x1b[3g\x1b[1;5H\x1bH\x1b[1;1H\tX");
    CUR(vt, 5, 0);
    feed(vt, "\t\tY");                     /* no more stops: last column */
    CUR(vt, 29, 0);
    feed(vt, "\x1b[c");
    replylen = 0;
    feed(vt, "\x1b" "c\x1b[2I");           /* RIS restores default tab stops */
    CUR(vt, 16, 0);
    feed(vt, "\x1b[Z");
    CUR(vt, 8, 0);
    cz_vt_destroy(vt);
}

static void test_sgr(void)
{
    cz_vt_t *vt = mk(20, 2);
    u16 dfg, dbg;
    cz_vt_get_colors(vt, &dfg, &dbg);
    feed(vt, "\x1b[31mA\x1b[1mB\x1b[0;4;7mC\x1b[38;5;196mD\x1b[48;2;0;0;255mE\x1b[38:2::0:255:0mF"
             "\x1b[39;49mG\x1b[92;103mH\x1b[38:5:21mI\x1b[1;34mJ\x1b[22mK\x1b[2;9;8mL\x1b[m");
    const cz_vt_cell_t *r = cz_vt_row(vt, 0);
    CHECK(r[0].fg == cz_vt_palette(1));
    CHECK(r[1].fg == cz_vt_palette(9));       /* bold brightens 0-7 */
    CHECK(r[1].attr & CZ_VT_A_BOLD);
    CHECK((r[2].attr & (CZ_VT_A_UNDERLINE | CZ_VT_A_REVERSE)) == (CZ_VT_A_UNDERLINE | CZ_VT_A_REVERSE));
    CHECK(r[2].fg == dfg);
    CHECK(r[3].fg == cz_vt_palette(196));
    CHECK(r[4].bg == CZ_RGB(0, 0, 255));
    CHECK(r[5].fg == CZ_RGB(0, 255, 0));
    CHECK(r[6].fg == dfg && r[6].bg == dbg);
    CHECK(r[7].fg == cz_vt_palette(10) && r[7].bg == cz_vt_palette(11));
    CHECK(r[8].fg == cz_vt_palette(21));
    CHECK(r[9].fg == cz_vt_palette(12));
    CHECK(r[10].fg == cz_vt_palette(4) && !(r[10].attr & CZ_VT_A_BOLD));
    CHECK((r[11].attr & (CZ_VT_A_DIM | CZ_VT_A_STRIKE | CZ_VT_A_INVISIBLE)) ==
          (CZ_VT_A_DIM | CZ_VT_A_STRIKE | CZ_VT_A_INVISIBLE));
    /* 38;2 with colour space id: 38:2:0:10:20:30 */
    feed(vt, "\x1b[38:2:0:255:0:0mZ\x1b[58:2::1:2:3;31mY\x1b[4:0mW");
    r = cz_vt_row(vt, 0);
    CHECK(r[12].fg == CZ_RGB(255, 0, 0));
    CHECK(r[13].fg == cz_vt_palette(1));       /* underline colour skipped correctly */
    CHECK(!(r[14].attr & CZ_VT_A_UNDERLINE));
    /* palette */
    CHECK(cz_vt_palette(16) == CZ_RGB(0, 0, 0));
    CHECK(cz_vt_palette(231) == CZ_RGB(255, 255, 255));
    CHECK(cz_vt_palette(232) == CZ_RGB(8, 8, 8));
    /* private-marker m (xterm modifyOtherKeys) must not change SGR */
    feed(vt, "\x1b[m\x1b[>4;2m\x1b[2;1HQ");
    CHECK(cz_vt_row(vt, 1)[0].fg == dfg);
    cz_vt_destroy(vt);
}

static void test_modes_altscreen(void)
{
    cz_vt_t *vt = mk(10, 3);
    feed(vt, "main1\r\nmain2\x1b[?1049h");
    CHECK(cz_vt_modes(vt) & CZ_VT_M_ALTSCREEN);
    ROW(vt, 0, "");
    ROW(vt, 1, "");
    feed(vt, "\x1b[Halt\x1b[?1049l");
    CHECK(!(cz_vt_modes(vt) & CZ_VT_M_ALTSCREEN));
    ROW(vt, 0, "main1");
    ROW(vt, 1, "main2");
    CUR(vt, 5, 1);                         /* cursor restored */
    /* 47 keeps alt contents; 1047 clears on exit */
    feed(vt, "\x1b[?47h");
    ROW(vt, 0, "alt");
    feed(vt, "\x1b[?47l\x1b[?1047h");
    ROW(vt, 0, "alt");
    feed(vt, "\x1b[?1047l\x1b[?47h");
    ROW(vt, 0, "");
    feed(vt, "\x1b[?47l");
    /* alt screen never feeds scrollback */
    int sb = cz_vt_scrollback_count(vt);
    feed(vt, "\x1b[?1049h\r\n\r\n\r\n\r\n\x1b[?1049l");
    CHECK(cz_vt_scrollback_count(vt) == sb);
    /* modes */
    feed(vt, "\x1b[?1h\x1b=\x1b[?2004h\x1b[?25l");
    u32 m = cz_vt_modes(vt);
    CHECK(m & CZ_VT_M_APP_CURSOR);
    CHECK(m & CZ_VT_M_APP_KEYPAD);
    CHECK(m & CZ_VT_M_BRACKET_PASTE);
    CHECK(!(m & CZ_VT_M_CURSOR_VIS));
    feed(vt, "\x1b[?1l\x1b>\x1b[?2004l\x1b[?25h");
    m = cz_vt_modes(vt);
    CHECK(!(m & (CZ_VT_M_APP_CURSOR | CZ_VT_M_APP_KEYPAD | CZ_VT_M_BRACKET_PASTE)));
    CHECK(m & CZ_VT_M_CURSOR_VIS);
    /* DECSCUSR */
    feed(vt, "\x1b[6 q");
    CHECK(cz_vt_cursor_style(vt) == CZ_VT_CURSOR_BAR);
    feed(vt, "\x1b[4 q");
    CHECK(cz_vt_cursor_style(vt) == CZ_VT_CURSOR_UNDERLINE);
    feed(vt, "\x1b[0 q");
    CHECK(cz_vt_cursor_style(vt) == CZ_VT_CURSOR_BLOCK);
    /* insert mode */
    feed(vt, "\x1b[2J\x1b[Habc\x1b[1G\x1b[4hXY\x1b[4l");
    ROW(vt, 0, "XYabc");
    /* LNM */
    feed(vt, "\x1b[20h\x1b[2;3H\nZ\x1b[20l");
    ROW(vt, 2, "Z");
    /* reverse video */
    feed(vt, "\x1b[?5h");
    CHECK(cz_vt_modes(vt) & CZ_VT_M_REVERSE);
    feed(vt, "\x1b[!p");                   /* DECSTR */
    CHECK(cz_vt_modes(vt) & CZ_VT_M_CURSOR_VIS);
    cz_vt_destroy(vt);
}

static void test_replies(void)
{
    cz_vt_t *vt = mk(53, 19);
    feed(vt, "\x1b[5;7H\x1b[6n");      REPLY("\x1b[5;7R");
    feed(vt, "\x1b[5n");               REPLY("\x1b[0n");
    feed(vt, "\x1b[c");                REPLY("\x1b[?62;22c");
    feed(vt, "\x1b[0c");               REPLY("\x1b[?62;22c");
    feed(vt, "\x1b[>c");               REPLY("\x1b[>1;10;0c");
    feed(vt, "\x1b[18t");              REPLY("\x1b[8;19;53t");
    feed(vt, "\x1b[?2004h\x1b[?2004$p"); REPLY("\x1b[?2004;1$y");
    feed(vt, "\x1b[?9999$p");          REPLY("\x1b[?9999;0$y");
    feed(vt, "\x1b]11;?\x07");         REPLY("\x1b]11;rgb:0000/0000/0000\x1b\\");
    feed(vt, "\x1b[?u\x1b[>1u\x1b[=c"); REPLY("");      /* kitty keyboard query etc: ignored */
    cz_vt_destroy(vt);
}

static void test_save_restore(void)
{
    cz_vt_t *vt = mk(20, 5);
    feed(vt, "\x1b[3;4H\x1b[31m\x1b" "7\x1b[1;1H\x1b[0mA\x1b" "8B");
    ROW(vt, 2, "   B");
    CHECK(cz_vt_row(vt, 2)[3].fg == cz_vt_palette(1));
    feed(vt, "\x1b[2;2H\x1b[s\x1b[5;5H\x1b[uC");
    ROW(vt, 1, " C");
    /* charset is saved too */
    feed(vt, "\x1b(0\x1b" "7\x1b(B\x1b" "8q");
    CHECK(cz_vt_row(vt, 1)[2].cp == 0x2500);
    cz_vt_destroy(vt);
}

static void test_osc_dcs(void)
{
    cz_vt_t *vt = mk(20, 3);
    feed(vt, "\x1b]0;my title\x07X");
    CHECK(!strcmp(cz_vt_title(vt), "my title"));
    feed(vt, "\x1b]2;other\x1b\\Y");
    CHECK(!strcmp(cz_vt_title(vt), "other"));
    feed(vt, "\x1bP+q544e\x1b\\Z");           /* XTGETTCAP: ignored */
    feed(vt, "\x1b]8;;http://x\x1b\\link\x1b]8;;\x1b\\");
    feed(vt, "\x1b_apc\x1b\\\x1b^pm\x1b\\!");
    ROW(vt, 0, "XYZlink!");
    /* OSC interrupted by CAN */
    feed(vt, "\x1b]0;abc\x18Q");
    ROW(vt, 0, "XYZlink!Q");
    cz_vt_destroy(vt);
}

static void test_charsets(void)
{
    cz_vt_t *vt = mk(20, 3);
    feed(vt, "\x1b(0lqqk\x1b(B x\r\n\x1b)0a\x0emqj\x0f" "q");
    const cz_vt_cell_t *r = cz_vt_row(vt, 0);
    CHECK(r[0].cp == 0x250C && r[1].cp == 0x2500 && r[3].cp == 0x2510);
    CHECK(r[5].cp == 'x');
    r = cz_vt_row(vt, 1);
    CHECK(r[0].cp == 'a' && r[1].cp == 0x2514 && r[3].cp == 0x2518 && r[4].cp == 'q');
    feed(vt, "\x1b(A#\x1b(B#");
    r = cz_vt_row(vt, 1);
    CHECK(r[5].cp == 0xA3 && r[6].cp == '#');
    cz_vt_destroy(vt);
}

static void test_utf8(void)
{
    cz_vt_t *vt = mk(20, 3);
    feed(vt, "caf\xc3\xa9 \xe2\x94\x80 \xf0\x9f\x98\x80!");
    ROW(vt, 0, "caf\xc3\xa9 \xe2\x94\x80 \xf0\x9f\x98\x80!");
    CUR(vt, 10, 0);                        /* emoji is 2 columns */
    const cz_vt_cell_t *r = cz_vt_row(vt, 0);
    CHECK(r[7].attr & CZ_VT_A_WIDE);
    CHECK(r[8].attr & CZ_VT_A_WIDE_CONT);
    /* invalid sequences -> U+FFFD and resync */
    feed(vt, "\r\n\xff" "a\xc3(b\xe2\x82");
    feed(vt, "\xac" "c\xed\xa0\x80" "d");
    r = cz_vt_row(vt, 1);
    CHECK(r[0].cp == 0xFFFD && r[1].cp == 'a' && r[2].cp == 0xFFFD && r[3].cp == '(');
    CHECK(r[4].cp == 'b' && r[5].cp == 0x20AC && r[6].cp == 'c' && r[7].cp == 0xFFFD && r[8].cp == 'd');
    /* overlong encoding of '/' */
    feed(vt, "\xc0\xaf");
    CHECK(cz_vt_row(vt, 1)[9].cp == 0xFFFD);
    /* combining mark: zero width */
    feed(vt, "\r\ne\xcc\x81x");
    CUR(vt, 2, 2);
    /* overwriting half a wide char blanks the other half */
    feed(vt, "\x1b[1;9HZ");
    r = cz_vt_row(vt, 0);
    CHECK(r[7].cp == 0 && !(r[7].attr & CZ_VT_A_WIDE) && r[8].cp == 'Z');
    /* split UTF-8 across feeds */
    feed(vt, "\x1b[3;1H\xe4");
    feed(vt, "\xb8");
    feed(vt, "\xad");
    CHECK(cz_vt_row(vt, 2)[0].cp == 0x4E2D);
    /* C1 CSI as UTF-8 (U+009B) */
    feed(vt, "\xc2\x9b" "1;1HK");
    CHECK(cz_vt_row(vt, 0)[0].cp == 'K');
    cz_vt_destroy(vt);
}

static void test_scrollback(void)
{
    cz_vt_t *vt = cz_vt_create(10, 5, 50);
    char b[32];
    for (int i = 0; i < 100; i++) {
        snprintf(b, sizeof b, "L%d\r\n", i);
        feed(vt, b);
    }
    /* screen shows L96..L99 + empty line; 96 lines scrolled, ring keeps 50 */
    ROW(vt, 0, "L96");
    CHECK(cz_vt_scrollback_count(vt) == 50);
    char t[32];
    const cz_vt_cell_t *r = cz_vt_view_row(vt, 1, 0);      /* one line back */
    CHECK(r[0].cp == 'L' && r[1].cp == '9' && r[2].cp == '5');
    r = cz_vt_view_row(vt, 50, 0);                         /* oldest kept: L46 */
    CHECK(r[1].cp == '4' && r[2].cp == '6');
    r = cz_vt_view_row(vt, 50, 4);
    CHECK(r[1].cp == '5' && r[2].cp == '0');
    r = cz_vt_view_row(vt, 999, 0);                        /* clamped */
    CHECK(r[1].cp == '4' && r[2].cp == '6');
    (void)t;
    feed(vt, "\x1b[3J");
    CHECK(cz_vt_scrollback_count(vt) == 0);
    /* lines scrolled by a partial region do not go to scrollback */
    feed(vt, "\x1b[2;5r\x1b[5;1H\n\n");
    CHECK(cz_vt_scrollback_count(vt) == 0);
    cz_vt_destroy(vt);
}

static void test_rep_misc(void)
{
    cz_vt_t *vt = mk(20, 3);
    feed(vt, "x\x1b[4b|");
    ROW(vt, 0, "xxxxx|");
    feed(vt, "\x1b(0\r\nq\x1b[3b\x1b(B");
    CHECK(cz_vt_row(vt, 1)[3].cp == 0x2500);
    /* bell */
    u32 b0 = cz_vt_bell_count(vt);
    feed(vt, "\x07");
    CHECK(cz_vt_bell_count(vt) == b0 + 1);
    /* huge parameters do not overflow */
    feed(vt, "\x1b[99999999999;99999999999H");
    CUR(vt, 19, 2);
    /* too many parameters are ignored gracefully */
    feed(vt, "\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20m\x1b[H*");
    ROW(vt, 0, "*xxxx|");
    cz_vt_destroy(vt);
}

static void test_resize(void)
{
    cz_vt_t *vt = mk(10, 5);
    feed(vt, "a\r\nb\r\nc\r\nd\r\ne");
    CHECK(cz_vt_resize(vt, 6, 3) == 0);
    ROW(vt, 0, "c");
    ROW(vt, 2, "e");
    CUR(vt, 1, 2);
    CHECK(cz_vt_scrollback_count(vt) == 2);
    CHECK(cz_vt_resize(vt, 20, 6) == 0);
    ROW(vt, 0, "a");                     /* back from the scrollback */
    ROW(vt, 4, "e");
    CUR(vt, 1, 4);
    feed(vt, "\x1b[18t");
    REPLY("\x1b[8;6;20t");
    cz_vt_destroy(vt);

    /* wrapped lines are joined and broken again, hard line ends stay */
    vt = mk(10, 4);
    feed(vt, "0123456789abcdefghijKLM\r\nxy\r\n$ ");
    CHECK(cz_vt_scrollback_count(vt) == 1);
    CHECK(cz_vt_resize(vt, 30, 4) == 0);
    ROW(vt, 0, "0123456789abcdefghijKLM");
    ROW(vt, 1, "xy");
    ROW(vt, 2, "$");
    CUR(vt, 2, 2);
    CHECK(cz_vt_scrollback_count(vt) == 0);
    CHECK(cz_vt_resize(vt, 8, 3) == 0);
    ROW(vt, 0, "ghijKLM");
    ROW(vt, 1, "xy");
    CUR(vt, 2, 2);
    CHECK(cz_vt_scrollback_count(vt) == 2 && cz_vt_view_row(vt, 2, 0)[0].cp == '0' &&
          cz_vt_view_row(vt, 1, 0)[0].cp == '8');
    size_t n;
    char *s = cz_vt_copy_text(vt, (cz_vt_pos_t){ cz_vt_line_first(vt), 0 },
                              (cz_vt_pos_t){ cz_vt_line_last(vt), 7 }, &n);
    CHECK(s && !strcmp(s, "0123456789abcdefghijKLM\nxy\n$"));
    free(s);
    cz_vt_destroy(vt);

    /* a cleared screen stays cleared: the history does not come back into it */
    vt = mk(10, 3);
    feed(vt, "1\r\n2\r\n3\r\n4\r\n5\x1b[H\x1b[2J$ ");
    CHECK(cz_vt_resize(vt, 12, 5) == 0);
    ROW(vt, 0, "$");
    CUR(vt, 2, 0);
    CHECK(cz_vt_scrollback_count(vt) == 2);
    cz_vt_destroy(vt);

    /* a wide character that no longer fits goes to the next row, and back */
    vt = mk(8, 4);
    feed(vt, "abc\xe6\xbc\xa2\xe5\xad\x97z");
    CHECK(cz_vt_resize(vt, 4, 4) == 0);
    ROW(vt, 0, "abc");
    CHECK(cz_vt_row(vt, 1)[0].cp == 0x6f22 && cz_vt_row(vt, 1)[2].cp == 0x5b57);
    ROW(vt, 2, "z");
    CHECK(cz_vt_resize(vt, 8, 4) == 0);
    ROW(vt, 0, "abc\xe6\xbc\xa2\xe5\xad\x97z");
    cz_vt_destroy(vt);

    /* a line that ends exactly at the margin: the next character wraps */
    vt = mk(10, 3);
    feed(vt, "abcde");
    CHECK(cz_vt_resize(vt, 5, 3) == 0);
    CUR(vt, 4, 0);
    feed(vt, "f");
    ROW(vt, 0, "abcde");
    ROW(vt, 1, "f");
    cz_vt_destroy(vt);

    /* the alternate screen is cut; the main one behind it is wrapped again */
    vt = mk(10, 4);
    feed(vt, "0123456789ab\r\n$ \x1b[?1049h\x1b[2J\x1b[Hfull screen\x1b[4;1Hlast");
    CHECK(cz_vt_resize(vt, 20, 3) == 0);
    ROW(vt, 2, "last");
    CUR(vt, 4, 2);
    feed(vt, "\x1b[?1049l");
    ROW(vt, 0, "0123456789ab");
    ROW(vt, 1, "$");
    CUR(vt, 2, 1);
    cz_vt_destroy(vt);

    /* any sizes, with a full scrollback: nothing out of bounds, no text lost at the end */
    vt = cz_vt_create(40, 10, 50);
    u32 rnd = 1;
    for (int i = 0; i < 400; i++) {
        char l[160];
        rnd = rnd * 1103515245u + 12345u;
        int k = snprintf(l, sizeof l, "%s%d %.*s\xe6\xbc\xa2\xe5\xad\x97", i ? "\r\n" : "", i, (int)(rnd >> 16) % 90,
                         "the quick brown fox jumps over the lazy dog and the quick brown fox jumps over the lazy dog");
        cz_vt_feed(vt, l, (size_t)k);
        CHECK(cz_vt_resize(vt, 1 + (int)(rnd >> 8) % 70, 1 + (int)(rnd >> 20) % 30) == 0);
        int c, r, cc, rr;
        cz_vt_cursor(vt, &c, &r);
        cz_vt_size(vt, &cc, &rr);
        CHECK(c >= 0 && c < cc && r >= 0 && r < rr && cz_vt_scrollback_count(vt) <= 50);
        CHECK(cz_vt_line_first(vt) >= 0);
    }
    CHECK(cz_vt_resize(vt, 120, 20) == 0);
    int cy;
    cz_vt_cursor(vt, NULL, &cy);
    char last[256];
    cz_vt_row_text(vt, cy, last, sizeof last);
    CHECK(!strncmp(last, "399 ", 4));
    cz_vt_destroy(vt);
}

/* ---- key -> bytes ---------------------------------------------------------- */
static const char *kb(u16 code, u8 mods, u32 ch, u32 flags)
{
    static char out[9];
    cz_key_event_t ev = { code, CZ_KEY_PRESSED, mods, ch, 0 };
    int n = cz_term_key_to_bytes_ex(&ev, out, flags);
    out[n < 0 ? 0 : n] = 0;
    return out;
}

#define KEY(code, mods, ch, flags, want) do { const char *__k = kb(code, mods, ch, flags); checks++; \
    if (strcmp(__k, want)) { fails++; printf("FAIL %s:%d: key %d mods %d -> ", __FILE__, __LINE__, code, mods); \
    for (const char *p = __k; *p; p++) printf("%02x ", (u8)*p); printf("\n"); } } while (0)

static void test_keys(void)
{
    KEY(CZ_KEY_A, 0, 'a', 0, "a");
    KEY(CZ_KEY_A, CZ_MOD_SHIFT, 'A', 0, "A");
    KEY(CZ_KEY_C, CZ_MOD_CTRL, 'c', 0, "\x03");
    KEY(CZ_KEY_C, CZ_MOD_CTRL, 0, 0, "\x03");
    KEY(CZ_KEY_C, CZ_MOD_CTRL | CZ_MOD_SHIFT, 'C', 0, "\x03");
    KEY(CZ_KEY_2, CZ_MOD_CTRL, '2', 0, "");      /* Ctrl+2 = NUL: empty C string */
    KEY(CZ_KEY_LEFTBRACE, CZ_MOD_CTRL, '[', 0, "\x1b");
    KEY(CZ_KEY_BACKSLASH, CZ_MOD_CTRL, '\\', 0, "\x1c");
    KEY(CZ_KEY_RIGHTBRACE, CZ_MOD_CTRL, ']', 0, "\x1d");
    KEY(CZ_KEY_6, CZ_MOD_CTRL | CZ_MOD_SHIFT, '^', 0, "\x1e");
    KEY(CZ_KEY_MINUS, CZ_MOD_CTRL | CZ_MOD_SHIFT, '_', 0, "\x1f");
    KEY(CZ_KEY_SLASH, CZ_MOD_CTRL, '/', 0, "\x1f");
    KEY(CZ_KEY_X, CZ_MOD_ALT, 'x', 0, "\x1bx");
    KEY(CZ_KEY_X, CZ_MOD_ALT | CZ_MOD_CTRL, 'x', 0, "\x1b\x18");
    KEY(CZ_KEY_ENTER, 0, 0, 0, "\r");
    KEY(CZ_KEY_BACKSPACE, 0, 0, 0, "\x7f");
    KEY(CZ_KEY_BACKSPACE, CZ_MOD_ALT, 0, 0, "\x1b\x7f");
    KEY(CZ_KEY_TAB, 0, '\t', 0, "\t");
    KEY(CZ_KEY_TAB, CZ_MOD_SHIFT, 0, 0, "\x1b[Z");
    KEY(CZ_KEY_ESC, 0, 0, 0, "\x1b");
    KEY(CZ_KEY_UP, 0, 0, 0, "\x1b[A");
    KEY(CZ_KEY_UP, CZ_MOD_FN, 0, 0, "\x1b[A");          /* Fn layer is not a modifier */
    KEY(CZ_KEY_DOWN, 0, 0, CZ_TERM_KEY_APP_CURSOR, "\x1bOB");
    KEY(CZ_KEY_RIGHT, CZ_MOD_CTRL, 0, CZ_TERM_KEY_APP_CURSOR, "\x1b[1;5C");
    KEY(CZ_KEY_LEFT, CZ_MOD_SHIFT, 0, 0, "\x1b[1;2D");
    KEY(CZ_KEY_HOME, 0, 0, 0, "\x1b[H");
    KEY(CZ_KEY_END, 0, 0, CZ_TERM_KEY_APP_CURSOR, "\x1bOF");
    KEY(CZ_KEY_PAGEUP, 0, 0, 0, "\x1b[5~");
    KEY(CZ_KEY_PAGEDOWN, CZ_MOD_SHIFT, 0, 0, "\x1b[6;2~");
    KEY(CZ_KEY_INSERT, 0, 0, 0, "\x1b[2~");
    KEY(CZ_KEY_DELETE, 0, 0, 0, "\x1b[3~");
    KEY(CZ_KEY_F1, 0, 0, 0, "\x1bOP");
    KEY(CZ_KEY_F4, CZ_MOD_SHIFT, 0, 0, "\x1b[1;2S");
    KEY(CZ_KEY_F5, 0, 0, 0, "\x1b[15~");
    KEY(CZ_KEY_F10, 0, 0, 0, "\x1b[21~");
    KEY(CZ_KEY_F12, CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_SHIFT, 0, 0, "\x1b[24;8~");
    KEY(CZ_KEY_SPACE, 0, ' ', 0, " ");
    KEY(CZ_KEY_SPACE, CZ_MOD_CTRL, ' ', 0, "");
    KEY(CZ_KEY_E, 0, 0xE9, 0, "\xc3\xa9");
    KEY(CZ_KEY_VOLUMEUP, 0, 0, 0, "");
    KEY(CZ_KEY_LEFTSHIFT, CZ_MOD_SHIFT, 0, 0, "");
    KEY(CZ_KEY_KP7, CZ_MOD_SYM, '7', 0, "7");
    /* Ctrl+Space / Ctrl+2 really produce one NUL byte */
    char out[8];
    cz_key_event_t ev = { CZ_KEY_SPACE, CZ_KEY_PRESSED, CZ_MOD_CTRL, ' ', 0 };
    CHECK(cz_term_key_to_bytes(&ev, out) == 1 && out[0] == 0);
    ev.action = CZ_KEY_RELEASED;
    CHECK(cz_term_key_to_bytes(&ev, out) == 0);
    ev = (cz_key_event_t){ CZ_KEY_A, CZ_KEY_REPEAT, 0, 'a', 0 };
    CHECK(cz_term_key_to_bytes(&ev, out) == 1 && out[0] == 'a');
}

int test_transcripts(void);
int test_select(void);

int main(void)
{
    test_basic();
    test_wrap();
    test_cursor();
    test_origin_and_region();
    test_erase();
    test_tabs();
    test_sgr();
    test_modes_altscreen();
    test_replies();
    test_save_restore();
    test_osc_dcs();
    test_charsets();
    test_utf8();
    test_scrollback();
    test_rep_misc();
    test_resize();
    test_keys();
    int tf = test_transcripts() + test_select();
    printf("term: %d checks, %d failures; transcripts + selection: %d failures\n", checks, fails, tf);
    return (fails || tf) ? 1 : 0;
}
