/* On-screen terminal: renders a cz_vt_t with cz_font_6x8 into the frame
 * buffer, provides a tty (output -> emulator, input <- UI key events) and
 * scrollback viewing.
 *
 * Rendering: a shadow copy of what is on the LCD (final colours + flags per
 * cell) is diffed against the emulator grid; only changed cells are drawn,
 * then cz_gfx_present() flushes the dirty region.  Output is rendered by a
 * small per-terminal thread, rate limited to ~33 fps and woken only when
 * something changed (no periodic wakeups: battery).                        */
#include <cz/term_vt.h>
#include <cz/kernel.h>
#include <cz/gfx.h>
#include <cz/ui.h>
#include <cz/services.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "term_glyphs.h"

#define TAG "term"
#define RENDER_INTERVAL_MS 30
#define SYNC_MAX_MS        200
#define INBUF_SIZE         2048
#define REPLY_MAX          256

enum {
    SH_UNDERLINE = 1 << 0,
    SH_STRIKE    = 1 << 1,
    SH_WIDE      = 1 << 2,
    SH_WIDE_CONT = 1 << 3,
    SH_CUR_UL    = 1 << 4,
    SH_CUR_BAR   = 1 << 5,
    SH_BOLD      = 1 << 6,
    SH_VALID     = 1 << 7,
};

typedef struct {
    u32 cp;
    u16 fg, bg;
    u16 flags;
} shadow_t;

typedef struct {
    cz_tty_t   tty;
    cz_term_t *term;
    u8         buf[INBUF_SIZE];
    u32        head, tail;
    cz_waitq_t wq;
    bool       closed;
} term_tty_t;

struct cz_term {
#ifdef CZ_IME_SKK
    cz_ime_t *ime;
#endif
    cz_vt_t *vt;
    const cz_font_t *font;
    int x, y, w, h;
    int ox, oy;
    int cols, rows, fw, fh;
    shadow_t *shadow;
    bool full;
    bool active;
    int  view;
    u32  view_anchor;
    bool blink, blink_on;
    bool onlcr;
    bool rendering;
    bool render_again;            /* a render was requested while rendering */
    bool fake_bold;               /* setting term.bold: double-strike bold text */
    /* render thread */
    cz_thread_t *thr;
    cz_sem_t sem;
    volatile bool quit;
    /* tty + replies */
    term_tty_t tty;
    cz_vt_reply_fn reply_fn;
    void *reply_ctx;
    char reply[REPLY_MAX];
    int  reply_len;
};

/* ---- helpers --------------------------------------------------------------- */
static u16 blend(u16 a, u16 b)        /* 50 % mix (dim) */
{
    return (u16)(((a & 0xF7DE) >> 1) + ((b & 0xF7DE) >> 1));
}

static bool font_has(const cz_font_t *f, u32 cp)
{
    if (cp >= 0x20 && cp < 0x7f)
        return true;                  /* fast path: every font has ASCII */
    return f && cz_font_has(f, cp);
}

