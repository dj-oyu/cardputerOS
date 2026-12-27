/* Host unit tests for the portable shell core (services/shell/sh_*.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../services/shell/sh_core.h"

static int fails, checks;
#define CHECK(cond)                                                              \
    do {                                                                         \
        checks++;                                                                \
        if (!(cond)) {                                                           \
            fails++;                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                        \
    } while (0)
#define CHECK_STR(a, b)                                                          \
    do {                                                                         \
        checks++;                                                                \
        const char *_a = (a), *_b = (b);                                         \
        if (!_a || strcmp(_a, _b) != 0) {                                        \
            fails++;                                                             \
            printf("FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__,         \
                   _a ? _a : "(null)", _b);                                      \
        }                                                                        \
    } while (0)

/* ---- key decoder ---------------------------------------------------------- */
static int decode(sh_keydec_t *d, const char *s, int *keys, int max)
{
    int n = 0;
    for (; *s || 0; s++) {
        int k = sh_keydec_feed(d, (unsigned char)*s);
        if (k != SH_KEY_NONE && n < max)
            keys[n++] = k;
    }
    return n;
}

static void test_keydec(void)
{
    sh_keydec_t d;
    int k[16], n;
    sh_keydec_reset(&d);
    n = decode(&d, "\x1b[A\x1b[B\x1b[C\x1b[D", k, 16);
    CHECK(n == 4 && k[0] == CZ_TTY_KEY_UP && k[1] == CZ_TTY_KEY_DOWN && k[2] == CZ_TTY_KEY_RIGHT &&
          k[3] == CZ_TTY_KEY_LEFT);
    n = decode(&d, "\x1bOH\x1bOF\x1b[H\x1b[F\x1b[1~\x1b[4~\x1b[7~\x1b[8~", k, 16);
    CHECK(n == 8 && k[0] == CZ_TTY_KEY_HOME && k[1] == CZ_TTY_KEY_END && k[2] == CZ_TTY_KEY_HOME &&
          k[3] == CZ_TTY_KEY_END && k[4] == CZ_TTY_KEY_HOME && k[5] == CZ_TTY_KEY_END &&
          k[6] == CZ_TTY_KEY_HOME && k[7] == CZ_TTY_KEY_END);
    n = decode(&d, "\x1b[3~\x1b[2~\x1b[5~\x1b[6~", k, 16);
    CHECK(n == 4 && k[0] == CZ_TTY_KEY_DELETE && k[1] == CZ_TTY_KEY_INSERT && k[2] == CZ_TTY_KEY_PGUP &&
          k[3] == CZ_TTY_KEY_PGDN);
    n = decode(&d, "\x1b[1;5C\x1b[1;5D\x1b" "b\x1b" "f\x1b\x7f", k, 16);
    CHECK(n == 5 && k[0] == CZ_TTY_KEY_WORD_RIGHT && k[1] == CZ_TTY_KEY_WORD_LEFT &&
          k[2] == CZ_TTY_KEY_WORD_LEFT && k[3] == CZ_TTY_KEY_WORD_RIGHT && k[4] == CZ_TTY_KEY_WORD_RUBOUT);
    n = decode(&d, "\x1bOP\x1b[15~\x1b[24~", k, 16);
    CHECK(n == 3 && k[0] == CZ_TTY_KEY_F1 && k[1] == CZ_TTY_KEY_F1 + 4 && k[2] == CZ_TTY_KEY_F12);
    /* Enter: CR, LF, CR LF -> one '\r' each; NUL ignored */
    n = decode(&d, "a\rb\nc\r\nd\r\r", k, 16);
    CHECK(n == 9 && k[0] == 'a' && k[1] == '\r' && k[2] == 'b' && k[3] == '\r' && k[4] == 'c' &&
          k[5] == '\r' && k[6] == 'd' && k[7] == '\r' && k[8] == '\r');
    n = decode(&d, "\n", k, 16);          /* LF right after CR: swallowed */
    CHECK(n == 0);
    n = decode(&d, "\n", k, 16);          /* a second LF is an Enter */
    CHECK(n == 1 && k[0] == '\r');
    n = decode(&d, "\x08\x7f", k, 16);
    CHECK(n == 2 && k[0] == CZ_TTY_KEY_BACKSPACE && k[1] == CZ_TTY_KEY_BACKSPACE);
    /* lone ESC needs a flush (timeout) */
    n = decode(&d, "\x1b", k, 16);
    CHECK(n == 0 && sh_keydec_pending(&d));
    CHECK(sh_keydec_flush(&d) == CZ_TTY_KEY_ESC && !sh_keydec_pending(&d));
    /* ESC ESC -> ESC key, then still pending */
    n = decode(&d, "\x1b\x1b[A", k, 16);
    CHECK(n == 2 && k[0] == CZ_TTY_KEY_ESC && k[1] == CZ_TTY_KEY_UP);
    /* unknown sequences are swallowed, following bytes survive */
    n = decode(&d, "\x1b[200~x\x1b[?1;2cy", k, 16);
    CHECK(n == 2 && k[0] == 'x' && k[1] == 'y');
    /* a control byte aborts a CSI sequence and is delivered */
    n = decode(&d, "\x1b[1\x03", k, 16);
    CHECK(n == 1 && k[0] == 3);
}

