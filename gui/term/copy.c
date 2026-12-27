/* Copy mode, clipboard and mouse selection of the on-screen terminal.
 *
 * Copy mode: the view stays on its text while output goes on, a cursor moves
 * over the screen and the scrollback, and the keys below select.  Nothing is
 * sent to the program.  The arrows also work without Fn on the built-in
 * keyboard (F Z X C, as in lists), so those letters are not commands.
 * Shift + Left / Right / Home / End starts it with a selection from the
 * cursor, as in a text editor.
 * Mouse: dragging selects; the text is copied when the button goes up.      */
#include "term_priv.h"
#include <cz/clipboard.h>
#include <cz/services.h>
#include <cz/ui.h>
#include <cz/utf8.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WHEEL_LINES 3
#define TRIPLE_MS   400

/* ---- the selection ------------------------------------------------------------ */
void term_sel_clear(cz_term_t *t)
{
    if (t->sel || t->drag || t->copy_mode) {
        t->sel = t->drag = t->copy_mode = t->sel_caret = false;
        cz_term_request_render(t);
    }
}

/* The first and last selected cell; false when nothing is. */
static bool sel_range(cz_term_t *t, cz_vt_pos_t *from, cz_vt_pos_t *to)
{
    cz_vt_pos_t a = t->sel_a, b = t->copy_cur;
    if (!t->sel)
        return false;
    if (t->sel_caret) {                   /* up to the character before the later place */
        int c = cz_vt_pos_cmp(a, b);
        if (!c)
            return false;
        cz_vt_pos_t *hi = c > 0 ? &a : &b;
        if (hi->col > 0)
            hi->col--;
        else
            *hi = (cz_vt_pos_t){ hi->line - 1, t->cols - 1 };
    }
    cz_vt_sel_range(t->vt, a, b, t->sel_unit, from, to);
    return true;
}

/* From places between characters to characters, for the keys of the copy mode. */
static void caret_off(cz_term_t *t)
{
    cz_vt_pos_t from, to;
    bool back = cz_vt_pos_cmp(t->copy_cur, t->sel_a) < 0;
    if (!t->sel_caret)
        return;
    t->sel = sel_range(t, &from, &to);
    t->sel_caret = false;
    if (t->sel) {
        t->sel_a = back ? to : from;
        t->copy_cur = back ? from : to;
    }
}

bool cz_term_copy_mode(cz_term_t *t) { return t && t->copy_mode; }

static void copied(size_t n, const char *text)
{
    char m[48];
    unsigned chars = (unsigned)cz_utf8_count(text, n);
    snprintf(m, sizeof(m), "Copied %u character%s", chars, chars == 1 ? "" : "s");
    cz_ui_toast(m, 1200);
}

static bool copy_selection(cz_term_t *t)
{
    cz_vt_pos_t a, b;
    size_t n = 0;
    if (!sel_range(t, &a, &b))
        return false;
    char *s = cz_vt_copy_text(t->vt, a, b, &n);
    int r = s ? cz_clipboard_set(s, n) : -CZ_ENOMEM;
    if (r == -CZ_ENOSPC)
        cz_ui_toast("Too much text (64 KiB at most)", 2000);
    else if (r < 0)
        cz_ui_toast("Not enough memory", 2000);
    else
        copied(n, s);
    free(s);
    return r == 0;
}

void term_overlay(cz_term_t *t, term_overlay_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!t->sel && !t->copy_mode)
        return;
    bool alt = cz_vt_modes(t->vt) & CZ_VT_M_ALTSCREEN;
    if (alt != t->sel_alt) {              /* the text is not on this screen */
        t->sel = t->copy_mode = t->drag = false;
        return;
    }
    if (t->sel && cz_vt_line_first(t->vt) > CZ_MAX(t->sel_a.line, t->copy_cur.line))
        t->sel = false;                   /* it left the scrollback */
    o->sel = sel_range(t, &o->from, &o->to);
    if (!t->copy_mode)
        return;
    o->cursor = true;
    o->cur = t->copy_cur = cz_vt_pos_clamp(t->vt, t->copy_cur);
    o->hint = true;
    int row = o->cur.line - ((int)cz_vt_scrolled_lines(t->vt) - t->view);
    o->hint_row = row >= t->rows - 2 ? 0 : t->rows - 1;
    if (!o->sel) {
        strlcpy(o->hint_text, "COPY  Space start  W word  L line  A all  Esc quit", sizeof(o->hint_text));
    } else {
        int l = o->to.line - o->from.line + 1;
        char what[32];
        if (l > 1)
            snprintf(what, sizeof(what), "%d lines", l);
        else
            snprintf(what, sizeof(what), "%d columns", o->to.col - o->from.col + 1);
        snprintf(o->hint_text, sizeof(o->hint_text), "%s  Enter copy  W word  L line  Esc %s", what,
                 t->sel_caret ? "quit" : "undo");
    }
}

