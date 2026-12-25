/* Host render harness: runs gui/term/term.c + glyphs.c on the host with a
 * minimal software gfx (real cz_font_6x8 data) and mock kernel services,
 * feeds a transcript and dumps the 320x170 RGB565 frame buffer.
 *   render_host <out.rgb565> <fullscreen 0|1> <file>...   ("-" = demo)
 * png.py converts the dump to a PNG for visual inspection.               */
#include <cz/term_vt.h>
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/board.h>
#include <cz/clipboard.h>
#include <cz/ui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- mock kernel ------------------------------------------------------------ */
cz_thread_t *cz_thread_create(const char *n, cz_thread_fn fn, void *a, size_t s, int p) { return NULL; }
void cz_thread_join(cz_thread_t *t) {}
void cz_sem_init(cz_sem_t *s, int v) { s->count = v; }
int  cz_sem_wait(cz_sem_t *s, int t) { return 0; }
void cz_sem_post(cz_sem_t *s) { s->count++; }
void cz_waitq_init(cz_waitq_t *w) { cz_list_init(&w->waiters); }
int  cz_waitq_wait(cz_waitq_t *w, int t) { return -CZ_ETIMEDOUT; }
void cz_waitq_wake_all(cz_waitq_t *w) {}
void cz_sleep_ms(u32 ms) {}
void cz_yield(void) {}
static u64 now_ms;
u64  cz_time_ms(void) { return now_ms; }
u64  cz_time_us(void) { return 0; }
int  cz_waitq_wait_until(cz_waitq_t *w, u64 dl) { return -CZ_ETIMEDOUT; }
cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) {}
void cz_log(int l, const char *tag, const char *fmt, ...) {}
int  cz_setting_get_int(const char *k, int d) { return d; }
/* ---- mock UI ------------------------------------------------------------------ */
static char toast[64];
static bool confirm_answer;
static int  confirms;
void cz_ui_toast(const char *m, int ms) { snprintf(toast, sizeof(toast), "%s", m); }
bool cz_ui_confirm(const char *t, const char *m) { confirms++; return confirm_answer; }
const cz_theme_t *cz_theme(void)
{
    static const cz_theme_t t = { .sel_bg = CZ_RGB(0x20, 0x50, 0xA0), .sel_fg = CZ_RGB(0xFF, 0xFF, 0xFF) };
    return &t;
}
static int lcd_x, lcd_y;
void cz_ui_set_lcd_view(int x, int y) { lcd_x = x; lcd_y = y; }
int  cz_pm_state(void) { return CZ_PM_ACTIVE; }

/* ---- mock gfx (only what the terminal uses) --------------------------------- */
static u16 fb[CZ_LCD_WIDTH * CZ_LCD_HEIGHT];
static bool larger;             /* resize_test: a screen larger than fb */
static int oob;

void cz_gfx_pixel(int x, int y, cz_color_t c)
{
    if (larger && x >= 0 && y >= 0 && x < 960 && y < 512)
        return;
    if (x < 0 || y < 0 || x >= CZ_LCD_WIDTH || y >= CZ_LCD_HEIGHT) {
        oob++;
        return;
    }
    fb[y * CZ_LCD_WIDTH + x] = c;
}
void cz_gfx_fill_rect(int x, int y, int w, int h, cz_color_t c)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            cz_gfx_pixel(x + i, y + j, c);
}
void cz_gfx_hline(int x, int y, int w, cz_color_t c) { cz_gfx_fill_rect(x, y, w, 1, c); }
void cz_gfx_vline(int x, int y, int h, cz_color_t c) { cz_gfx_fill_rect(x, y, 1, h, c); }
void cz_gfx_rect(int x, int y, int w, int h, cz_color_t c)
{
    cz_gfx_hline(x, y, w, c);
    cz_gfx_hline(x, y + h - 1, w, c);
    cz_gfx_vline(x, y, h, c);
    cz_gfx_vline(x + w - 1, y, h, c);
}
void cz_gfx_present(void) {}

