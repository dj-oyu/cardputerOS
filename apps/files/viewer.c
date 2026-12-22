/* Files: text viewer (word wrap, two font sizes) and hex viewer.
 * Keys: Up/Down line, Left/Right/PgUp/PgDn/Space page, Home/End,
 * G go to a line, an offset or a percentage, S (or Z, = and -) font size,
 * H text/hex, Esc/Backspace/Q close.  Without Fn, Z is Left (page up) when the
 * arrow shortcut is on (cz/ui.h): S is the font size key that always works.
 *
 * Files of any size: pager.c reads a 128 KiB window around the screen, and the
 * place in the file is a byte offset, so End is as quick as Home.  Line numbers
 * need the newlines counted from the start: done at once for small files, else
 * by "go to line" (with a progress box, Esc stops it).
 *
 * The file is open only while something is read.  A page that is just being
 * looked at does not keep the card from being ejected, nor a program from
 * writing the file; a change is noticed at the next read.                    */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/vfs.h>
#include <cz/fs_sd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "appkit.h"
#include "pager.h"
#include "files.h"

#define HDR_H     13
#define TEXT_Y    (CZ_UI_APP_Y + HDR_H + 2)
#define TEXT_H    (CZ_LCD_HEIGHT - TEXT_Y)
#define HEX_BPL   8
#define COUNT_NOW (1024 * 1024)   /* newlines counted without being asked, per page */

static struct {
    pager_t pg;
    char  path[512];
    char  name[64];
    cz_file_t *f;                 /* open while something is read */
    i64   mtime;                  /* the file as it was first read */
    u64   fsize;
    u32   gen;                    /* the SD card it was on */
    bool  changed;                /* found out while opening it again */
    bool  hex, big;
    int   rows, line_h;
    const cz_font_t *font;
    u64   top;                    /* offset of the first line shown */
} v;

static const cz_theme_t *T(void) { return cz_theme(); }

/* ---- the file --------------------------------------------------------------------- */
static void file_close(void)
{
    if (v.f)
        cz_close(v.f);
    v.f = NULL;
}

static int file_open(void)
{
    if (v.f)
        return 0;
    int r = cz_open(v.path, CZ_O_RDONLY, &v.f);
    if (r < 0) {
        v.f = NULL;
        return r;
    }
    cz_stat_t st;
    memset(&st, 0, sizeof st);
    cz_stat(v.path, &st);
    i64 sz = cz_fsize(v.f);
    u64 size = sz > 0 ? (u64)sz : 0;
    if (size != v.fsize || st.mtime != v.mtime || cz_sd_media_gen() != v.gen) {
        v.fsize = size;
        v.mtime = st.mtime;
        v.gen = cz_sd_media_gen();
        v.changed = true;
    }
    return 0;
}

static int char_width(pager_t *p, const char *ch, size_t n)
{
    (void)p;
    return cz_gfx_text_width_n(ch, n, v.font);
}

static ssize_t file_read(pager_t *p, u64 off, void *buf, size_t n)
{
    (void)p;
    int r = file_open();
    if (r < 0)
        return r;
    if (v.changed)
        return -CZ_EAGAIN;            /* what is in memory is out of date: settle() */
    i64 at = cz_seek(v.f, (i64)off, CZ_SEEK_SET);
    if (at != (i64)off)
        return at < 0 ? (ssize_t)at : -CZ_EIO;
    return cz_read(v.f, buf, n);
}

/* After a change found while reading: start again with the new contents, at the
 * same place.  Returns true if so. */
static bool settle(void)
{
    if (!v.changed)
        return false;
    v.changed = false;
    pg_reset(&v.pg, v.fsize);
    v.top = v.hex ? CZ_MIN(v.top, v.fsize ? (v.fsize - 1) / HEX_BPL * HEX_BPL : 0) : pg_sync(&v.pg, v.top);
    return true;
}

/* ---- moving ------------------------------------------------------------------------- */
static u64 last_top(void)
{
    if (!v.hex)
        return pg_back(&v.pg, v.pg.size, v.rows);
    u64 lines = (v.pg.size + HEX_BPL - 1) / HEX_BPL;
    return lines > (u64)v.rows ? (lines - (u64)v.rows) * HEX_BPL : 0;
}

static bool at_end(u64 top)
{
    return v.hex ? top + (u64)v.rows * HEX_BPL >= v.pg.size : pg_forward(&v.pg, top, v.rows) >= v.pg.size;
}