/* ---- cell drawing ----------------------------------------------------------- */
static void draw_cell(cz_term_t *t, int col, int row, const shadow_t *s)
{
    int px = t->ox + col * t->fw, py = t->oy + row * t->fh;
    int fw = t->fw, fh = t->fh;
    u32 cp = s->cp;
    u16 fg = s->fg, bg = s->bg;

    if (s->flags & SH_WIDE_CONT) {
        cz_gfx_fill_rect(px, py, fw, fh, bg);
        if (cp == 1) {                    /* right half of a missing wide glyph: tofu */
            cz_gfx_hline(px, py + 1, fw - 1, fg);
            cz_gfx_hline(px, py + fh - 2, fw - 1, fg);
            cz_gfx_vline(px + fw - 2, py + 1, fh - 2, fg);
        }
    } else if (cp == 0 || cp == ' ' || cp == 0xA0) {
        cz_gfx_fill_rect(px, py, fw, fh, bg);
    } else if (cz_term_draw_special(px, py, fw, fh, cp, fg, bg)) {
        /* box drawing / blocks / braille / powerline */
    } else if (font_has(t->font, cp)) {
        if (fg == bg) {
            cz_gfx_fill_rect(px, py, fw, fh, bg);
        } else {
            cz_gfx_glyph(px, py, cp, t->font, fg, bg);
            if (s->flags & SH_BOLD)       /* double strike, stays inside the cell */
                cz_gfx_glyph(px + 1, py, cp, t->font, fg, fg);
        }
    } else {
        u32 alt = cz_term_fallback_char(cp);
        if (alt && font_has(t->font, alt)) {
            cz_gfx_glyph(px, py, alt, t->font, fg, bg);
        } else if (s->flags & SH_WIDE) {
            cz_gfx_fill_rect(px, py, fw, fh, bg);
            cz_gfx_hline(px + 1, py + 1, fw - 1, fg);
            cz_gfx_hline(px + 1, py + fh - 2, fw - 1, fg);
            cz_gfx_vline(px + 1, py + 1, fh - 2, fg);
        } else {
            cz_gfx_fill_rect(px, py, fw, fh, bg);
            cz_gfx_rect(px + 1, py + 1, fw - 2, fh - 2, fg);     /* tofu */
        }
    }
    if (s->flags & SH_UNDERLINE)
        cz_gfx_hline(px, py + fh - 1, fw, fg);
    if (s->flags & SH_STRIKE)
        cz_gfx_hline(px, py + fh / 2, fw, fg);
    if (s->flags & SH_CUR_UL)
        cz_gfx_fill_rect(px, py + fh - 2, fw, 2, fg);
    if (s->flags & SH_CUR_BAR)
        cz_gfx_vline(px, py, fh, fg);
}

/* Compute what a cell should look like on screen. */
static void build_cell(cz_term_t *t, const cz_vt_cell_t *c, bool screen_rev, int cursor, shadow_t *s)
{
    u16 fg = c->fg, bg = c->bg;
    u16 a = c->attr;
    if (a & CZ_VT_A_REVERSE) { u16 x = fg; fg = bg; bg = x; }
    if (screen_rev) { u16 x = fg; fg = bg; bg = x; }
    if (a & CZ_VT_A_DIM)
        fg = blend(fg, bg);
    s->cp = c->cp;
    s->flags = SH_VALID;
    if (a & CZ_VT_A_INVISIBLE) {
        fg = bg;
        s->cp = 0;
    }
    if ((a & CZ_VT_A_BOLD) && t->fake_bold)
        s->flags |= SH_BOLD;
    if (a & CZ_VT_A_UNDERLINE)
        s->flags |= SH_UNDERLINE;
    if (a & CZ_VT_A_STRIKE)
        s->flags |= SH_STRIKE;
    if (a & CZ_VT_A_WIDE)
        s->flags |= SH_WIDE;
    if (a & CZ_VT_A_WIDE_CONT) {
        s->flags |= SH_WIDE_CONT;
        s->cp = 0;
    }
    if (cursor >= 0) {
        if (cursor == CZ_VT_CURSOR_BLOCK) {
            u16 x = fg; fg = bg; bg = x;
            if (fg == bg) {
                u16 dfg, dbg;
                cz_vt_get_colors(t->vt, &dfg, &dbg);
                fg = dbg;
                bg = dfg;
            }
        } else {
            s->flags |= cursor == CZ_VT_CURSOR_BAR ? SH_CUR_BAR : SH_CUR_UL;
        }
    }
    s->fg = fg;
    s->bg = bg;
}