/* ---- copy mode ------------------------------------------------------------------- */
static void copy_enter(cz_term_t *t)
{
    term_sync_view(t);
    int row = t->rows - 1, col = 0;
    if (t->view == 0)
        cz_vt_cursor(t->vt, &col, &row);
    t->copy_cur.line = (int)cz_vt_scrolled_lines(t->vt) - t->view + row;
    t->copy_cur.col = col;
    t->sel_alt = cz_vt_modes(t->vt) & CZ_VT_M_ALTSCREEN;
    t->sel = t->drag = t->sel_caret = false;
    t->copy_mode = true;
    cz_term_request_render(t);
}

static void show_cursor(cz_term_t *t)
{
    int top = (int)cz_vt_scrolled_lines(t->vt) - t->view;
    if (t->copy_cur.line < top)
        cz_term_scroll_view(t, top - t->copy_cur.line);
    else if (t->copy_cur.line >= top + t->rows)
        cz_term_scroll_view(t, top + t->rows - 1 - t->copy_cur.line);
}

static void toggle_sel(cz_term_t *t, int unit)
{
    caret_off(t);
    if (!t->sel) {
        t->sel = true;
        t->sel_a = t->copy_cur;
        t->sel_unit = unit;
    } else if (t->sel_unit == unit && unit == CZ_VT_SEL_CHAR) {
        t->sel = false;
    } else {
        t->sel_unit = t->sel_unit == unit ? CZ_VT_SEL_CHAR : unit;
    }
}

static u16 arrow_code(const cz_key_event_t *ev)
{
    if (ev->src != CZ_KEY_SRC_BUILTIN ||
        (ev->mods & (CZ_MOD_SHIFT | CZ_MOD_ALT | CZ_MOD_SYM | CZ_MOD_FN)) || !cz_setting_get_int("input.nav_keys", 1))
        return ev->code;
    switch (ev->code) {
    case CZ_KEY_F: return CZ_KEY_UP;
    case CZ_KEY_Z: return CZ_KEY_LEFT;
    case CZ_KEY_X: return CZ_KEY_DOWN;
    case CZ_KEY_C: return (ev->mods & CZ_MOD_CTRL) ? CZ_KEY_C : CZ_KEY_RIGHT;
    default: return ev->code;
    }
}

static int last_text_line(cz_term_t *t)
{
    int l = cz_vt_line_last(t->vt);
    while (l > cz_vt_line_first(t->vt) && cz_vt_line_end(t->vt, l) == 0 && cz_vt_line(t->vt, l)[0].cp <= ' ')
        l--;
    return l;
}

/* The place after the last character of a line. */
static int caret_end(cz_term_t *t, int line)
{
    int x = cz_vt_line_end(t->vt, line);
    const cz_vt_cell_t *c = cz_vt_line(t->vt, line) + x;
    return (c->cp == 0 || c->cp == ' ') && !(c->attr & CZ_VT_A_WIDE_CONT) ? x : CZ_MIN(x + 1, t->cols - 1);
}