/* ---- line editor ----------------------------------------------------------- */
static char outbuf[65536];
static size_t outlen;
static void cap_write(void *ctx, const char *s, size_t n)
{
    (void)ctx;
    if (outlen + n < sizeof(outbuf)) {
        memcpy(outbuf + outlen, s, n);
        outlen += n;
        outbuf[outlen] = 0;
    }
}

static const char *const fake_cmds[] = { "echo", "edit", "exit", "cat", "cd", NULL };
static const char *const fake_files[] = { "/sd/music/", "/sd/my file.txt", "/sd/mail.txt", NULL };

static void fake_complete(void *ctx, const char *word, bool cmdpos, sh_compl_t *out)
{
    (void)ctx;
    size_t wl = strlen(word);
    const char *const *list = cmdpos ? fake_cmds : fake_files;
    for (int i = 0; list[i]; i++)
        if (strncmp(list[i], word, wl) == 0)
            sh_compl_add(out, list[i]);
}

/* Feed a byte string through decoder + editor; returns last status. */
static int feed(sh_ledit_t *e, sh_keydec_t *d, const char *s)
{
    int st = SH_LE_MORE;
    for (; *s; s++) {
        int k = sh_keydec_feed(d, (unsigned char)*s);
        if (k == SH_KEY_NONE)
            continue;
        st = sh_ledit_feed(e, k);
        if (st != SH_LE_MORE)
            break;
    }
    return st;
}

static int edit_line(const char *input, char *buf, size_t cap, sh_hist_t *h, int cols)
{
    sh_ledit_t e;
    sh_keydec_t d;
    sh_keydec_reset(&d);
    outlen = 0;
    outbuf[0] = 0;
    sh_ledit_init(&e, buf, cap, "$ ", cols, 0, h, cap_write, NULL);
    e.complete = fake_complete;
    sh_ledit_start(&e);
    int st = feed(&e, &d, input);
    sh_ledit_done(&e);
    return st;
}