void cz_term_render(cz_term_t *t)
{
    if (!t || !t->active)
        return;
    if (t->rendering) {               /* other thread blocked in present(): redo after */
        t->render_again = true;
        return;
    }
    if (cz_pm_state() == CZ_PM_SLEEP)
        return;                       /* catch up on REDRAW after wake */
    t->rendering = true;
    cz_vt_t *vt = t->vt;
    u32 modes = cz_vt_modes(vt);
    u16 dfg, dbg;
    cz_vt_get_colors(vt, &dfg, &dbg);

    /* keep a scrolled-back view anchored on the same lines */
    int sbn = cz_vt_scrollback_count(vt);
    if (modes & CZ_VT_M_ALTSCREEN)
        t->view = 0;
    if (t->view > 0) {
        u32 sc = cz_vt_scrolled_lines(vt);
        t->view += (int)(sc - t->view_anchor);
        t->view_anchor = sc;
        t->view = CZ_CLAMP(t->view, 0, sbn);
    }
    if (t->full) {
        cz_gfx_fill_rect(t->x, t->y, t->w, t->h, (modes & CZ_VT_M_REVERSE) ? dfg : dbg);
        for (int i = 0; i < t->cols * t->rows; i++)
            t->shadow[i].flags = 0;
    }
    int ccol, crow;
    cz_vt_cursor(vt, &ccol, &crow);
    bool cur_vis = (modes & CZ_VT_M_CURSOR_VIS) && t->view == 0 && (!t->blink || t->blink_on);
    int cstyle = cz_vt_cursor_style(vt);
    bool srev = modes & CZ_VT_M_REVERSE;

    /* scrollback position indicator, top right */
    char ind[24];
    int indlen = 0, indx = t->cols;
    if (t->view > 0) {
        indlen = snprintf(ind, sizeof(ind), "[%d/%d]", t->view, sbn);
        indlen = CZ_MIN(indlen, t->cols);
        indx = t->cols - indlen;
    }

    for (int r = 0; r < t->rows; r++) {
        const cz_vt_cell_t *row = cz_vt_view_row(vt, t->view, r);
        shadow_t *sh = &t->shadow[r * t->cols];
        for (int c = 0; c < t->cols; c++) {
            shadow_t s;
            if (r == 0 && c >= indx) {
                s.cp = (u8)ind[c - indx];
                s.fg = dbg;
                s.bg = CZ_RGB(0xE0, 0xC8, 0x30);
                s.flags = SH_VALID;
            } else {
                int cur = (cur_vis && r == crow && c == ccol) ? cstyle : -1;
                build_cell(t, &row[c], srev, cur, &s);
                /* wide glyph missing from the font: mark the right half for tofu */
                if ((s.flags & SH_WIDE_CONT) && c > 0 && (row[c - 1].attr & CZ_VT_A_WIDE) &&
                    !font_has(t->font, row[c - 1].cp))
                    s.cp = 1;
            }
#ifdef CZ_IME_SKK
            /* The Japanese fallback occupies both cells. Repaint its left
             * half after clearing the right cell, including on a full redraw. */
            if ((s.flags & SH_WIDE_CONT) && !s.cp && c > 0 && (sh[c-1].flags & SH_WIDE)
                && t->font == &cz_font_8x16) {
                if (s.bg != sh[c].bg || s.flags != sh[c].flags || s.cp != sh[c].cp) {
                    draw_cell(t, c, r, &s);
                    draw_cell(t, c-1, r, &sh[c-1]);
                    sh[c] = s;
                }
                continue;
            }
#endif
            if (s.cp == sh[c].cp && s.fg == sh[c].fg && s.bg == sh[c].bg && s.flags == sh[c].flags)
                continue;
            sh[c] = s;
            draw_cell(t, c, r, &s);
        }
    }
    t->full = false;
    cz_gfx_present();
    t->rendering = false;
    if (t->render_again) {
        t->render_again = false;
        cz_term_request_render(t);
    }
}