static void move(int lines)
{
    u64 to;
    if (lines < 0) {
        u64 d = (u64)-lines * HEX_BPL;
        to = !v.hex ? pg_back(&v.pg, v.top, -lines) : v.top > d ? v.top - d : 0;
    } else {
        if (at_end(v.top))
            return;
        to = v.hex ? v.top + (u64)lines * HEX_BPL : pg_forward(&v.pg, v.top, lines);
        if (at_end(to))
            to = CZ_MAX(v.top, last_top());
    }
    if (!v.pg.err)                    /* else stay where something can be shown */
        v.top = to;
}

/* Show the line that holds byte off, but no empty space after the end. */
static void go_to(u64 off)
{
    u64 to = v.hex ? CZ_MIN(off, v.pg.size) / HEX_BPL * HEX_BPL : pg_sync(&v.pg, off);
    if (at_end(to))
        to = last_top();
    if (!v.pg.err)
        v.top = to;
}

/* Count lines until line n is found or the file ends.  false: stopped. */
static bool count_to(u64 n, u64 *off, int *res)
{
    u64 t0 = cz_time_ms(), shown = 0;
    int frame = 0;
    while ((*res = pg_line_start(&v.pg, n, off)) == 0) {
        if (!pg_scan(&v.pg, 256 * 1024) && !pg_scanned(&v.pg))
            return false;             /* a read error */
        u64 now = cz_time_ms();
        if (now - t0 > 300 && now - shown > 100) {
            ak_busy("Viewer", "Counting lines (Esc stops)", (int)(v.pg.scan_off * 100 / v.pg.size), frame++);
            shown = now;
        }
        cz_ui_event_t ev;
        while (cz_ui_get_event(&ev, 0) > 0)
            if (ev.type == CZ_UI_EV_QUIT || (ak_key_down(&ev) && ak_key_is_back(&ev.key)))
                return false;
        cz_yield();
    }
    return true;
}

static void ask_go_to(void)
{
    char in[24] = "", *e;
    if (ak_input("Go to", v.hex ? "Offset (hex), or percent: 50%" : "Line number, or percent: 50%", in, sizeof in,
                 false) <= 0)
        return;
    u64 n = strtoull(in, &e, strchr(in, '%') || !v.hex ? 10 : 16);
    while (*e == ' ')
        e++;
    if (e == in || (*e && strcmp(e, "%"))) {
        ak_toast(v.hex ? "Not an offset" : "Not a number");
        return;
    }
    if (*e) {
        n = CZ_MIN(n, 100);
        go_to(v.pg.size / 100 * n + v.pg.size % 100 * n / 100);
    } else if (v.hex) {
        if (n >= v.pg.size)
            ak_toast("The file ends before that");
        go_to(n);
    } else {
        u64 off = 0;
        int r = 0;
        if (!count_to(n, &off, &r))
            return;
        if (r < 0) {
            char m[48];
            snprintf(m, sizeof m, "The file has %llu line%s", (unsigned long long)pg_lines(&v.pg),
                     pg_lines(&v.pg) == 1 ? "" : "s");
            ak_toast(m);
            off = v.pg.size;
        }
        go_to(off);
    }
}

/* ---- layout and drawing ----------------------------------------------------------- */
static void layout(void)
{
    v.font = v.big && !v.hex ? &cz_font_8x16 : &cz_font_6x8;
    v.line_h = v.font->height + (v.big && !v.hex ? 0 : 1);
    v.rows = TEXT_H / v.line_h;
    v.pg.cols = CZ_LCD_WIDTH - 8;
    v.pg.adv = v.font->width;
    v.pg.width = char_width;
    go_to(v.top);
}

static const char *err_text(int err)
{
    switch (err) {
    case -CZ_ENOENT: return "the file is gone";
    case -CZ_ENODEV: return "the card was removed";
    default: return "read error";
    }
}

