/* Files: text viewer (word wrap, two font sizes) and hex viewer.
 * Keys: Up/Down line, Left/Right/PgUp/PgDn/Space page, Home/End,
 * S (or Z, = and -) font size, H text/hex, Esc/Backspace/Q close.  Without
 * Fn, Z is Left (page up) when the arrow shortcut is on (cz/ui.h): S is the
 * font size key that always works.
 *
 * Files of any size: the viewer keeps the file open and reads a 128 KiB
 * window around what is on the screen.  Text is wrapped as it scrolls into
 * view; the index keeps the file offset of every 32nd display line (8 bytes
 * per 32 lines), so a page is drawn by wrapping forward from the nearest
 * one.  End wraps the whole file first, with a progress box (Esc stops it). */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/vfs.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "appkit.h"
#include "files.h"

#define WIN_SIZE  (128 * 1024)    /* > AK_WRAP_MAX_LINE: a line always fits */
#define CP_EVERY  32              /* display lines per index entry */
#define HDR_H     13
#define TEXT_Y    (CZ_UI_APP_Y + HDR_H + 2)
#define TEXT_H    (CZ_LCD_HEIGHT - TEXT_Y)
#define HEX_BPL   8

static struct {
    cz_file_t *f;
    u64   size;
    int   err;                    /* first read error, shown in the header */
    u8   *win;                    /* file bytes [win_off, win_off + win_len) */
    u64   win_off;
    size_t win_len;
    bool  hex, big;
    int   cols, rows, line_h;
    const cz_font_t *font;
    /* text index */
    u64  *cp;                     /* cp[k] = offset of display line k * CP_EVERY */
    int   cp_cap;
    int   nlines;                 /* display lines wrapped so far */
    u64   scan_off;               /* where wrapping goes on */
    bool  scan_done;
    int   top;
    char  name[64];
} v;

static const cz_theme_t *T(void) { return cz_theme(); }

/* ---- reading -------------------------------------------------------------------- */
static void win_load(u64 off)
{
    v.win_off = off;
    v.win_len = 0;
    if (off >= v.size)
        return;
    size_t want = (size_t)CZ_MIN((u64)WIN_SIZE, v.size - off);
    if (cz_seek(v.f, (i64)off, CZ_SEEK_SET) == (i64)off) {
        while (v.win_len < want) {
            ssize_t n = cz_read(v.f, v.win + v.win_len, want - v.win_len);
            if (n <= 0) {
                if (n < 0 && !v.err)
                    v.err = (int)n;
                break;
            }
            v.win_len += (size_t)n;
        }
    } else if (!v.err) {
        v.err = -CZ_EIO;
    }
    if (v.win_len < want)             /* a read error or a file that shrank: it ends here */
        v.size = off + v.win_len;
}

/* Make [off, off + n) readable (as far as the file goes); returns a pointer
 * to off.  Going backwards, the window starts a quarter before off, so a
 * page up does not read again for every line. */
static const u8 *win_at(u64 off, size_t n, size_t *avail)
{
    u64 end = CZ_MIN(off + n, v.size);
    if (off < v.win_off || end > v.win_off + v.win_len) {
        u64 start = off;
        if (off < v.win_off && off + WIN_SIZE / 4 > v.win_off)
            start = off > WIN_SIZE / 4 ? off - WIN_SIZE / 4 : 0;
        win_load(start);
        if (off < v.win_off || CZ_MIN(off + n, v.size) > v.win_off + v.win_len)
            win_load(off);
    }
    if (off < v.win_off || off > v.win_off + v.win_len) {
        *avail = 0;
        return v.win;
    }
    *avail = (size_t)(v.win_off + v.win_len - off);
    return v.win + (off - v.win_off);
}

/* Wrap the display line that starts at off. */
static void wrap_at(u64 off, u64 *end, u64 *next)
{
    for (int pass = 0; pass < 2; pass++) {
        if (pass || off < v.win_off || off > v.win_off + v.win_len)
            win_load(off);
        size_t e, nx;
        bool eof = v.win_off + v.win_len >= v.size;
        if (ak_wrap_one((const char *)v.win, v.win_len, (size_t)(off - v.win_off), eof, v.cols, &e, &nx)) {
            *end = v.win_off + e;
            *next = v.win_off + nx;
            return;
        }
    }
    *end = *next = v.size;            /* not reached: a fresh window always holds a line */
}