/* ---- render thread ----------------------------------------------------------- */
static void render_thread(void *arg)
{
    cz_term_t *t = arg;
    while (!t->quit) {
        cz_sem_wait(&t->sem, -1);
        if (t->quit)
            break;
        /* synchronized output (?2026): wait for the end of the frame */
        u64 start = cz_time_ms();
        while (!t->quit && (cz_vt_modes(t->vt) & CZ_VT_M_SYNC) && cz_time_ms() - start < SYNC_MAX_MS)
            cz_sem_wait(&t->sem, 20);
        t->sem.count = 0;             /* coalesce all requests up to now */
        if (t->quit)
            break;
        cz_term_render(t);
        cz_sleep_ms(RENDER_INTERVAL_MS);
    }
}

void cz_term_request_render(cz_term_t *t)
{
    if (t && t->active && t->thr)
        cz_sem_post(&t->sem);
}

/* ---- replies ------------------------------------------------------------------ */
static void vt_reply(void *ctx, const char *data, size_t n)
{
    cz_term_t *t = ctx;
    if (t->reply_len + n <= REPLY_MAX) {
        memcpy(t->reply + t->reply_len, data, n);
        t->reply_len += n;
    }
}

static void flush_replies(cz_term_t *t)
{
    if (!t->reply_len)
        return;
    int n = t->reply_len;
    char tmp[REPLY_MAX];
    memcpy(tmp, t->reply, n);
    t->reply_len = 0;
    if (t->reply_fn)
        t->reply_fn(t->reply_ctx, tmp, n);
    else
        cz_term_input(t, tmp, n);
}

void cz_term_set_reply_cb(cz_term_t *t, cz_vt_reply_fn fn, void *ctx)
{
    t->reply_fn = fn;
    t->reply_ctx = ctx;
}

/* ---- tty ---------------------------------------------------------------------- */
static int tty_read(cz_tty_t *tt, void *buf, size_t n, int timeout_ms)
{
    term_tty_t *tp = tt->priv;
    cz_wait_event(&tp->wq, tp->head != tp->tail || tp->closed, timeout_ms);
    if (tp->head == tp->tail)
        return tp->closed ? -CZ_ECLOSED : 0;
    size_t got = 0;
    u8 *o = buf;
    while (got < n && tp->tail != tp->head) {
        o[got++] = tp->buf[tp->tail % INBUF_SIZE];
        tp->tail++;
    }
    return (int)got;
}

static int tty_write(cz_tty_t *tt, const void *buf, size_t n)
{
    term_tty_t *tp = tt->priv;
    cz_term_t *t = tp->term;
    if (tp->closed)
        return (int)n;               /* session is going away: drop */
    if (!t->onlcr) {
        cz_term_feed(t, buf, n);
    } else {
        const char *p = buf, *end = p + n;
        while (p < end) {
            const char *nl = memchr(p, '\n', end - p);
            if (!nl) {
                cz_term_feed(t, p, end - p);
                break;
            }
            if (nl > p)
                cz_term_feed(t, p, nl - p);
            if (nl > (const char *)buf && nl[-1] == '\r')
                cz_term_feed(t, "\n", 1);
            else
                cz_term_feed(t, "\r\n", 2);
            p = nl + 1;
        }
    }
    cz_term_request_render(t);
    return (int)n;
}

static void tty_size(cz_tty_t *tt, int *cols, int *rows)
{
    term_tty_t *tp = tt->priv;
    cz_term_size(tp->term, cols, rows);
}

cz_tty_t *cz_term_tty(cz_term_t *t)
{
    return t ? &t->tty.tty : NULL;
}

void cz_term_input(cz_term_t *t, const void *data, size_t n)
{
    term_tty_t *tp = &t->tty;
    const u8 *p = data;
    if (tp->closed)
        return;
    for (size_t i = 0; i < n; i++) {
        if (tp->head - tp->tail >= INBUF_SIZE)
            break;                    /* full: drop */
        tp->buf[tp->head % INBUF_SIZE] = p[i];
        tp->head++;
    }
    cz_waitq_wake_all(&tp->wq);
    cz_tty_signal_input(&tp->tty);
}