static const u8 *find1(const cz_font_t *f, u32 cp)
{
    int gb = f->height * ((f->width + 7) / 8);
    if (cp >= f->first && cp <= f->last && f->bitmap)
        return f->bitmap + (cp - f->first) * gb;
    int lo = 0, hi = (int)f->ext_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (f->ext_cp[mid] == cp)
            return f->ext_bitmap + mid * gb;
        if (f->ext_cp[mid] < cp)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return NULL;
}
/* the glyph of cp in f or its fallbacks; *in = the font that has it */
static const u8 *find(const cz_font_t *f, u32 cp, const cz_font_t **in)
{
    for (int d = 0; f && d < 4; d++, f = f->fallback) {
        const u8 *b = find1(f, cp);
        if (b) {
            *in = f;
            return b;
        }
    }
    return NULL;
}
bool cz_font_has(const cz_font_t *f, u32 cp) { const cz_font_t *in; return find(f, cp, &in) != NULL; }
bool cz_font_lookup(const cz_font_t *f, u32 cp, cz_glyph_t *g)
{
    const cz_font_t *in = f;
    const u8 *b = find(f, cp, &in);
    g->bits = b;
    g->w = b ? in->width : f->width;
    g->h = b ? in->height : f->height;
    g->adv = g->w;
    g->dy = b ? (i8)(f->baseline - in->baseline) : 0;
    return b != NULL;
}
void cz_gfx_glyph(int x, int y, u32 cp, const cz_font_t *f, cz_color_t fg, cz_color_t bg)
{
    const cz_font_t *in = f;
    const u8 *b = find(f, cp, &in);
    int bpr = (in->width + 7) / 8;
    for (int j = 0; j < in->height; j++)
        for (int i = 0; i < in->width; i++) {
            bool on = b && (b[j * bpr + i / 8] & (0x80 >> (i % 8)));
            if (on)
                cz_gfx_pixel(x + i, y + j, fg);
            else if (fg != bg)
                cz_gfx_pixel(x + i, y + j, bg);
        }
}

static const char demo[] =
    "\x1b[1;32mpi@cz\x1b[0m:\x1b[1;34m~\x1b[0m$ ls --color\r\n"
    "\x1b[1;34mbin\x1b[0m  \x1b[1;34metc\x1b[0m  \x1b[1;32mrun.sh\x1b[0m  \x1b[1;36mlink\x1b[0m  notes.txt  "
    "\x1b[1;31mpkg.tar.gz\x1b[0m\r\n"
    "SGR: \x1b[1mbold\x1b[0m \x1b[2mdim\x1b[0m \x1b[4munder\x1b[0m \x1b[7mreverse\x1b[0m "
    "\x1b[9mstrike\x1b[0m \x1b[3mitalic\x1b[0m\r\n"
    "\x1b[30m0\x1b[31m1\x1b[32m2\x1b[33m3\x1b[34m4\x1b[35m5\x1b[36m6\x1b[37m7"
    "\x1b[90m8\x1b[91m9\x1b[92mA\x1b[93mB\x1b[94mC\x1b[95mD\x1b[96mE\x1b[97mF\x1b[0m "
    "\x1b[41m \x1b[42m \x1b[43m \x1b[44m \x1b[45m \x1b[46m \x1b[47m \x1b[0m "
    "\x1b[38;5;208m256\x1b[0m \x1b[38;2;255;105;180mtrue\x1b[0m\r\n"
    "┌──┬──┐ ╔══╦══╗ ┏━━┳━━┓ ╭──╮ ▁▂▃▄▅▆▇█ ⣿⠋⠙⠹ ░▒▓\r\n"
    "│ab│cd│ ║ab║cd║ ┃ab┃cd┃ │ok│ café naïve “q” 中文 😀\r\n"
    "└──┴──┘ ╚══╩══╝ ┗━━┻━━┛ ╰──╯ "
    "\x1b(0lqqwqqk x n x mqqvqqj\x1b(B \x1b[30;42m\xee\x82\xb0\x1b[0m\x1b[32m\xee\x82\xb0\x1b[0m ±°·\r\n"
    "The quick brown fox jumps over the lazy dog 0123456789\r\n"
    "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG !@#$%^&*()\r\n"
    "日本語のテスト：漢字・かな　ｶﾀｶﾅ \x1b[7m反転\x1b[0m \x1b[4m下線\x1b[0m 檸檬\r\n"
    "{}[]<>|\\/~`'\";:,.?-_=+  gjpqy  Il1| O0o  rn m  ,;:.\r\n"
    "\x1b[1;32mpi@cz\x1b[0m:\x1b[1;34m~\x1b[0m$ \x1b[7m \x1b[0m";