static void draw_header(void)
{
    const cz_theme_t *t = T();
    cz_color_t panel = ak_blend(t->fg, t->bg, 22);
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, HDR_H, panel);
    char pos[64];
    int pct = at_end(v.top) ? 100 : (int)((v.top * 100 + 50) / v.pg.size);
    u64 line = 0;
    if (!v.hex && !v.pg.err) {
        /* the number, if few bytes are left to count for it */
        if (!pg_scanned(&v.pg) && v.pg.scan_off < v.top + COUNT_NOW && v.top <= v.pg.scan_off + COUNT_NOW)
            pg_scan(&v.pg, COUNT_NOW);
        line = pg_line(&v.pg, v.top);
    }
    if (v.pg.err)
        snprintf(pos, sizeof pos, "%s", err_text(v.pg.err));
    else if (v.hex)
        snprintf(pos, sizeof pos, "HEX  %08llx  %d%%", (unsigned long long)v.top, pct);
    else if (line && pg_scanned(&v.pg))
        snprintf(pos, sizeof pos, "line %llu/%llu  %d%%", (unsigned long long)CZ_MIN(line, pg_lines(&v.pg)),
                 (unsigned long long)pg_lines(&v.pg), pct);
    else if (line)
        snprintf(pos, sizeof pos, "line %llu  %d%%", (unsigned long long)line, pct);
    else
        snprintf(pos, sizeof pos, "%d%%", pct);
    int px = ak_text_right(CZ_LCD_WIDTH - 5, CZ_UI_APP_Y + 3, pos, &cz_font_6x8, v.pg.err ? t->warn : t->dim, panel);
    ak_text_fit(5, CZ_UI_APP_Y + 3, v.name, px - 14, &cz_font_6x8, t->fg, panel);
}

static void draw_hex_line(u64 off, int y, char *line, size_t lsz)
{
    const cz_theme_t *t = T();
    size_t avail;
    const u8 *p = pg_at(&v.pg, off, HEX_BPL, &avail);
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
    u64 o = v.top;
    for (int r = 0; r < v.rows && o < v.pg.size; r++) {
        if (v.hex) {
            draw_hex_line(o, TEXT_Y + r * v.line_h, line, sizeof line);
            o += HEX_BPL;
            continue;
        }
        u64 end, next = pg_next(&v.pg, o, &end);
        size_t avail;
        const char *s = (const char *)pg_at(&v.pg, o, (size_t)(end - o), &avail);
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
    for (int i = 0; i < 3; i++) {     /* again if the file changed meanwhile */
        draw_text();
        draw_header();
        if (!settle())
            break;
    }
    cz_gfx_present();
    file_close();
}

static void cleanup(void)
{
    file_close();
    pg_free(&v.pg);
    memset(&v, 0, sizeof v);
}

bool fv_view(const char *path, bool force_hex)
{
    memset(&v, 0, sizeof v);
    snprintf(v.path, sizeof v.path, "%s", path);
    ak_fit(v.name, sizeof v.name, ak_basename(path), 60);
    v.pg.read = file_read;
    int r = file_open();
    if (r >= 0)
        r = pg_init(&v.pg, v.fsize, 1);
    if (r < 0) {
        cleanup();
        char m[80];
        snprintf(m, sizeof m, "Cannot open the file (%d).", r);
        ak_message("Viewer", m);
        return !cz_ui_should_quit();
    }
    v.changed = false;
    size_t avail;
    const u8 *head = pg_at(&v.pg, 0, 4096, &avail);
    v.hex = force_hex || !ak_is_text(head, CZ_MIN(avail, 4096));
    layout();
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
        bool press = k->action == CZ_KEY_PRESSED;
        u64 old = v.top;
        int page = v.rows - 1, old_err = v.pg.err;
        bool redraw = false;
        v.pg.err = 0;                 /* try again */
        switch (k->code) {
        case CZ_KEY_UP: move(-1); break;
        case CZ_KEY_DOWN: case CZ_KEY_ENTER: move(1); break;
        case CZ_KEY_LEFT: case CZ_KEY_PAGEUP: move(-page); break;
        case CZ_KEY_RIGHT: case CZ_KEY_PAGEDOWN: case CZ_KEY_SPACE: move(page); break;
        case CZ_KEY_HOME: v.top = 0; break;
        case CZ_KEY_END:
            if (press)
                go_to(v.pg.size);
            break;
        case CZ_KEY_G:
            if (press) {
                ask_go_to();
                redraw = true;
            }
            break;
        case CZ_KEY_ESC: case CZ_KEY_BACKSPACE: case CZ_KEY_Q:
            if (press)
                goto done;
            break;
        case CZ_KEY_S: case CZ_KEY_Z: case CZ_KEY_EQUAL: case CZ_KEY_MINUS:
            if (press && !v.hex) {
                v.big = !v.big;
                layout();
                redraw = true;
            }
            break;
        case CZ_KEY_H:
            if (press) {
                v.hex = !v.hex;
                layout();
                redraw = true;
                cz_ui_set_title(v.hex ? "Hex viewer" : "Text viewer");
            }
            break;
        }
        if (cz_ui_should_quit()) {
            keep = false;
            break;
        }
        redraw |= settle();
        if (v.top != old || v.pg.err != old_err || redraw)
            draw();
        file_close();
    }
done:
    cleanup();
    return keep;
}