void cz_term_tty_close(cz_term_t *t)
{
    t->tty.closed = true;
    cz_waitq_wake_all(&t->tty.wq);
    cz_tty_signal_input(&t->tty.tty);
}

void cz_term_set_onlcr(cz_term_t *t, bool on) { t->onlcr = on; }

void cz_term_paste(cz_term_t *t, const char *text, size_t n)
{
    bool br = cz_vt_modes(t->vt) & CZ_VT_M_BRACKET_PASTE;
    if (br)
        cz_term_input(t, "\x1b[200~", 6);
    cz_term_input(t, text, n);
    if (br)
        cz_term_input(t, "\x1b[201~", 6);
}

/* ---- public API ----------------------------------------------------------------- */
static cz_term_t *create_term(int x, int y, int w, int h, const cz_font_t *f)
{
    int fw = f->width ? f->width : 6, fh = f->height ? f->height : 8;
    int cols = w / fw, rows = h / fh;
    if (cols < 2 || rows < 2)
        return NULL;
    cz_term_t *t = calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    int sb = CZ_CLAMP(cz_setting_get_int("term.scrollback", 1000), 0, 10000);
    t->vt = cz_vt_create(cols, rows, sb);
    t->shadow = calloc((size_t)cols * rows, sizeof(shadow_t));
    if (!t->vt || !t->shadow) {
        cz_vt_destroy(t->vt);
        free(t->shadow);
        free(t);
        return NULL;
    }
    t->font = f;
    t->x = x; t->y = y; t->w = w; t->h = h;
    t->fw = fw; t->fh = fh;
    t->cols = cols; t->rows = rows;
    t->ox = x + (w - cols * fw) / 2;
    t->oy = y + (h - rows * fh) / 2;
    t->full = true;
    t->active = true;
    t->blink_on = true;
    t->onlcr = true;
    t->fake_bold = cz_setting_get_int("term.bold", 1);
    cz_vt_set_reply(t->vt, vt_reply, t);
    t->tty.term = t;
    t->tty.tty.read = tty_read;
    t->tty.tty.write = tty_write;
    t->tty.tty.get_size = tty_size;
    t->tty.tty.priv = &t->tty;
    cz_waitq_init(&t->tty.wq);
    cz_sem_init(&t->sem, 0);
    t->thr = cz_thread_create("term-render", render_thread, t, 8192, CZ_PRIO_NORMAL);
    if (!t->thr)
        CZ_LOGW(TAG, "no render thread: output rendered on explicit cz_term_render()");
    CZ_LOGI(TAG, "terminal %dx%d at (%d,%d), scrollback %d", cols, rows, t->ox, t->oy, sb);
    return t;
}

cz_term_t *cz_term_create(int x, int y, int w, int h)
{
    return create_term(x, y, w, h, &cz_font_6x8);
}

#ifdef CZ_IME_SKK
cz_term_t *cz_term_create_text(int x, int y, int w, int h)
{
    return create_term(x, y, w, h, &cz_font_8x16);
}

int cz_term_text_key(cz_term_t *t, const cz_key_event_t *ev, char out[CZ_TERM_TEXT_CAP])
{
    if (cz_tty_noecho(&t->tty.tty))
        cz_ime_close(&t->ime);
    else {
        int n = cz_ime_filter(&t->ime, ev, out);
        if (n > 0) {
            if (t->view > 0) cz_term_scroll_view(t, CZ_TERM_SCROLL_LIVE);
            if ((size_t)n > INBUF_SIZE - (t->tty.head - t->tty.tail)) {
                cz_ui_toast("Input full", 900);
                return 0;
            }
        }
        if (n != CZ_IME_PASS) return n;
    }
    return cz_term_handle_key(t, ev, out);
}
#endif