static void copy_key(cz_term_t *t, const cz_key_event_t *ev)
{
    cz_vt_pos_t *c = &t->copy_cur;
    bool ctrl = ev->mods & CZ_MOD_CTRL;
    int page = t->rows - 2;
    u16 code = arrow_code(ev);
    cz_vt_pos_t from, to;
    term_sync_view(t);
    *c = cz_vt_pos_clamp(t->vt, *c);
    switch (code) {
    case CZ_KEY_LEFT:
        if (ctrl)
            *c = cz_vt_word_next(t->vt, *c, -1);
        else if (c->col > 0)
            c->col--;
        else if (c->line > cz_vt_line_first(t->vt)) {
            c->line--;
            c->col = t->sel_caret ? caret_end(t, c->line) : cz_vt_line_end(t->vt, c->line);
        }
        break;
    case CZ_KEY_RIGHT: {
        int w = (cz_vt_line(t->vt, c->line)[c->col].attr & CZ_VT_A_WIDE) ? 2 : 1;
        if (ctrl)
            *c = cz_vt_word_next(t->vt, *c, 1);
        else if (t->sel_caret && c->col >= caret_end(t, c->line) && c->col + w < t->cols) {
            if (c->line < last_text_line(t))
                *c = (cz_vt_pos_t){ c->line + 1, 0 };      /* no walk through the blanks */
        } else if (c->col + w < t->cols)
            c->col += w;
        else if (c->line < cz_vt_line_last(t->vt)) {
            c->line++;
            c->col = 0;
        }
        break;
    }
    case CZ_KEY_UP:       c->line -= ctrl ? 5 : 1; break;
    case CZ_KEY_DOWN:     c->line += ctrl ? 5 : 1; break;
    case CZ_KEY_PAGEUP:   c->line -= page; break;
    case CZ_KEY_PAGEDOWN: c->line += page; break;
    case CZ_KEY_HOME:
        c->col = 0;
        if (ctrl)
            c->line = cz_vt_line_first(t->vt);
        break;
    case CZ_KEY_END:
        if (ctrl)
            c->line = cz_vt_line_last(t->vt);
        c->col = t->sel_caret ? caret_end(t, c->line) : cz_vt_line_end(t->vt, c->line);
        break;
    case CZ_KEY_ESC:
        if (t->sel && !t->sel_caret) {
            t->sel = false;
            break;
        }
        term_sel_clear(t);
        cz_term_scroll_view(t, CZ_TERM_SCROLL_LIVE);
        return;
    case CZ_KEY_ENTER:
    case CZ_KEY_KPENTER:
    case CZ_KEY_Y:
    copy:
        if (!sel_range(t, &from, &to)) {
            cz_ui_toast("Nothing selected (Space starts)", 1500);
            break;
        }
        if (!copy_selection(t))
            break;
        term_sel_clear(t);
        cz_term_scroll_view(t, CZ_TERM_SCROLL_LIVE);
        return;
    case CZ_KEY_C:
        if (ctrl)
            goto copy;
        break;
    case CZ_KEY_Q:
        term_sel_clear(t);
        cz_term_scroll_view(t, CZ_TERM_SCROLL_LIVE);
        return;
    case CZ_KEY_SPACE:
    case CZ_KEY_V: toggle_sel(t, CZ_VT_SEL_CHAR); break;
    case CZ_KEY_W: toggle_sel(t, CZ_VT_SEL_WORD); break;
    case CZ_KEY_L: toggle_sel(t, CZ_VT_SEL_LINE); break;
    case CZ_KEY_A:
        t->sel = true;
        t->sel_caret = false;
        t->sel_unit = CZ_VT_SEL_CHAR;
        t->sel_a = (cz_vt_pos_t){ cz_vt_line_first(t->vt), 0 };
        *c = (cz_vt_pos_t){ last_text_line(t), t->cols - 1 };
        break;
    default:
        return;
    }
    *c = cz_vt_pos_clamp(t->vt, *c);
    show_cursor(t);
    cz_term_request_render(t);
}

/* ---- paste -------------------------------------------------------------------------- */
void cz_term_paste_clipboard(cz_term_t *t)
{
    size_t n = 0;
    char *s = cz_clipboard_dup(&n);
    if (!s) {
        cz_ui_toast("The clipboard is empty", 1500);
        return;
    }
    int ends = 0;
    for (size_t i = 0; i < n; i++)
        ends += s[i] == '\n' || (s[i] == '\r' && s[i + 1] != '\n');
    bool ok = true;
    /* a program that asked for bracketed paste can tell it from typing */
    if (ends && !(cz_vt_modes(t->vt) & CZ_VT_M_BRACKET_PASTE) && cz_setting_get_int("term.paste_confirm", 1)) {
        char m[96];
        snprintf(m, sizeof(m), "The text has %d line end%s: each one works like the Enter key.", ends,
                 ends == 1 ? "" : "s");
        bool was = t->active;
        cz_term_set_active(t, false);     /* the dialog has the screen */
        ok = cz_ui_confirm("Paste?", m);
        cz_term_set_active(t, was);
    }
    if (ok) {
        term_sel_clear(t);
        cz_term_scroll_view(t, CZ_TERM_SCROLL_LIVE);
        cz_term_paste(t, s, n);
    }
    free(s);
}

bool term_copy_key(cz_term_t *t, const cz_key_event_t *ev)
{
    u8 m = ev->mods & (CZ_MOD_SHIFT | CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_FN | CZ_MOD_SYM);
    bool cs = m == (CZ_MOD_CTRL | CZ_MOD_SHIFT), fn = m == CZ_MOD_FN;
    if ((cs && ev->code == CZ_KEY_V) || (fn && ev->code == CZ_KEY_V)) {
        if (ev->action == CZ_KEY_PRESSED)
            cz_term_paste_clipboard(t);
        return true;
    }
    if ((cs && ev->code == CZ_KEY_C) || (fn && ev->code == CZ_KEY_Y)) {
        if (ev->action != CZ_KEY_PRESSED)
            return true;
        if (!t->sel) {
            if (t->copy_mode)
                term_sel_clear(t);
            else
                copy_enter(t);
        } else if (copy_selection(t)) {
            term_sel_clear(t);
        }
        return true;
    }
    /* Shift + Left / Right / Home / End select from the cursor on.  Up and Down
     * scroll as before, until something is selected; a full-screen program gets
     * all of them. */
    if (!t->copy_mode && (m & CZ_MOD_SHIFT) && !(m & (CZ_MOD_ALT | CZ_MOD_SYM)) &&
        (ev->code == CZ_KEY_LEFT || ev->code == CZ_KEY_RIGHT || ev->code == CZ_KEY_HOME || ev->code == CZ_KEY_END) &&
        !(cz_vt_modes(t->vt) & CZ_VT_M_ALTSCREEN)) {
        copy_enter(t);
        t->sel = t->sel_caret = true;
        t->sel_unit = CZ_VT_SEL_CHAR;
        t->sel_a = t->copy_cur;
        copy_key(t, ev);
        if (!cz_vt_pos_cmp(t->sel_a, t->copy_cur))
            term_sel_clear(t);            /* nothing in that direction */
        return true;
    }
    if (!t->copy_mode)
        return false;
    if (!cz_key_is_modifier(ev->code))
        copy_key(t, ev);
    return true;
}

