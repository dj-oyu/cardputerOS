/* Files: text viewer (word wrap, two font sizes) and hex viewer.
 * Keys: Up/Down line, Left/Right/PgUp/PgDn/Space page, Home/End,
 * S (or Z, = and -) font size, H text/hex, Esc/Backspace/Q close.  Without
 * Fn, Z is Left (page up) when the arrow shortcut is on (cz/ui.h): S is the
 * font size key that always works.                                       */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/vfs.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "appkit.h"
#include "files.h"

#define VIEW_MAX  (512 * 1024)
#define HDR_H     13
#define TEXT_Y    (CZ_UI_APP_Y + HDR_H + 2)
#define TEXT_H    (CZ_LCD_HEIGHT - TEXT_Y)
#define HEX_BPL   8

static struct {
    u8   *data;
    size_t len;
    u64   file_size;
    bool  hex, big;
    int   cols, rows, line_h;
    const cz_font_t *font;
    u32  *starts;
    u16  *lens;
    int   nlines, top;
    char  name[64];
} v;

static const cz_theme_t *T(void) { return cz_theme(); }

static void layout(void)
{
    v.font = v.big && !v.hex ? &cz_font_8x16 : &cz_font_6x8;
    v.line_h = v.font->height + (v.big ? 0 : 1);
    v.rows = TEXT_H / v.line_h;
    v.cols = (CZ_LCD_WIDTH - 8) / v.font->width;
    free(v.starts);
    free(v.lens);
    v.starts = NULL;
    v.lens = NULL;
    if (v.hex) {
        v.nlines = (int)((v.len + HEX_BPL - 1) / HEX_BPL);
        if (v.nlines == 0)
            v.nlines = 1;
        return;
    }
    int n = ak_wrap_lines((const char *)v.data, v.len, v.cols, NULL, NULL, 0);
    v.starts = malloc(sizeof *v.starts * (size_t)n);
    v.lens = malloc(sizeof *v.lens * (size_t)n);
    if (!v.starts || !v.lens) {
        v.hex = true;          /* out of memory for the index: fall back */
        layout();
        return;
    }
    v.nlines = ak_wrap_lines((const char *)v.data, v.len, v.cols, v.starts, v.lens, n);
}

static int max_top(void)
{
    /* a file cut at VIEW_MAX scrolls one row further: the notice gets a row of its own */
    return CZ_MAX(0, v.nlines - v.rows + (v.len < v.file_size ? 1 : 0));
}

static void draw_header(void)
{
    const cz_theme_t *t = T();
    cz_color_t panel = ak_blend(t->fg, t->bg, 22);
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, HDR_H, panel);
    char pos[40];
    int pct = max_top() ? v.top * 100 / max_top() : 100;
    if (v.hex)
        snprintf(pos, sizeof pos, "HEX  %08x  %d%%", (unsigned)(v.top * HEX_BPL), pct);
    else
        snprintf(pos, sizeof pos, "%d/%d  %d%%", v.top + 1, v.nlines, pct);
    int px = ak_text_right(CZ_LCD_WIDTH - 5, CZ_UI_APP_Y + 3, pos, &cz_font_6x8, t->dim, panel);
    ak_text_fit(5, CZ_UI_APP_Y + 3, v.name, px - 14, &cz_font_6x8, t->fg, panel);
}

static void draw_text(void)
{
    const cz_theme_t *t = T();
    cz_gfx_fill_rect(0, CZ_UI_APP_Y + HDR_H, CZ_LCD_WIDTH, CZ_LCD_HEIGHT - CZ_UI_APP_Y - HDR_H, t->bg);
    char line[256];
    for (int r = 0; r < v.rows; r++) {
        int li = v.top + r;
        if (li >= v.nlines)
            break;
        int y = TEXT_Y + r * v.line_h;
        if (v.hex) {
            size_t off = (size_t)li * HEX_BPL;
            int o = snprintf(line, sizeof line, "%06x ", (unsigned)off);
            char asc[HEX_BPL + 1];
            for (int i = 0; i < HEX_BPL; i++) {
                if (off + (size_t)i < v.len) {
                    u8 c = v.data[off + (size_t)i];
                    o += snprintf(line + o, sizeof line - (size_t)o, " %02x", c);
                    asc[i] = c >= 0x20 && c < 0x7f ? (char)c : '.';
                } else {
                    o += snprintf(line + o, sizeof line - (size_t)o, "   ");
                    asc[i] = ' ';
                }
            }
            asc[HEX_BPL] = 0;
            cz_gfx_text(4, y, line, v.font, t->dim, t->bg);
            cz_gfx_text(4 + (o + 2) * v.font->width, y, asc, v.font, t->fg, t->bg);
            continue;
        }
        /* expand tabs, hide control characters */
        const char *s = (const char *)v.data + v.starts[li];
        int n = v.lens[li], o = 0, col = 0;
        for (int i = 0; i < n && o < (int)sizeof line - 5; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c == '\t') {
                do {
                    line[o++] = ' ';
                    col++;
                } while (col % 4 && o < (int)sizeof line - 5);
            } else if (c < 0x20 || c == 0x7f) {
                if (c != '\r') {
                    line[o++] = ' ';
                    col++;
                }
            } else {
                line[o++] = (char)c;
                if ((c & 0xC0) != 0x80)
                    col++;
            }
        }
        line[o] = 0;
        cz_gfx_text(4, y, line, v.font, t->fg, t->bg);
    }
    if (v.len < v.file_size && v.top >= max_top()) {
        char m[64];
        snprintf(m, sizeof m, "-- only the first %u KiB are shown --", (unsigned)(VIEW_MAX / 1024));
        int y = TEXT_Y + CZ_MIN(v.nlines - v.top, v.rows - 1) * v.line_h;
        if (y < CZ_LCD_HEIGHT - v.line_h)
            cz_gfx_text(4, y, m, &cz_font_6x8, t->warn, t->bg);
    }
}