static void test_ledit(void)
{
    char buf[128];
    sh_hist_t h;
    memset(&h, 0, sizeof(h));
    CHECK(edit_line("hello\r", buf, sizeof(buf), &h, 80) == SH_LE_DONE);
    CHECK_STR(buf, "hello");
    CHECK(h.count == 1);
    edit_line("hello\x1b[D\x1b[DX\x01Y\x05\x7f\r", buf, sizeof(buf), &h, 80);
    CHECK_STR(buf, "YhelXl");
    edit_line("one two three\x17\r", buf, sizeof(buf), &h, 80);        /* Ctrl+W */
    CHECK_STR(buf, "one two ");
    edit_line("one two\x01\x0b\r", buf, sizeof(buf), &h, 80);          /* Ctrl+A Ctrl+K */
    CHECK_STR(buf, "");
    edit_line("abc def\x02\x02\x15X\r", buf, sizeof(buf), &h, 80);     /* Ctrl+B x2, Ctrl+U */
    CHECK_STR(buf, "Xef");
    edit_line("abc def\x15xy\x19\r", buf, sizeof(buf), &h, 80);        /* Ctrl+U then Ctrl+Y */
    CHECK_STR(buf, "xyabc def");
    edit_line("abcd\x1b[H\x1b[3~\x1b[F\x1b[D\x04\r", buf, sizeof(buf), &h, 80);   /* Home Del End Left ^D */
    CHECK_STR(buf, "bc");
    edit_line("foo bar baz\x1b[1;5D\x1b[1;5DX\r", buf, sizeof(buf), &h, 80);      /* word left */
    CHECK_STR(buf, "foo Xbar baz");
    edit_line("a b\x1b" "b\x1b" "fZ\r", buf, sizeof(buf), &h, 80);
    CHECK_STR(buf, "a bZ");
    /* UTF-8: backspace removes the whole code point */
    edit_line("x\xc3\xa9\x7f\r", buf, sizeof(buf), &h, 80);
    CHECK_STR(buf, "x");
    /* Ctrl+C / Ctrl+D */
    CHECK(edit_line("abc\x03", buf, sizeof(buf), &h, 80) == SH_LE_INTR);
    CHECK_STR(buf, "");
    CHECK(strstr(outbuf, "^C\r\n") != NULL);
    CHECK(edit_line("\x04", buf, sizeof(buf), &h, 80) == SH_LE_EOF);
    CHECK(edit_line("ab\x04", buf, sizeof(buf), &h, 80) == SH_LE_MORE);  /* not empty: no EOF */

    /* the terminal gets narrower: "$ " + 60 characters at 80 columns are 3 rows at 30 */
    {
        sh_ledit_t e;
        sh_keydec_t d;
        sh_keydec_reset(&d);
        sh_ledit_init(&e, buf, sizeof(buf), "$ ", 80, 0, &h, cap_write, NULL);
        sh_ledit_start(&e);
        feed(&e, &d, "012345678901234567890123456789012345678901234567890123456789");
        outlen = 0;
        sh_ledit_resize(&e, 80);                     /* the same width: nothing */
        CHECK(outlen == 0);
        sh_ledit_resize(&e, 30);
        outbuf[outlen] = 0;
        CHECK(strstr(outbuf, "\x1b[2A\r\x1b[J\r$ ") == outbuf);
        outlen = 0;
        sh_ledit_resize(&e, 100);                    /* wider: one row */
        outbuf[outlen] = 0;
        CHECK(strstr(outbuf, "\r\x1b[J\r$ 0123") == outbuf);
        sh_ledit_done(&e);
    }

    /* history: up/down, Ctrl+P/N, saved line restored */
    sh_hist_t h2;
    memset(&h2, 0, sizeof(h2));
    sh_hist_add(&h2, "first");
    sh_hist_add(&h2, "second");
    sh_hist_add(&h2, "second");        /* duplicate of last: ignored */
    sh_hist_add(&h2, "");              /* empty: ignored */
    sh_hist_add(&h2, " secret");       /* leading space: ignored */
    CHECK(h2.count == 2);
    edit_line("\x1b[A\r", buf, sizeof(buf), &h2, 80);
    CHECK_STR(buf, "second");
    edit_line("\x1b[A\x1b[A\x1b[A\r", buf, sizeof(buf), &h2, 80);
    CHECK_STR(buf, "first");
    edit_line("draft\x10\x10\x0e\x0e\r", buf, sizeof(buf), &h2, 80);   /* ^P^P^N^N */
    CHECK_STR(buf, "draft");
    edit_line("\x1b[A\x1b[A\x1b[B!\r", buf, sizeof(buf), &h2, 80);
    CHECK_STR(buf, "draft!");          /* "draft" was recorded above, most recent first */
    for (int i = 0; i < 60; i++) {
        char l[16];
        snprintf(l, sizeof(l), "cmd%d", i);
        sh_hist_add(&h2, l);
    }
    CHECK(h2.count == SH_HIST_MAX);
    CHECK_STR(h2.items[SH_HIST_MAX - 1], "cmd59");
    CHECK_STR(h2.items[0], "cmd10");
    sh_hist_clear(&h2);
    CHECK(h2.count == 0);
    sh_hist_clear(&h);

    /* buffer limit */
    char small[6];
    edit_line("abcdefgh\r", small, sizeof(small), NULL, 80);
    CHECK_STR(small, "abcde");

    /* tab completion */
    edit_line("ec\t\r", buf, sizeof(buf), NULL, 80);
    CHECK_STR(buf, "echo ");
    edit_line("ed\tfoo\r", buf, sizeof(buf), NULL, 80);
    CHECK_STR(buf, "edit foo");
    edit_line("e\t\r", buf, sizeof(buf), NULL, 80);            /* ambiguous: list */
    CHECK_STR(buf, "e");
    CHECK(strstr(outbuf, "echo") && strstr(outbuf, "edit") && strstr(outbuf, "exit"));
    edit_line("c\t\r", buf, sizeof(buf), NULL, 80);            /* cat, cd: no common ext */
    CHECK_STR(buf, "c");
    edit_line("cat /sd/mu\t\r", buf, sizeof(buf), NULL, 80);
    CHECK_STR(buf, "cat /sd/music/");
    edit_line("cat /sd/my\t\r", buf, sizeof(buf), NULL, 80);
    CHECK_STR(buf, "cat /sd/my\\ file.txt ");
    edit_line("cat \"/sd/my\t\r", buf, sizeof(buf), NULL, 80);
    CHECK_STR(buf, "cat \"/sd/my file.txt\" ");
    edit_line("cat /sd/m\t\r", buf, sizeof(buf), NULL, 80);    /* common prefix /sd/m: list */
    CHECK(strstr(outbuf, "music/") && strstr(outbuf, "mail.txt"));
    edit_line("echo x; ca\t\r", buf, sizeof(buf), NULL, 80);   /* command position after ; */
    CHECK_STR(buf, "echo x; cat ");

    /* horizontal scrolling on a narrow terminal: never writes past the edge */
    edit_line("0123456789abcdefghijklmnopqrstuvwxyz\r", buf, sizeof(buf), NULL, 20);
    CHECK_STR(buf, "0123456789abcdefghijklmnopqrstuvwxyz");
    {
        /* last refresh shows the tail of the line */
        const char *last = NULL, *p = outbuf;
        while ((p = strstr(p, "\r$ ")))
            last = p++;
        CHECK(last && strncmp(last, "\r$ ", 3) == 0);
        if (last) {
            const char *end = strstr(last, "\x1b[K");
            CHECK(end && end - (last + 3) <= 20 - 2 - 1);
            CHECK(end && end[-1] == 'z');
        }
    }

    CHECK(sh_visible_width("\x1b[1;32mab\x1b[0m:c") == 4);
    CHECK(sh_visible_width("\xc3\xa9t\xc3\xa9") == 3);
    CHECK(sh_visible_width("\x1b]0;title\x07$ ") == 2);
}