/* ---- text index ----------------------------------------------------------------- */
static void index_reset(void)
{
    free(v.cp);
    v.cp = NULL;
    v.cp_cap = 0;
    v.nlines = 0;
    v.scan_off = 0;
    v.scan_done = false;
}

/* Wrap up to `budget` more lines.  false: out of memory (the index stops). */
static bool index_step(int budget)
{
    while (!v.scan_done && budget-- > 0) {
        if (v.nlines % CP_EVERY == 0) {
            int k = v.nlines / CP_EVERY;
            if (k >= v.cp_cap) {
                int cap = v.cp_cap ? v.cp_cap * 2 : 256;
                u64 *n = realloc(v.cp, sizeof *n * (size_t)cap);
                if (!n) {
                    v.scan_done = true;
                    return false;
                }
                v.cp = n;
                v.cp_cap = cap;
            }
            v.cp[k] = v.scan_off;
        }
        u64 end, next;
        wrap_at(v.scan_off, &end, &next);
        v.nlines++;
        v.scan_off = next;
        if (next >= v.size)
            v.scan_done = true;       /* a trailing newline does not start another line */
    }
    return true;
}

/* Index at least up to display line li (fewer if the file ends before). */
static void index_until(int li)
{
    while (!v.scan_done && v.nlines <= li) {
        index_step(CZ_MIN(li + 1 - v.nlines, 2048));
        cz_yield();
    }
}

/* File offset of display line li (li < nlines). */
static u64 line_off(int li)
{
    u64 o = v.cp[li / CP_EVERY];
    for (int k = li - li % CP_EVERY; k < li; k++) {
        u64 end, next;
        wrap_at(o, &end, &next);
        o = next;
    }
    return o;
}

/* The display line that holds byte off. */
static int line_of(u64 off)
{
    while (!v.scan_done && v.scan_off <= off) {
        index_step(2048);
        cz_yield();
    }
    if (!v.nlines)
        return 0;
    int lo = 0, hi = (v.nlines - 1) / CP_EVERY;
    while (lo < hi) {                 /* last index entry at or before off */
        int mid = (lo + hi + 1) / 2;
        if (v.cp[mid] <= off)
            lo = mid;
        else
            hi = mid - 1;
    }
    int li = lo * CP_EVERY;
    u64 o = v.cp[lo];
    while (li + 1 < v.nlines) {
        u64 end, next;
        wrap_at(o, &end, &next);
        if (next > off || next == o)
            break;
        o = next;
        li++;
    }
    return li;
}

/* Wrap the whole file (End).  A box shows how far; Esc stops.  false: stopped. */
static bool index_all(void)
{
    if (v.scan_done)
        return true;
    u64 t0 = cz_time_ms(), shown = 0;
    int frame = 0;
    while (!v.scan_done) {
        index_step(4096);
        u64 now = cz_time_ms();
        if (now - t0 > 300 && now - shown > 100) {
            int pct = v.size ? (int)(v.scan_off * 100 / v.size) : 100;
            ak_busy("Viewer", "Wrapping the text (Esc stops)", pct, frame++);
            cz_gfx_present();
            shown = now;
        }
        cz_ui_event_t ev;
        if (cz_ui_get_event(&ev, 0) > 0) {
            if (ev.type == CZ_UI_EV_QUIT)
                return false;
            if (ak_key_down(&ev) && ak_key_is_back(&ev.key))
                return false;
        }
        cz_yield();
    }
    return true;
}

/* ---- layout and drawing ----------------------------------------------------------- */
static int hex_lines(void) { return (int)CZ_CLAMP((v.size + HEX_BPL - 1) / HEX_BPL, 1, 0x7fffffffu); }

/* Offset of the top line, kept across layout changes. */
static u64 top_off(void)
{
    if (v.hex)
        return (u64)v.top * HEX_BPL;
    return v.top < v.nlines ? line_off(v.top) : 0;
}