static void draw(void)
{
    draw_header();
    draw_text();
    cz_gfx_present();
}

static int load(const char *path)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_RDONLY, &f);
    if (r < 0)
        return r;
    i64 sz = cz_fsize(f);
    v.file_size = sz > 0 ? (u64)sz : 0;
    size_t want = v.file_size > VIEW_MAX ? VIEW_MAX : (size_t)v.file_size;
    v.data = malloc(want + 1);
    if (!v.data) {
        cz_close(f);
        return -CZ_ENOMEM;
    }
    v.len = 0;
    while (v.len < want) {
        ssize_t n = cz_read(f, v.data + v.len, want - v.len);
        if (n <= 0) {
            if (n < 0)
                r = (int)n;
            break;
        }
        v.len += (size_t)n;
        cz_yield();
    }
    v.data[v.len] = 0;
    cz_close(f);
    return r < 0 ? r : 0;
}

static void cleanup(void)
{
    free(v.data);
    free(v.starts);
    free(v.lens);
    v.data = NULL;
    v.starts = NULL;
    v.lens = NULL;
}

bool fv_view(const char *path, bool force_hex)
{
    memset(&v, 0, sizeof v);
    ak_fit(v.name, sizeof v.name, ak_basename(path), 60);
    ak_busy("Opening", v.name, -1, 0);
    int r = load(path);
    if (r < 0) {
        cleanup();
        char m[80];
        snprintf(m, sizeof m, "Cannot open the file (%d).", r);
        ak_message("Viewer", m);
        return !cz_ui_should_quit();
    }
    v.hex = force_hex || !ak_is_text(v.data, v.len);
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
        int old = v.top;
        int page = v.rows - 1;
        bool relayout = false;
        switch (k->code) {
        case CZ_KEY_UP: v.top--; break;
        case CZ_KEY_DOWN: case CZ_KEY_ENTER: v.top++; break;
        case CZ_KEY_LEFT: case CZ_KEY_PAGEUP: v.top -= page; break;
        case CZ_KEY_RIGHT: case CZ_KEY_PAGEDOWN: case CZ_KEY_SPACE: v.top += page; break;
        case CZ_KEY_HOME: v.top = 0; break;
        case CZ_KEY_END: v.top = max_top(); break;
        case CZ_KEY_ESC: case CZ_KEY_BACKSPACE: case CZ_KEY_Q:
            if (k->action == CZ_KEY_PRESSED)
                goto done;
            break;
        case CZ_KEY_S: case CZ_KEY_Z: case CZ_KEY_EQUAL: case CZ_KEY_MINUS:
            if (k->action == CZ_KEY_PRESSED && !v.hex) {
                /* keep the same text position */
                u32 at = v.starts && v.top < v.nlines ? v.starts[v.top] : 0;
                v.big = !v.big;
                layout();
                v.top = 0;
                for (int i = 0; i < v.nlines && v.starts && v.starts[i] <= at; i++)
                    v.top = i;
                relayout = true;
            }
            break;
        case CZ_KEY_H:
            if (k->action == CZ_KEY_PRESSED) {
                v.hex = !v.hex;
                layout();
                v.top = 0;
                relayout = true;
                cz_ui_set_title(v.hex ? "Hex viewer" : "Text viewer");
            }
            break;
        }
        v.top = CZ_CLAMP(v.top, 0, max_top());
        if (v.top != old || relayout)
            draw();
    }
done:
    cleanup();
    return keep;
}