/* ---- tokenizer --------------------------------------------------------------- */
static int last_status = 7;
static const char *lookup(void *ctx, const char *name, char *tmp, size_t tmplen)
{
    (void)ctx;
    if (!strcmp(name, "X")) return "ex";
    if (!strcmp(name, "SP")) return "a b";
    if (!strcmp(name, "HOME")) return "/sd";
    if (!strcmp(name, "?")) {
        snprintf(tmp, tmplen, "%d", last_status);
        return tmp;
    }
    return NULL;
}

static char store[4096];

static int parse1(const char *line, sh_cmd_t *c, const char **err)
{
    const char *p = line;
    return sh_parse_next(&p, c, store, sizeof(store), lookup, NULL, err);
}

static void test_pipes_glob(void)
{
    sh_cmd_t c;
    const char *err;
    /* pipes and < */
    const char *p = "ls -l | grep \"a|b\" | wc -l > n.txt; cat < in.txt | sort";
    int seps[8], n = 0;
    char in[16] = "";
    while (sh_parse_next(&p, &c, store, sizeof(store), lookup, NULL, &err) == 1 && n < 8) {
        if (n == 1)
            CHECK_STR(c.argv[1], "a|b");
        if (n == 2)
            CHECK(c.redir == SH_REDIR_TRUNC && !strcmp(c.redir_path, "n.txt"));
        if (n == 3 && c.in_path)
            snprintf(in, sizeof(in), "%s", c.in_path);
        seps[n++] = c.sep;
    }
    CHECK(n == 5);
    CHECK(seps[0] == SH_SEP_PIPE && seps[1] == SH_SEP_PIPE && seps[2] == SH_SEP_SEQ && seps[3] == SH_SEP_PIPE &&
          seps[4] == SH_SEP_END);
    CHECK_STR(in, "in.txt");
    CHECK(parse1("sort<a>b", &c, &err) == 1 && c.argc == 1 && !strcmp(c.in_path, "a") && !strcmp(c.redir_path, "b"));
    /* wildcards: marks only with SH_PARSE_GLOB, and only on unquoted * ? [ */
    p = "ls *.mp3 '*.txt' \"a?\" b\\* x[0-9]";
    CHECK(sh_parse_next_ex(&p, &c, store, sizeof(store), lookup, NULL, &err, SH_PARSE_GLOB) == 1 && c.argc == 6);
    CHECK(sh_has_glob(c.argv[1]) && !sh_has_glob(c.argv[2]) && !sh_has_glob(c.argv[3]) && !sh_has_glob(c.argv[4]) &&
          sh_has_glob(c.argv[5]));
    CHECK_STR(c.argv[2], "*.txt");
    CHECK_STR(c.argv[4], "b*");
    CHECK(sh_glob_match(c.argv[1], "song.mp3") && !sh_glob_match(c.argv[1], "song.mp4") &&
          !sh_glob_match(c.argv[1], ".hidden.mp3"));
    CHECK(sh_glob_match(c.argv[5], "x7") && !sh_glob_match(c.argv[5], "xa") && !sh_glob_match(c.argv[5], "x77"));
    char w[32];
    strcpy(w, c.argv[1]);
    sh_glob_strip(w);
    CHECK_STR(w, "*.mp3");
    p = "x A=*";                              /* marks in assignments too; the shell strips them */
    CHECK(sh_parse_next_ex(&p, &c, store, sizeof(store), lookup, NULL, &err, SH_PARSE_GLOB) == 1);
    /* the matcher alone: a marked pattern is built by hand */
    static const struct { const char *pat, *name; bool ok; } m[] = {
        { "\x01*", "abc", true }, { "\x01*", ".abc", false }, { ".\x01*", ".abc", true },
        { "a\x01?c", "abc", true }, { "a\x01?c", "ac", false }, { "a\x01?c", "a\xc3\xa9" "c", true },
        { "\x01[!a]x", "bx", true }, { "\x01[!a]x", "ax", false }, { "\x01[]]", "]", true },
        { "\x01*.\x01[mf]\x01*", "a.flac", true }, { "\x01*.\x01[mf]\x01*", "a.wav", false },
        { "a\x01*b\x01*c", "axxbyyc", true }, { "a\x01*b\x01*c", "axxbyy", false },
        { "*", "abc", false }, { "*", "*", true }, { "\x01[ab", "[ab", true },
    };
    for (size_t i = 0; i < sizeof(m) / sizeof(m[0]); i++)
        CHECK(sh_glob_match(m[i].pat, m[i].name) == m[i].ok);
}