/* ---- copy mode with key and mouse events ------------------------------------------ */
static int fails, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static int key(cz_term_t *t, u16 code, u32 ch, u8 mods)
{
    char out[8];
    cz_key_event_t e = { .code = code, .ch = ch, .mods = mods, .action = CZ_KEY_PRESSED };
    int n = cz_term_handle_key(t, &e, out);
    e.action = CZ_KEY_RELEASED;
    cz_term_handle_key(t, &e, out);
    cz_term_render(t);
    return n;
}

static bool clip_is(const char *want)
{
    char *s = cz_clipboard_dup(NULL);
    bool ok = s && !strcmp(s, want);
    if (!ok)
        printf("  clipboard \"%s\", want \"%s\"\n", s ? s : "(empty)", want);
    free(s);
    return ok;
}

/* a press, a drag and a release at character cells of the 53x19 grid */
static void mouse(cz_term_t *t, int c0, int r0, int c1, int r1, int clicks)
{
    int ox = (CZ_LCD_WIDTH - 53 * 6) / 2 + 3, oy = 12 + (158 - 19 * 8) / 2 + 4;
    cz_term_pointer(t, ox + c0 * 6, oy + r0 * 8, CZ_PTR_LEFT, CZ_PTR_LEFT, 0, (u8)clicks, 0);
    if (c0 != c1 || r0 != r1)
        cz_term_pointer(t, ox + c1 * 6, oy + r1 * 8, CZ_PTR_LEFT, 0, 0, 0, 0);
    cz_term_pointer(t, ox + c1 * 6, oy + r1 * 8, 0, 0, CZ_PTR_LEFT, 0, 0);
    cz_term_render(t);
}

static int tty_get(cz_term_t *t, char *buf, size_t n)
{
    cz_tty_t *y = cz_term_tty(t);
    int k, got = 0;
    while (got < (int)n - 1 && (k = y->read(y, buf + got, CZ_MIN((size_t)7, n - 1 - got), 0)) > 0)
        got += k;
    buf[got] = 0;
    return got;
}