static void layout(u64 keep_off)
{
    v.font = v.big && !v.hex ? &cz_font_8x16 : &cz_font_6x8;
    v.line_h = v.font->height + (v.big ? 0 : 1);
    v.rows = TEXT_H / v.line_h;
    v.cols = (CZ_LCD_WIDTH - 8) / v.font->width;
    if (v.hex) {
        v.top = (int)(keep_off / HEX_BPL);
        return;
    }
    index_reset();
    index_until(v.rows);
    v.top = keep_off ? line_of(keep_off) : 0;
}

/* Last top line; while the text is not wrapped to its end, the next page. */
static int max_top(void)
{
    if (v.hex)
        return CZ_MAX(0, hex_lines() - v.rows);
    index_until(v.top + 2 * v.rows);
    return CZ_MAX(0, v.nlines - v.rows);
}

static void draw_header(void)
{
    const cz_theme_t *t = T();
    cz_color_t panel = ak_blend(t->fg, t->bg, 22);
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, HDR_H, panel);
    char pos[48];
    u64 off = top_off();
    int pct = v.size ? (int)((v.top >= max_top() ? v.size : off) * 100 / v.size) : 100;
    if (v.err)
        snprintf(pos, sizeof pos, "read error %d", v.err);
    else if (v.hex)
        snprintf(pos, sizeof pos, "HEX  %08llx  %d%%", (unsigned long long)off, pct);
    else if (v.scan_done)
        snprintf(pos, sizeof pos, "%d/%d  %d%%", v.top + 1, v.nlines, pct);
    else
        snprintf(pos, sizeof pos, "%d  %d%%", v.top + 1, pct);
    int px = ak_text_right(CZ_LCD_WIDTH - 5, CZ_UI_APP_Y + 3, pos, &cz_font_6x8, v.err ? t->warn : t->dim, panel);
    ak_text_fit(5, CZ_UI_APP_Y + 3, v.name, px - 14, &cz_font_6x8, t->fg, panel);
}

static void draw_hex_line(int li, int y, char *line, size_t lsz)
{
    const cz_theme_t *t = T();
    u64 off = (u64)li * HEX_BPL;
    size_t avail;
    const u8 *p = win_at(off, HEX_BPL, &avail);
    int o = snprintf(line, lsz, off >= 0x1000000 ? "%08llx " : "%06llx ", (unsigned long long)off);
    char asc[HEX_BPL + 1];
    for (int i = 0; i < HEX_BPL; i++) {
        if ((size_t)i < avail) {
            u8 c = p[i];
            o += snprintf(line + o, lsz - (size_t)o, " %02x", c);
            asc[i] = c >= 0x20 && c < 0x7f ? (char)c : '.';
        } else {
            o += snprintf(line + o, lsz - (size_t)o, "   ");
            asc[i] = ' ';
        }
    }
    asc[HEX_BPL] = 0;
    cz_gfx_text(4, y, line, v.font, t->dim, t->bg);
    cz_gfx_text(4 + (o + 2) * v.font->width, y, asc, v.font, t->fg, t->bg);
}

static void draw_text(void)
{
    const cz_theme_t *t = T();
    cz_gfx_fill_rect(0, CZ_UI_APP_Y + HDR_H, CZ_LCD_WIDTH, CZ_LCD_HEIGHT - CZ_UI_APP_Y - HDR_H, t->bg);
    char line[256];
    if (v.hex) {
        for (int r = 0; r < v.rows && v.top + r < hex_lines(); r++)
            draw_hex_line(v.top + r, TEXT_Y + r * v.line_h, line, sizeof line);
        return;
    }
    index_until(v.top + v.rows);
    if (v.top >= v.nlines)
        return;
    u64 o = line_off(v.top);
    for (int r = 0; r < v.rows && v.top + r < v.nlines; r++) {
        u64 end, next;
        wrap_at(o, &end, &next);
        size_t avail;
        const char *s = (const char *)win_at(o, (size_t)(end - o), &avail);
        int n = (int)CZ_MIN((u64)avail, end - o);
        o = next;
        /* expand tabs, hide control characters */
        int lo = 0, col = 0;
        for (int i = 0; i < n && lo < (int)sizeof line - 5; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c == '\t') {
                do {
                    line[lo++] = ' ';
                    col++;
                } while (col % 4 && lo < (int)sizeof line - 5);
            } else if (c < 0x20 || c == 0x7f) {
                if (c != '\r') {
                    line[lo++] = ' ';
                    col++;
                }
            } else {
                line[lo++] = (char)c;
                if ((c & 0xC0) != 0x80)
                    col++;
            }
        }
        line[lo] = 0;
        cz_gfx_text(4, TEXT_Y + r * v.line_h, line, v.font, t->fg, t->bg);
    }
}