static void test_parse(void)
{
    sh_cmd_t c;
    const char *err;
    CHECK(parse1("echo \"a b\" 'c d' e\\ f", &c, &err) == 1);
    CHECK(c.argc == 4);
    CHECK_STR(c.argv[1], "a b");
    CHECK_STR(c.argv[2], "c d");
    CHECK_STR(c.argv[3], "e f");
    CHECK(c.argv[4] == NULL && c.sep == SH_SEP_END && c.redir == SH_REDIR_NONE);

    CHECK(parse1("echo $X ${X}y \"[$X]\" '$X' \\$X $? $SP", &c, &err) == 1);
    CHECK(c.argc == 8);
    CHECK_STR(c.argv[1], "ex");
    CHECK_STR(c.argv[2], "exy");
    CHECK_STR(c.argv[3], "[ex]");
    CHECK_STR(c.argv[4], "$X");
    CHECK_STR(c.argv[5], "$X");
    CHECK_STR(c.argv[6], "7");
    CHECK_STR(c.argv[7], "a b");          /* no field splitting */

    CHECK(parse1("echo $UNSET \"\" x", &c, &err) == 1);
    CHECK(c.argc == 3);                   /* unquoted empty expansion dropped */
    CHECK_STR(c.argv[1], "");
    CHECK_STR(c.argv[2], "x");

    CHECK(parse1("A=1 B=\"two words\" cmd C=3", &c, &err) == 1);
    CHECK(c.nassign == 2 && c.argc == 4);
    CHECK_STR(c.argv[1], "B=two words");
    CHECK(parse1("echo a=b", &c, &err) == 1 && c.nassign == 0);
    CHECK(parse1("'A'=1", &c, &err) == 1 && c.nassign == 0);
    CHECK(parse1("1A=1", &c, &err) == 1 && c.nassign == 0);

    CHECK(parse1("echo hi > out.txt", &c, &err) == 1);
    CHECK(c.argc == 2 && c.redir == SH_REDIR_TRUNC);
    CHECK_STR(c.redir_path, "out.txt");
    CHECK(parse1("echo hi>>\"my log\"", &c, &err) == 1);
    CHECK(c.argc == 2 && c.redir == SH_REDIR_APPEND);
    CHECK_STR(c.redir_path, "my log");
    CHECK_STR(c.argv[1], "hi");

    CHECK(parse1("echo '#x' a#b # comment ; echo no", &c, &err) == 1);
    CHECK(c.argc == 3 && c.sep == SH_SEP_END);
    CHECK_STR(c.argv[1], "#x");
    CHECK_STR(c.argv[2], "a#b");

    CHECK(parse1("cd ~ ~/music a~", &c, &err) == 1);
    CHECK_STR(c.argv[1], "/sd");
    CHECK_STR(c.argv[2], "/sd/music");
    CHECK_STR(c.argv[3], "a~");

    /* sequences */
    const char *p = "echo a; echo b && false || echo c;";
    int seps[8], n = 0;
    while (sh_parse_next(&p, &c, store, sizeof(store), lookup, NULL, &err) == 1 && n < 8)
        seps[n++] = c.sep;
    CHECK(n == 4);
    CHECK(seps[0] == SH_SEP_SEQ && seps[1] == SH_SEP_AND && seps[2] == SH_SEP_OR && seps[3] == SH_SEP_SEQ);
    p = "   ";
    CHECK(sh_parse_next(&p, &c, store, sizeof(store), lookup, NULL, &err) == 0);
    /* background: & ends one command; && still means "and" */
    p = "sleep 1 & echo a&&echo b &";
    n = 0;
    while (sh_parse_next(&p, &c, store, sizeof(store), lookup, NULL, &err) == 1 && n < 8)
        seps[n++] = c.sep;
    CHECK(n == 3);
    CHECK(seps[0] == SH_SEP_BG && seps[1] == SH_SEP_AND && seps[2] == SH_SEP_BG);
    CHECK(parse1("A=1 cmd x>f &", &c, &err) == 1);
    CHECK(c.sep == SH_SEP_BG && c.nassign == 1 && c.argc == 3 && c.redir == SH_REDIR_TRUNC);
    CHECK_STR(c.redir_path, "f");
    CHECK(parse1("echo 'a & b' a\\&b", &c, &err) == 1);
    CHECK(c.argc == 3 && c.sep == SH_SEP_END);
    CHECK_STR(c.argv[1], "a & b");
    CHECK_STR(c.argv[2], "a&b");

    /* errors */
    CHECK(parse1("echo \"abc", &c, &err) == -1 && err);
    CHECK(parse1("echo 'abc", &c, &err) == -1);
    CHECK(parse1("ls |", &c, &err) == -1 && strstr(err, "|"));
    CHECK(parse1("| ls", &c, &err) == -1 && strstr(err, "|"));
    CHECK(parse1("ls | ; x", &c, &err) == -1);
    /* background */
    CHECK(parse1("sleep 1 &", &c, &err) == 1 && c.sep == SH_SEP_BG && c.argc == 2);
    CHECK(parse1("echo 'a&b' \"c&\" d\\&", &c, &err) == 1 && c.sep == SH_SEP_END && c.argc == 4);
    CHECK_STR(c.argv[1], "a&b");
    CHECK_STR(c.argv[3], "d&");
    CHECK(parse1("&", &c, &err) == -1 && strstr(err, "&"));
    CHECK(parse1("; &", &c, &err) == 1);
    CHECK(parse1("ls | &", &c, &err) == -1);
    CHECK(parse1("ls &> f", &c, &err) == -1 && strstr(err, "&>"));
    CHECK(parse1("ls >& f", &c, &err) == -1);
    CHECK(parse1("cat <", &c, &err) == -1);
    CHECK(parse1("< f", &c, &err) == -1);
    CHECK(parse1("echo >", &c, &err) == -1);
    CHECK(parse1("> f", &c, &err) == -1);
    CHECK(parse1("&& echo", &c, &err) == -1);
    CHECK(parse1("echo ${X", &c, &err) == -1);
    {
        char tiny[8];
        const char *q = "echo abcdefghijkl";
        CHECK(sh_parse_next(&q, &c, tiny, sizeof(tiny), lookup, NULL, &err) == -1 && strstr(err, "long"));
    }
    {
        char big[400];
        strcpy(big, "x");
        for (int i = 0; i < 70; i++)
            strcat(big, " a");
        CHECK(parse1(big, &c, &err) == -1 && strstr(err, "many"));
    }
    /* $'...' ANSI-C quoting */
    CHECK(parse1("echo $'a\\x3bb\\n' $'it\\'s' x$'\\e'y", &c, &err) == 1);
    CHECK_STR(c.argv[1], "a;b\n");
    CHECK_STR(c.argv[2], "it's");
    CHECK_STR(c.argv[3], "x\x1by");
    CHECK(parse1("echo $'abc", &c, &err) == -1);
    /* escapes inside double quotes */
    CHECK(parse1("echo \"a\\\"b\\\\c\\$d\\n\"", &c, &err) == 1);
    CHECK_STR(c.argv[1], "a\"b\\c$d\\n");
}