/* ---- mouse ----------------------------------------------------------------------------- */
static void send_arrows(cz_term_t *t, int wheel)
{
    cz_key_event_t k = { .code = wheel > 0 ? CZ_KEY_UP : CZ_KEY_DOWN, .action = CZ_KEY_PRESSED };
    char b[8];
    int n = cz_term_key_to_bytes_ex(&k, b, (cz_vt_modes(t->vt) & CZ_VT_M_APP_CURSOR) ? CZ_TERM_KEY_APP_CURSOR : 0);
    for (int i = 0; i < abs(wheel) * WHEEL_LINES; i++) {
        if (t->input_fn)
            t->input_fn(t->input_ctx, b, (size_t)n);
        else
            cz_term_input(t, b, (size_t)n);
    }
}

void cz_term_pointer(cz_term_t *t, int x, int y, u8 buttons, u8 pressed, u8 released, u8 clicks, int wheel)
{
    if (wheel) {
        if (cz_vt_modes(t->vt) & CZ_VT_M_ALTSCREEN)
            send_arrows(t, wheel);
        else
            cz_term_scroll_view(t, wheel * WHEEL_LINES);
    }
    if (pressed == CZ_PTR_MIDDLE) {
        cz_term_paste_clipboard(t);
        return;
    }
    if (pressed == CZ_PTR_RIGHT) {
        term_sel_clear(t);
        return;
    }
    term_sync_view(t);
    int row = y < t->oy ? -1 : (y - t->oy) / t->fh;
    if (t->drag && pressed != CZ_PTR_LEFT) {       /* past an edge: scroll with it */
        if (row < 0)
            cz_term_scroll_view(t, 1);
        else if (row >= t->rows)
            cz_term_scroll_view(t, -1);
    }
    cz_vt_pos_t p = {
        (int)cz_vt_scrolled_lines(t->vt) - t->view + CZ_CLAMP(row, 0, t->rows - 1),
        CZ_CLAMP((x - t->ox) / t->fw, 0, t->cols - 1),
    };
    p = cz_vt_pos_clamp(t->vt, p);
    if (pressed == CZ_PTR_LEFT) {
        u64 now = cz_time_ms();
        bool again = now - t->click_ms < TRIPLE_MS && t->click_n == 2 && !cz_vt_pos_cmp(p, t->sel_a);
        t->click_n = clicks >= 2 ? 2 : again ? 3 : 1;
        t->click_ms = now;
        term_sel_clear(t);
        t->sel_alt = cz_vt_modes(t->vt) & CZ_VT_M_ALTSCREEN;
        t->sel_a = t->copy_cur = p;
        t->sel_caret = false;
        t->sel_unit = t->click_n - 1;              /* CZ_VT_SEL_CHAR, WORD, LINE */
        t->sel = t->click_n > 1;
        t->drag = true;
    } else if (t->drag && (buttons & CZ_PTR_LEFT)) {
        t->sel |= cz_vt_pos_cmp(p, t->copy_cur) != 0;
        t->copy_cur = p;
    }
    if (released == CZ_PTR_LEFT && t->drag) {
        t->drag = false;
        if (t->sel)
            copy_selection(t);
    }
    if (pressed || released || t->drag)
        cz_term_request_render(t);
}

/* ---- OSC 52 ----------------------------------------------------------------------------- */
/* Any program, also on a remote host, could plant text for the next paste: off
 * unless the user asked for it. */
static void clip_write(void *ctx, const char *data, size_t n)
{
    (void)ctx;
    if (cz_clipboard_set(data, n) == 0)
        cz_ui_toast("Clipboard set by the program", 1500);
}

void term_clip_init(cz_term_t *t)
{
    if (cz_setting_get_int("term.osc52", 0))
        cz_vt_set_clip(t->vt, clip_write, t);
}