static void draw(void)
{
    draw_text();
    draw_header();
    cz_gfx_present();
}

static void cleanup(void)
{
    if (v.f)
        cz_close(v.f);
    free(v.win);
    free(v.cp);
    memset(&v, 0, sizeof v);
}

bool fv_view(const char *path, bool force_hex)
{
    memset(&v, 0, sizeof v);
    ak_fit(v.name, sizeof v.name, ak_basename(path), 60);
    int r = cz_open(path, CZ_O_RDONLY, &v.f);
    if (r >= 0) {
        i64 sz = cz_fsize(v.f);
        v.size = sz > 0 ? (u64)sz : 0;
        v.win = malloc(WIN_SIZE);
        if (!v.win)
            r = -CZ_ENOMEM;
    }
    if (r < 0) {
        cleanup();
        char m[80];
        snprintf(m, sizeof m, "Cannot open the file (%d).", r);
        ak_message("Viewer", m);
        return !cz_ui_should_quit();
    }
    size_t avail;
    const u8 *head = win_at(0, 4096, &avail);
    v.hex = force_hex || !ak_is_text(head, avail);
    layout(0);
    cz_ui_set_title(v.hex ? "Hex viewer" : "Text viewer");
    draw();
    bool keep = true;
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT || cz_ui_should_quit()) {
            keep = false;
            break;
        }
        if (type == CZ_UI_EV_REDRAW) {
            draw();
            continue;
        }
        if (!ak_key_down(&ev))
            continue;
        const cz_key_event_t *k = &ev.key;
        int old = v.top;
        int page = v.rows - 1;
        bool relayout = false;
        switch (k->code) {
        case CZ_KEY_UP: v.top--; break;
        case CZ_KEY_DOWN: case CZ_KEY_ENTER: v.top++; break;
        case CZ_KEY_LEFT: case CZ_KEY_PAGEUP: v.top -= page; break;
        case CZ_KEY_RIGHT: case CZ_KEY_PAGEDOWN: case CZ_KEY_SPACE: v.top += page; break;
        case CZ_KEY_HOME: v.top = 0; break;
        case CZ_KEY_END:
            if (k->action == CZ_KEY_PRESSED && (v.hex || index_all()))
                v.top = max_top();
            relayout = true;              /* the progress box covered the page */
            break;
        case CZ_KEY_ESC: case CZ_KEY_BACKSPACE: case CZ_KEY_Q:
            if (k->action == CZ_KEY_PRESSED)
                goto done;
            break;
        case CZ_KEY_S: case CZ_KEY_Z: case CZ_KEY_EQUAL: case CZ_KEY_MINUS:
            if (k->action == CZ_KEY_PRESSED && !v.hex) {
                u64 at = top_off();         /* keep the same text position */
                v.big = !v.big;
                layout(at);
                relayout = true;
            }
            break;
        case CZ_KEY_H:
            if (k->action == CZ_KEY_PRESSED) {
                u64 at = top_off();
                v.hex = !v.hex;
                layout(at);
                relayout = true;
                cz_ui_set_title(v.hex ? "Hex viewer" : "Text viewer");
            }
            break;
        }
        if (cz_ui_should_quit()) {
            keep = false;
            break;
        }
        if (v.top > old)
            index_until(v.top + v.rows);
        v.top = CZ_CLAMP(v.top, 0, max_top());
        if (v.top != old || relayout)
            draw();
    }
done:
    cleanup();
    return keep;
}