/* ---- paths / time --------------------------------------------------------------- */
static void test_path_time(void)
{
    char out[256];
    CHECK(sh_path_join(out, sizeof(out), "/sd", "music") == 0);
    CHECK_STR(out, "/sd/music");
    sh_path_join(out, sizeof(out), "/sd/a", "../b/./c//");
    CHECK_STR(out, "/sd/b/c");
    sh_path_join(out, sizeof(out), "/", "..");
    CHECK_STR(out, "/");
    sh_path_join(out, sizeof(out), "/x", "/abs/../y");
    CHECK_STR(out, "/y");
    sh_path_join(out, sizeof(out), "/sd", ".");
    CHECK_STR(out, "/sd");
    sh_path_join(out, sizeof(out), "/sd", "");
    CHECK_STR(out, "/sd");
    sh_path_join(out, sizeof(out), "/sd/x", "../../..");
    CHECK_STR(out, "/");
    CHECK(sh_path_join(out, 8, "/", "abcdefghij") == -1);
    CHECK_STR(sh_basename("/sd/a.txt"), "a.txt");
    CHECK_STR(sh_basename("a.txt"), "a.txt");

    char t[20];
    sh_time_format(0, t);
    CHECK_STR(t, "1970-01-01 00:00:00");
    sh_time_format(951782400, t);
    CHECK_STR(t, "2000-02-29 00:00:00");
    long long v;
    CHECK(sh_time_parse("2026-12-19 10:22:33", &v) == 0);
    sh_time_format(v, t);
    CHECK_STR(t, "2026-12-19 10:22:33");
    CHECK(sh_time_parse("2026-12-19T10:22", &v) == 0);
    sh_time_format(v, t);
    CHECK_STR(t, "2026-12-19 10:22:00");
    CHECK(sh_time_parse("2026-13-19 10:22:33", &v) == -1);
    CHECK(sh_time_parse("yesterday", &v) == -1);
    CHECK(sh_time_parse("2026-12-19 10:22:33 junk", &v) == -1);

    CHECK(sh_parse_seconds("1") == 1000);
    CHECK(sh_parse_seconds("0.25") == 250);
    CHECK(sh_parse_seconds("1.5s") == 1500);
    CHECK(sh_parse_seconds("x") == -1);
    CHECK(sh_parse_seconds("") == -1);
    CHECK(sh_valid_name("A_1", 3) && !sh_valid_name("1A", 2) && !sh_valid_name("a-b", 3));
}