void cz_term_destroy(cz_term_t *t)
{
    if (!t)
        return;
#ifdef CZ_IME_SKK
    cz_ime_close(&t->ime);
#endif
    t->active = false;
    cz_term_tty_close(t);
    if (t->thr) {
        t->quit = true;
        cz_sem_post(&t->sem);
        cz_thread_join(t->thr);
        t->thr = NULL;
    }
    cz_vt_destroy(t->vt);
    free(t->shadow);
    free(t);
}

void cz_term_feed(cz_term_t *t, const void *data, size_t n)
{
    if (!t || !n)
        return;
    cz_vt_feed(t->vt, data, n);
    flush_replies(t);
}

void cz_term_size(cz_term_t *t, int *cols, int *rows)
{
    if (cols)
        *cols = t ? t->cols : 0;
    if (rows)
        *rows = t ? t->rows : 0;
}

cz_vt_t *cz_term_vt(cz_term_t *t) { return t->vt; }

void cz_term_set_active(cz_term_t *t, bool active)
{
    if (!t)
        return;
    bool was = t->active;
#ifdef CZ_IME_SKK
    if (!active) cz_ime_close(&t->ime);
#endif
    t->active = active;
    if (active && !was) {
        t->full = true;
        cz_term_request_render(t);
    }
}

void cz_term_invalidate(cz_term_t *t)
{
    if (t)
        t->full = true;
}

void cz_term_scroll_view(cz_term_t *t, int lines)
{
    int sbn = cz_vt_scrollback_count(t->vt);
    int v = lines == CZ_TERM_SCROLL_LIVE ? 0 : CZ_CLAMP(t->view + lines, 0, sbn);
    if (v != t->view) {
        t->view = v;
        t->view_anchor = cz_vt_scrolled_lines(t->vt);
        cz_term_request_render(t);
    }
}

int cz_term_view_offset(cz_term_t *t) { return t->view; }

void cz_term_set_cursor_blink(cz_term_t *t, bool on)
{
    t->blink = on;
    t->blink_on = true;
    cz_term_request_render(t);
}

void cz_term_blink_tick(cz_term_t *t)
{
    if (!t->blink)
        return;
    t->blink_on = !t->blink_on;
    cz_term_request_render(t);
}

int cz_term_handle_key(cz_term_t *t, const cz_key_event_t *ev, char out[8])
{
    if (!ev || ev->action == CZ_KEY_RELEASED)
        return 0;
    u32 modes = cz_vt_modes(t->vt);
    bool shift = ev->mods & CZ_MOD_SHIFT;
    int page = t->rows - 1;
    /* Scrollback (main screen only; on the alternate screen vim/less/htop get
     * every key): Shift+Up/Down = line, PgUp/PgDn = page; while scrolled back
     * plain Up/Down scroll too and Esc/q return to the live screen. */
    if (!(modes & CZ_VT_M_ALTSCREEN)) {
        int d = 0;
        switch (ev->code) {
        case CZ_KEY_UP:       d = (shift || t->view > 0) ? 1 : 0; break;
        case CZ_KEY_DOWN:     d = (shift || t->view > 0) ? -1 : 0; break;
        case CZ_KEY_PAGEUP:   d = page; break;
        case CZ_KEY_PAGEDOWN: d = -page; break;
        default: break;
        }
        if (d) {
            cz_term_scroll_view(t, d);
            return 0;
        }
        if (t->view > 0 && (ev->code == CZ_KEY_ESC || ev->ch == 'q')) {
            cz_term_scroll_view(t, CZ_TERM_SCROLL_LIVE);
            return 0;
        }
    }
    int n = cz_term_key_to_bytes_ex(ev, out, (modes & CZ_VT_M_APP_CURSOR) ? CZ_TERM_KEY_APP_CURSOR : 0);
    if (n > 0) {
        if (t->view > 0)              /* typing returns to the live screen */
            cz_term_scroll_view(t, CZ_TERM_SCROLL_LIVE);
        if (t->blink && !t->blink_on) {
            t->blink_on = true;       /* keep the cursor visible while typing */
            cz_term_request_render(t);
        }
    }
    return n;
}