static int copy_test(const char *path)
{
    static char buf[70000];
    cz_term_t *t = cz_term_create(0, 12, 320, 158);
    char l[80];
    for (int i = 1; i <= 40; i++) {
        snprintf(l, sizeof(l), "row %d /sd/file-%d.txt\r\n", i, i);
        cz_term_feed(t, l, strlen(l));
    }
    cz_term_feed(t, "$ ", 2);
    cz_term_render(t);
    const u8 cs = CZ_MOD_CTRL | CZ_MOD_SHIFT;
    /* F Z X C are arrows; nothing reaches the program */
    CHECK(key(t, CZ_KEY_C, 'c', cs) == 0 && cz_term_copy_mode(t));
    CHECK(key(t, CZ_KEY_F, 'f', 0) == 0 && key(t, CZ_KEY_HOME, 0, CZ_MOD_FN) == 0);
    key(t, CZ_KEY_SPACE, ' ', 0);
    key(t, CZ_KEY_C, 'c', 0);
    key(t, CZ_KEY_RIGHT, 0, CZ_MOD_FN);
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(clip_is("row") && !cz_term_copy_mode(t) && !strcmp(toast, "Copied 3 characters"));
    CHECK(tty_get(t, buf, sizeof(buf)) == 0);
    /* into the scrollback, words, then whole lines; output meanwhile does not move the text */
    key(t, CZ_KEY_Y, 'y', CZ_MOD_FN);
    for (int i = 0; i < 25; i++)
        key(t, CZ_KEY_UP, 0, CZ_MOD_FN);
    CHECK(cz_term_view_offset(t) > 0);
    key(t, CZ_KEY_END, 0, CZ_MOD_FN);
    key(t, CZ_KEY_W, 'w', 0);
    cz_term_feed(t, "more\r\nmore\r\n", 12);
    cz_term_render(t);
    key(t, CZ_KEY_Y, 'y', 0);
    CHECK(clip_is("/sd/file-16.txt") && cz_term_view_offset(t) == 0);
    key(t, CZ_KEY_Y, 'y', CZ_MOD_FN);
    cz_term_feed(t, "1\r\n2\r\n3\r\n", 9);
    key(t, CZ_KEY_UP, 0, 0);
    key(t, CZ_KEY_L, 'l', 0);
    key(t, CZ_KEY_UP, 0, 0);
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(clip_is("$ more\nmore"));
    /* Esc: first the selection, then the mode */
    key(t, CZ_KEY_C, 'c', cs);
    key(t, CZ_KEY_SPACE, ' ', 0);
    key(t, CZ_KEY_ESC, 0x1b, 0);
    CHECK(cz_term_copy_mode(t));
    key(t, CZ_KEY_ESC, 0x1b, 0);
    CHECK(!cz_term_copy_mode(t));
    CHECK(key(t, CZ_KEY_F, 'f', 0) == 1);                 /* a letter again */
    key(t, CZ_KEY_C, 'c', cs);
    key(t, CZ_KEY_A, 'a', 0);
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(cz_clipboard_len() > 800);

    /* Shift + arrows select from the cursor, like a text editor */
    const u8 sf = CZ_MOD_SHIFT | CZ_MOD_FN;
    cz_term_feed(t, "\x1b[2J\x1b[Hone two\r\nabc def", 23);
    cz_term_render(t);
    CHECK(key(t, CZ_KEY_RIGHT, 0, sf) == 0 && !cz_term_copy_mode(t));       /* nothing there */
    CHECK(key(t, CZ_KEY_LEFT, 0, sf) == 0 && cz_term_copy_mode(t));
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_Z, 'z', 0);                                /* goes on without Shift and Fn */
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(clip_is("def") && !cz_term_copy_mode(t));
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_RIGHT, 0, sf);                             /* back by one */
    key(t, CZ_KEY_C, 3, CZ_MOD_CTRL);
    CHECK(clip_is("f") && !cz_term_copy_mode(t));
    key(t, CZ_KEY_HOME, 0, sf);
    key(t, CZ_KEY_Y, 'y', CZ_MOD_FN);
    CHECK(clip_is("abc def") && !cz_term_copy_mode(t));
    key(t, CZ_KEY_LEFT, 0, sf | CZ_MOD_CTRL);                /* a word */
    key(t, CZ_KEY_UP, 0, sf);
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(clip_is("two\nabc def"));
    key(t, CZ_KEY_HOME, 0, sf);
    key(t, CZ_KEY_LEFT, 0, sf);                              /* over the line end */
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(clip_is("o\nabc def"));
    key(t, CZ_KEY_LEFT, 0, sf);                              /* down to nothing: stays, says so */
    key(t, CZ_KEY_RIGHT, 0, sf);
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(cz_term_copy_mode(t) && !strncmp(toast, "Nothing selected", 16));
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_W, 'w', 0);                                /* the word under it */
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(clip_is("def"));
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_ESC, 0x1b, 0);                             /* one Esc leaves */
    CHECK(!cz_term_copy_mode(t) && tty_get(t, buf, sizeof(buf)) == 0);
    cz_term_feed(t, "\r\n\xe6\x97\xa5\xe6\x9c\xac", 8);
    cz_term_render(t);
    key(t, CZ_KEY_LEFT, 0, sf);                              /* a wide character is one step */
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(clip_is("\xe6\x9c\xac"));
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_LEFT, 0, sf);
    key(t, CZ_KEY_ENTER, '\r', 0);
    CHECK(clip_is("\n\xe6\x97\xa5\xe6\x9c\xac"));
    CHECK(key(t, CZ_KEY_UP, 0, sf) == 0 && !cz_term_copy_mode(t));          /* scrolls, as before */
    cz_term_scroll_view(t, CZ_TERM_SCROLL_LIVE);
    cz_term_feed(t, "\x1b[?1049h", 8);
    CHECK(key(t, CZ_KEY_LEFT, 0, sf) > 0 && !cz_term_copy_mode(t));         /* a full-screen program gets it */
    cz_term_feed(t, "\x1b[?1049l", 8);
    cz_term_render(t);

    /* mouse: drag, double and triple click, both directions, past the grid */
    cz_term_feed(t, "\x1b[2J\x1b[Hfirst line here\r\nsecond /tmp/x.c end\r\n", 43);
    cz_term_render(t);
    mouse(t, 6, 0, 9, 0, 1);
    CHECK(clip_is("line"));
    mouse(t, 5, 1, 6, 0, 1);
    CHECK(clip_is("line here\nsecond"));
    mouse(t, 9, 1, 9, 1, 2);
    CHECK(clip_is("/tmp/x.c"));
    now_ms += 100;
    mouse(t, 9, 1, 9, 1, 1);
    CHECK(clip_is("second /tmp/x.c end"));
    now_ms += 1000;
    mouse(t, 11, 0, 11, 0, 1);                            /* a plain click copies nothing */
    CHECK(clip_is("second /tmp/x.c end"));
    mouse(t, 0, 0, 60, 30, 1);
    CHECK(clip_is("first line here\nsecond /tmp/x.c end"));
    /* the wheel: history on the main screen, arrow keys on the alternate one */
    cz_term_pointer(t, 50, 50, 0, 0, 0, 0, 2);
    CHECK(cz_term_view_offset(t) == 6);
    cz_term_pointer(t, 50, 50, 0, 0, 0, 0, -2);
    CHECK(cz_term_view_offset(t) == 0 && tty_get(t, buf, sizeof(buf)) == 0);
    cz_term_feed(t, "\x1b[?1049h", 8);
    cz_term_pointer(t, 50, 50, 0, 0, 0, 0, 1);
    CHECK(tty_get(t, buf, sizeof(buf)) == 9 && !strcmp(buf, "\x1b[A\x1b[A\x1b[A"));
    cz_term_feed(t, "\x1b[?1049l", 8);

    /* paste: a question for several lines unless the program asked for brackets */
    cz_clipboard_set("one", 3);
    key(t, CZ_KEY_V, 'v', CZ_MOD_FN);
    CHECK(tty_get(t, buf, sizeof(buf)) == 3 && !strcmp(buf, "one") && !confirms);
    cz_clipboard_set("a\nb\x1b[31m\n", 9);
    key(t, CZ_KEY_V, 'v', cs);
    CHECK(tty_get(t, buf, sizeof(buf)) == 0 && confirms == 1);
    confirm_answer = true;
    cz_term_pointer(t, 50, 50, CZ_PTR_MIDDLE, CZ_PTR_MIDDLE, 0, 1, 0);
    CHECK(tty_get(t, buf, sizeof(buf)) == 8 && !strcmp(buf, "a\rb[31m\r") && confirms == 2);
    cz_term_feed(t, "\x1b[?2004h", 8);
    key(t, CZ_KEY_V, 'v', cs);
    CHECK(tty_get(t, buf, sizeof(buf)) == 20 && !strcmp(buf, "\x1b[200~a\rb[31m\r\x1b[201~") && confirms == 2);
    cz_term_feed(t, "\x1b[?2004l", 8);
    /* longer than the input queue; typed keys come after it, Ctrl+C drops the rest */
    char *big = malloc(60000);
    memset(big, 'p', 60000);
    cz_term_paste(t, big, 60000);
    cz_term_input(t, "K", 1);
    CHECK(tty_get(t, buf, sizeof(buf)) == 60001 && buf[59999] == 'p' && buf[60000] == 'K');
    cz_term_paste(t, big, 60000);
    cz_tty_t *y = cz_term_tty(t);
    CHECK(y->read(y, buf, 100, 0) == 100);
    cz_term_input(t, "\x03", 1);
    CHECK(tty_get(t, buf, sizeof(buf)) == 1 && buf[0] == 3);
    cz_term_paste(t, big, 60000);                         /* freed with the terminal */
    free(big);

    key(t, CZ_KEY_C, 'c', cs);                            /* for the picture */
    key(t, CZ_KEY_UP, 0, 0);
    key(t, CZ_KEY_W, 'w', 0);
    /* a larger window: the LCD's part follows the cursor */
    larger = true;
    int c, r;
    cz_term_feed(t, "\x1b[2J\x1b[H$ ", 9);
    CHECK(cz_term_resize(t, 0, 12, 960, 500) == 1 && !cz_term_copy_mode(t));
    cz_term_size(t, &c, &r);
    CHECK(c == 160 && r == 62);
    cz_term_render(t);
    CHECK(lcd_x == 0 && lcd_y == 0);
    cz_term_feed(t, "\x1b[62;160H", 9);
    cz_term_render(t);
    CHECK(lcd_x == (160 - 53) * 6 && lcd_y == (62 - 19) * 8);
    cz_term_feed(t, "\r", 1);
    cz_term_render(t);
    CHECK(lcd_x == 0 && lcd_y == (62 - 19) * 8);
    CHECK(cz_term_resize(t, 0, 12, 962, 501) == 0);        /* the same grid */
    CHECK(cz_term_resize(t, 0, 12, 5, 5) == -CZ_EINVAL);
    CHECK(cz_term_resize(t, 0, 12, 320, 158) == 1);
    larger = false;
    cz_term_feed(t, "one two three", 13);
    cz_term_render(t);
    CHECK(lcd_x == 0 && lcd_y == 0);
    key(t, CZ_KEY_C, 'c', cs);
    CHECK(oob == 0);
    FILE *f = fopen(path, "wb");
    fwrite(fb, 1, sizeof(fb), f);
    fclose(f);
    cz_term_destroy(t);
    cz_clipboard_set(NULL, 0);
    printf("copy mode: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--copy"))
        return copy_test(argv[2]);
    if (argc < 4) {
        fprintf(stderr, "usage: %s out.rgb565 fullscreen file...\n", argv[0]);
        return 2;
    }
    int full = atoi(argv[2]);
    int y = full ? 0 : 12;
    cz_term_t *t = cz_term_create(0, y, CZ_LCD_WIDTH, CZ_LCD_HEIGHT - y);
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "-")) {
            cz_term_feed(t, demo, sizeof demo - 1);
            continue;
        }
        FILE *f = fopen(argv[i], "rb");
        if (!f) {
            perror(argv[i]);
            return 1;
        }
        static char buf[1 << 20];
        size_t n = fread(buf, 1, sizeof buf, f);
        fclose(f);
        /* optional byte limit: file@N */
        cz_term_feed(t, buf, n);
    }
    if (!full)
        cz_gfx_fill_rect(0, 0, CZ_LCD_WIDTH, 12, CZ_RGB(40, 40, 60));   /* fake status bar */
    cz_term_render(t);
    FILE *o = fopen(argv[1], "wb");
    fwrite(fb, 2, CZ_LCD_WIDTH * CZ_LCD_HEIGHT, o);
    fclose(o);
    int c, r;
    cz_term_size(t, &c, &r);
    printf("rendered %dx%d terminal, %d out-of-bounds pixels\n", c, r, oob);
    cz_term_destroy(t);
    return oob ? 1 : 0;
}