/* ---- lists: what an '&' sends to the background -------------------------------- */
static void test_list(void)
{
    static const struct { const char *line; const char *text[4]; bool bg[4]; int n; } t[] = {
        { "a & b", { "a ", " b" }, { true, false }, 2 },
        { "a && b | c || d & e; f &", { "a && b | c || d ", " e", " f " }, { true, false, true }, 3 },
        { "echo '&' \"; &\" x\\&y; z", { "echo '&' \"; &\" x\\&y", " z" }, { false, false }, 2 },
        { "X=$Y a > f & # b &", { "X=$Y a > f " }, { true }, 1 },
        { "  ", { 0 }, { 0 }, 0 },
    };
    char store[256];
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        const char *p = t[i].line, *err;
        int n = 0, r;
        for (;;) {
            const char *s = p;
            size_t len;
            bool bg;
            r = sh_parse_list(&p, &len, &bg, store, sizeof(store), &err);
            if (r != 1 || n == t[i].n)
                break;
            CHECK(len == strlen(t[i].text[n]) && !strncmp(s, t[i].text[n], len) && bg == t[i].bg[n]);
            n++;
        }
        /* a trailing comment is an empty command */
        CHECK(n == t[i].n && (r == 0 || strchr(t[i].line, '#')));
    }
    const char *p = "a && \"b", *err = NULL;
    size_t len;
    bool bg;
    CHECK(sh_parse_list(&p, &len, &bg, store, sizeof(store), &err) == -1 && err);
}

