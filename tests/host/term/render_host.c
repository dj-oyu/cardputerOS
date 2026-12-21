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
u64  cz_time_ms(void) { return 0; }
u64  cz_time_us(void) { return 0; }
int  cz_waitq_wait_until(cz_waitq_t *w, u64 dl) { return -CZ_ETIMEDOUT; }
cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) {}
void cz_log(int l, const char *tag, const char *fmt, ...) {}
int  cz_setting_get_int(const char *k, int d) { return d; }
int  cz_pm_state(void) { return CZ_PM_ACTIVE; }

/* ---- mock gfx (only what the terminal uses) --------------------------------- */
static u16 fb[CZ_LCD_WIDTH * CZ_LCD_HEIGHT];
static int oob;

void cz_gfx_pixel(int x, int y, cz_color_t c)
{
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

int main(int argc, char **argv)
{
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