/* output of a job above the line being edited */
static void test_hide_show(void)
{
    char buf[64];
    sh_ledit_t e;
    sh_keydec_t d;
    sh_keydec_reset(&d);
    sh_ledit_init(&e, buf, sizeof(buf), "$ ", 80, 0, NULL, cap_write, NULL);
    sh_ledit_start(&e);
    feed(&e, &d, "abc\x1b[D");
    outlen = 0;
    sh_ledit_hide(&e);
    outbuf[outlen] = 0;
    CHECK_STR(outbuf, "\r\x1b[K");
    outlen = 0;
    sh_ledit_show(&e);
    outbuf[outlen] = 0;
    CHECK_STR(outbuf, "\r$ abc\x1b[K\r\x1b[4C");
    sh_ledit_done(&e);
    sh_ledit_init(&e, buf, sizeof(buf), "Password: ", 80, SH_LE_NOECHO, NULL, cap_write, NULL);
    outlen = 0;
    sh_ledit_show(&e);
    outbuf[outlen] = 0;
    CHECK_STR(outbuf, "Password: ");
    sh_ledit_done(&e);
}

int main(void)
{
    test_list();
    test_hide_show();
    test_keydec();
    test_ledit();
    test_parse();
    test_pipes_glob();
    test_path_time();
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
