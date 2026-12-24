/* Portable line editor: escape-sequence key decoder, history, single-line
 * editor with horizontal scrolling (works on any terminal width), kill/yank
 * and tab completion.  Output goes through a write callback.               */
#include "sh_core.h"
#ifdef CZ_IME_SKK
#include <cz/term_vt.h>
#include <cz/utf8.h>
#endif
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ======================= key decoder ======================================= */
void sh_keydec_reset(sh_keydec_t *d) { memset(d, 0, sizeof(*d)); }
bool sh_keydec_pending(const sh_keydec_t *d) { return d->state != 0; }

int sh_keydec_flush(sh_keydec_t *d)
{
    int k = d->state == 1 ? CZ_TTY_KEY_ESC : SH_KEY_NONE;
    d->state = 0;
    return k;
}

static int csi_final(const sh_keydec_t *d, int c)
{
    int p0 = d->nparams > 0 ? d->params[0] : 0;
    int mod = d->nparams > 1 ? d->params[1] : 0;
    bool word = mod > 1 && ((mod - 1) & 6);      /* xterm: Alt (2) or Ctrl (4) */
    switch (c) {
    case 'A': return CZ_TTY_KEY_UP;
    case 'B': return CZ_TTY_KEY_DOWN;
    case 'C': return word ? CZ_TTY_KEY_WORD_RIGHT : CZ_TTY_KEY_RIGHT;
    case 'D': return word ? CZ_TTY_KEY_WORD_LEFT : CZ_TTY_KEY_LEFT;
    case 'H': return CZ_TTY_KEY_HOME;
    case 'F': return CZ_TTY_KEY_END;
    case 'P': case 'Q': case 'R': case 'S': return CZ_TTY_KEY_F1 + (c - 'P');
    case '~':
        switch (p0) {
        case 1: case 7: return CZ_TTY_KEY_HOME;
        case 4: case 8: return CZ_TTY_KEY_END;
        case 2: return CZ_TTY_KEY_INSERT;
        case 3: return CZ_TTY_KEY_DELETE;
        case 5: return CZ_TTY_KEY_PGUP;
        case 6: return CZ_TTY_KEY_PGDN;
        case 11: case 12: case 13: case 14: case 15: return CZ_TTY_KEY_F1 + (p0 - 11);
        case 17: case 18: case 19: case 20: case 21: return CZ_TTY_KEY_F1 + 5 + (p0 - 17);
        case 23: case 24: return CZ_TTY_KEY_F1 + 10 + (p0 - 23);
        }
        break;
    }
    return SH_KEY_NONE;
}

int sh_keydec_feed(sh_keydec_t *d, int c)
{
    c &= 0xff;
    switch (d->state) {
    case 1:                                     /* after ESC */
        if (c == '[') {
            d->state = 2;
            d->nparams = 0;
            memset(d->params, 0, sizeof(d->params));
            return SH_KEY_NONE;
        }
        if (c == 'O') {
            d->state = 3;
            return SH_KEY_NONE;
        }
        d->state = 0;
        if (c == 0x1b) {                        /* ESC ESC: first one is a key */
            d->state = 1;
            return CZ_TTY_KEY_ESC;
        }
        if (c == 'b' || c == 'B') return CZ_TTY_KEY_WORD_LEFT;
        if (c == 'f' || c == 'F') return CZ_TTY_KEY_WORD_RIGHT;
        if (c == 0x7f || c == 0x08) return CZ_TTY_KEY_WORD_RUBOUT;
        if (c < 0x20)
            break;                              /* ESC + control: handle control */
        return SH_KEY_NONE;                     /* other Alt+key: ignored */
    case 2:                                     /* CSI */
        if (c >= '0' && c <= '9') {
            if (d->nparams == 0)
                d->nparams = 1;
            int *p = &d->params[d->nparams - 1];
            if (*p < 10000)
                *p = *p * 10 + (c - '0');
            return SH_KEY_NONE;
        }
        if (c == ';') {
            if (d->nparams == 0)
                d->nparams = 1;
            if (d->nparams < 4)
                d->nparams++;
            return SH_KEY_NONE;
        }
        if (c >= 0x20 && c <= 0x3f)             /* private / intermediate bytes */
            return SH_KEY_NONE;
        d->state = 0;
        if (c >= 0x40 && c <= 0x7e)
            return csi_final(d, c);
        break;                                  /* control byte aborts the sequence */
    case 3:                                     /* SS3 */
        d->state = 0;
        switch (c) {
        case 'A': return CZ_TTY_KEY_UP;
        case 'B': return CZ_TTY_KEY_DOWN;
        case 'C': return CZ_TTY_KEY_RIGHT;
        case 'D': return CZ_TTY_KEY_LEFT;
        case 'H': return CZ_TTY_KEY_HOME;
        case 'F': return CZ_TTY_KEY_END;
        case 'c': return CZ_TTY_KEY_WORD_RIGHT;
        case 'd': return CZ_TTY_KEY_WORD_LEFT;
        case 'M': return '\r';
        case 'P': case 'Q': case 'R': case 'S': return CZ_TTY_KEY_F1 + (c - 'P');
        }
        if (c < 0x20)
            break;
        return SH_KEY_NONE;
    }
    /* idle */
    if (c == 0x1b) {
        d->state = 1;
        d->last_cr = false;
        return SH_KEY_NONE;
    }
    if (c == 0)
        return SH_KEY_NONE;                     /* NUL (telnet CR NUL) */
    if (c == '\n') {
        if (d->last_cr) {                       /* CR LF = one Enter */
            d->last_cr = false;
            return SH_KEY_NONE;
        }
        return '\r';
    }
    d->last_cr = (c == '\r');
    if (c == 0x08)
        return CZ_TTY_KEY_BACKSPACE;
    return c;
}

/* ======================= history =========================================== */
void sh_hist_add(sh_hist_t *h, const char *line)
{
    if (!line || !*line || *line == ' ')
        return;
    if (h->count && strcmp(h->items[h->count - 1], line) == 0)
        return;
    char *s = strdup(line);
    if (!s)
        return;
    if (h->count == SH_HIST_MAX) {
        free(h->items[0]);
        memmove(h->items, h->items + 1, (SH_HIST_MAX - 1) * sizeof(char *));
        h->count--;
        h->base++;
    }
    h->items[h->count++] = s;
}

void sh_hist_clear(sh_hist_t *h)
{
    for (int i = 0; i < h->count; i++)
        free(h->items[i]);
    h->base += h->count;
    h->count = 0;
}

/* ======================= completion list =================================== */
int sh_compl_add(sh_compl_t *c, const char *w)
{
    for (int i = 0; i < c->n; i++)
        if (strcmp(c->items[i], w) == 0)
            return 0;
    if (c->n >= 2000)
        return -1;
    if (c->n == c->cap) {
        int nc = c->cap ? c->cap * 2 : 16;
        char **ni = realloc(c->items, (size_t)nc * sizeof(*ni));
        if (!ni)
            return -1;
        c->items = ni;
        c->cap = nc;
    }
    char *s = strdup(w);
    if (!s)
        return -1;
    c->items[c->n++] = s;
    return 0;
}

void sh_compl_free(sh_compl_t *c)
{
    for (int i = 0; i < c->n; i++)
        free(c->items[i]);
    free(c->items);
    c->items = NULL;
    c->n = c->cap = 0;
}

/* ======================= line editor ======================================= */
static inline bool is_cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

static int cell_width(const char *s, size_t len)
{
#ifdef CZ_IME_SKK
    if ((unsigned char)*s >= 0x80) {
        uint32_t cp;
        if (cz_utf8_decode(s, len, &cp) > 0)
            return cz_vt_wcwidth(cp);
    }
#else
    (void)s;
    (void)len;
#endif
    return 1;
}

int sh_visible_width(const char *s)
{
    int w = 0;
    for (size_t i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x1b) {
            if (s[i + 1] == '[') {
                i += 2;
                while (s[i] && !(s[i] >= 0x40 && s[i] <= 0x7e))
                    i++;
                if (!s[i])
                    break;
            } else if (s[i + 1] == ']') {       /* OSC ... BEL / ST */
                i += 2;
                while (s[i] && s[i] != 0x07 && !(s[i] == 0x1b && s[i + 1] == '\\'))
                    i++;
                if (!s[i])
                    break;
                if (s[i] == 0x1b)
                    i++;
            } else if (s[i + 1]) {
                i++;
            }
            continue;
        }
        if (c < 0x20 || c == 0x7f || is_cont((char)c))
            continue;
        w += cell_width(s + i, c < 128 ? 1 : strlen(s + i));
    }
    return w;
}

static int cols_between(const char *s, size_t a, size_t b)
{
    int n = 0;
    for (size_t i = a; i < b; i++)
        if (!is_cont(s[i]))
            n += cell_width(s + i, b - i);
    return n;
}

static size_t byte_at_col(const char *s, size_t len, int col)
{
    int c = 0;
    for (size_t i = 0; i < len; i++) {
        if (is_cont(s[i]))
            continue;
        if (c >= col)
            return i;
        c += cell_width(s + i, len - i);
    }
    return len;
}

static size_t prev_cp(const char *s, size_t pos)
{
    if (pos == 0)
        return 0;
    pos--;
    while (pos > 0 && is_cont(s[pos]))
        pos--;
    return pos;
}

static size_t next_cp(const char *s, size_t len, size_t pos)
{
    if (pos >= len)
        return len;
    pos++;
    while (pos < len && is_cont(s[pos]))
        pos++;
    return pos;
}

static void out_flush(sh_ledit_t *e)
{
    if (e->olen) {
        e->write(e->wctx, e->obuf, e->olen);
        e->olen = 0;
    }
}

static void out(sh_ledit_t *e, const char *s, size_t n)
{
    while (n) {
        if (e->olen == sizeof(e->obuf))
            out_flush(e);
        size_t k = sizeof(e->obuf) - e->olen;
        if (k > n)
            k = n;
        memcpy(e->obuf + e->olen, s, k);
        e->olen += k;
        s += k;
        n -= k;
    }
}

static void outs(sh_ledit_t *e, const char *s) { out(e, s, strlen(s)); }

static int avail_cols(const sh_ledit_t *e)
{
    int a = e->cols - e->plen - 1;     /* keep the last column free (no auto-wrap) */
    return a < 8 ? 8 : a;
}

static void refresh(sh_ledit_t *e)
{
    if (e->flags & SH_LE_NOECHO)
        return;
    int avail = avail_cols(e);
    int cur = cols_between(e->buf, 0, e->pos);
    int total = cur + cols_between(e->buf, e->pos, e->len);
    if (e->scroll > 0 && total + 1 - e->scroll < avail) {
        e->scroll = total + 1 - avail;
        if (e->scroll < 0)
            e->scroll = 0;
    }
    if (cur < e->scroll)
        e->scroll = cur;
    if (cur >= e->scroll + avail)
        e->scroll = cur - avail + 1;
    size_t sb = byte_at_col(e->buf, e->len, e->scroll);
#ifdef CZ_IME_SKK
    e->scroll = cols_between(e->buf, 0, sb);
#endif
    size_t eb = byte_at_col(e->buf, e->len, e->scroll + avail);
    outs(e, "\r");
    outs(e, e->prompt);
    out(e, e->buf + sb, eb - sb);
    outs(e, "\x1b[K\r");
    int move = e->plen + cur - e->scroll;
    if (move > 0) {
        char tmp[16];
        int n = snprintf(tmp, sizeof(tmp), "\x1b[%dC", move);
        out(e, tmp, (size_t)n);
    }
    out_flush(e);
}

static bool ed_insert(sh_ledit_t *e, const char *s, size_t n)
{
    if (e->len + n >= e->cap)
        return false;
    memmove(e->buf + e->pos + n, e->buf + e->pos, e->len - e->pos + 1);
    memcpy(e->buf + e->pos, s, n);
    e->pos += n;
    e->len += n;
    return true;
}

static void ed_delete(sh_ledit_t *e, size_t from, size_t to)
{
    if (to <= from)
        return;
    memmove(e->buf + from, e->buf + to, e->len - to + 1);
    e->len -= to - from;
    if (e->pos >= to)
        e->pos -= to - from;
    else if (e->pos > from)
        e->pos = from;
}

static void set_kill(sh_ledit_t *e, size_t from, size_t to)
{
    if (to <= from)
        return;
    free(e->kill);
    e->kill = strndup(e->buf + from, to - from);
}

static bool is_wordch(char c, bool ws_only)
{
    if (ws_only)
        return c != ' ' && c != '\t';
    return (unsigned char)c >= 0x80 || isalnum((unsigned char)c) || c == '_';
}

static size_t word_left(const sh_ledit_t *e, bool ws_only)
{
    size_t p = e->pos;
    while (p > 0 && !is_wordch(e->buf[p - 1], ws_only))
        p--;
    while (p > 0 && is_wordch(e->buf[p - 1], ws_only))
        p--;
    return p;
}

static size_t word_right(const sh_ledit_t *e)
{
    size_t p = e->pos;
    while (p < e->len && !is_wordch(e->buf[p], false))
        p++;
    while (p < e->len && is_wordch(e->buf[p], false))
        p++;
    return p;
}

static void load_line(sh_ledit_t *e, const char *s)
{
    size_t n = strlen(s);
    if (n >= e->cap)
        n = e->cap - 1;
    memcpy(e->buf, s, n);
    e->buf[n] = 0;
    e->len = e->pos = n;
    e->scroll = 0;
}

static void hist_move(sh_ledit_t *e, int dir)
{
    if (!e->hist || (e->flags & SH_LE_NOHIST))
        return;
    int n = e->hist->count;
    if (e->hidx > n)
        e->hidx = n;
    if (dir < 0) {
        if (e->hidx == 0)
            return;
        if (e->hidx == n) {
            free(e->saved);
            e->saved = strdup(e->buf);
        }
        e->hidx--;
        load_line(e, e->hist->items[e->hidx]);
    } else {
        if (e->hidx >= n)
            return;
        e->hidx++;
        if (e->hidx == n) {
            load_line(e, e->saved ? e->saved : "");
            free(e->saved);
            e->saved = NULL;
        } else {
            load_line(e, e->hist->items[e->hidx]);
        }
    }
    refresh(e);
}

/* ---- completion ---- */
static bool word_break(char c)
{
    return c == ' ' || c == '\t' || c == ';' || c == '&' || c == '|' || c == '<' || c == '>';
}

static bool needs_escape(char c)
{
    return word_break(c) || c == '\\' || c == '\'' || c == '"' || c == '$' || c == '#' || c == '~';
}

static const char *display_name(const char *s)
{
    size_t end = strlen(s);
    if (end && s[end - 1] == '/')
        end--;
    while (end > 0 && s[end - 1] != '/')
        end--;
    return s + end;
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void list_candidates(sh_ledit_t *e, sh_compl_t *c)
{
    int w = 0;
    for (int i = 0; i < c->n; i++) {
        int l = (int)strlen(display_name(c->items[i]));
        if (l > w)
            w = l;
    }
    w += 2;
    int per = e->cols / w;
    if (per < 1)
        per = 1;
    int rows = (c->n + per - 1) / per;
    outs(e, "\r\n");
    for (int r = 0; r < rows; r++) {
        for (int col = 0; col < per; col++) {
            int idx = col * rows + r;
            if (idx >= c->n)
                break;
            const char *name = display_name(c->items[idx]);
            outs(e, name);
            if (col + 1 < per && idx + rows < c->n)
                for (int k = (int)strlen(name); k < w; k++)
                    out(e, " ", 1);
        }
        outs(e, "\r\n");
    }
    refresh(e);
}

static void do_complete(sh_ledit_t *e)
{
    if (!e->complete || (e->flags & SH_LE_NOCOMPLETE))
        return;
    size_t ws = e->pos;
    while (ws > 0) {
        char ch = e->buf[ws - 1];
        if (word_break(ch) && !(ws >= 2 && e->buf[ws - 2] == '\\'))
            break;
        ws--;
    }
    char quote = 0;
    size_t wb = ws;
    if (wb < e->pos && (e->buf[wb] == '"' || e->buf[wb] == '\'')) {
        quote = e->buf[wb];
        wb++;
    }
    char word[256];
    size_t wn = 0;
    for (size_t i = wb; i < e->pos && wn < sizeof(word) - 1; i++) {
        char ch = e->buf[i];
        if (!quote && ch == '\\' && i + 1 < e->pos)
            ch = e->buf[++i];
        else if (quote && ch == quote)
            continue;
        word[wn++] = ch;
    }
    word[wn] = 0;
    size_t k = ws;
    while (k > 0 && (e->buf[k - 1] == ' ' || e->buf[k - 1] == '\t'))
        k--;
    bool cmdpos = k == 0 || e->buf[k - 1] == ';' || e->buf[k - 1] == '&' || e->buf[k - 1] == '|';

    sh_compl_t c = { 0 };
    e->complete(e->cctx, word, cmdpos, &c);
    if (c.n == 0) {
        sh_compl_free(&c);
        return;
    }
    qsort(c.items, (size_t)c.n, sizeof(char *), cmp_str);
    const char *rep = c.items[0];
    size_t replen = strlen(rep);
    bool final = c.n == 1;
    if (!final) {
        for (int i = 1; i < c.n; i++) {
            size_t j = 0;
            while (j < replen && c.items[i][j] == rep[j])
                j++;
            replen = j;
        }
        if (replen <= wn) {
            list_candidates(e, &c);
            sh_compl_free(&c);
            return;
        }
    }
    char tmp[600];
    size_t tn = 0;
    if (quote)
        tmp[tn++] = quote;
    for (size_t i = 0; i < replen && tn < sizeof(tmp) - 4; i++) {
        char ch = rep[i];
        if (!quote && needs_escape(ch))
            tmp[tn++] = '\\';
        else if (quote == '"' && (ch == '"' || ch == '\\' || ch == '$'))
            tmp[tn++] = '\\';
        tmp[tn++] = ch;
    }
    if (final && replen && rep[replen - 1] != '/') {
        if (quote)
            tmp[tn++] = quote;
        tmp[tn++] = ' ';
    }
    sh_compl_free(&c);
    if (e->len - (e->pos - ws) + tn >= e->cap)
        return;
    ed_delete(e, ws, e->pos);
    ed_insert(e, tmp, tn);
    refresh(e);
}

void sh_ledit_init(sh_ledit_t *e, char *buf, size_t cap, const char *prompt, int cols, int flags,
                   sh_hist_t *hist, sh_write_fn write, void *wctx)
{
    memset(e, 0, sizeof(*e));
    e->buf = buf;
    e->cap = cap;
    buf[0] = 0;
    e->prompt = prompt ? prompt : "";
    e->plen = sh_visible_width(e->prompt);
    e->cols = cols > 0 ? cols : 80;
    e->flags = flags;
    e->hist = hist;
    e->hidx = hist ? hist->count : 0;
    e->write = write;
    e->wctx = wctx;
}

void sh_ledit_start(sh_ledit_t *e)
{
    if (e->flags & SH_LE_NOECHO) {
        outs(e, e->prompt);
        out_flush(e);
    } else {
        refresh(e);
    }
}

/* The terminal has another width.  A narrower one wrapped the line that was
 * drawn (ours, and most others, break lines again): go to its first row and
 * clear from there; the next refresh draws it. */
void sh_ledit_resize(sh_ledit_t *e, int cols)
{
    if (cols <= 0 || cols == e->cols)
        return;
    if (!(e->flags & SH_LE_NOECHO)) {
        int at = e->plen + cols_between(e->buf, 0, e->pos) - e->scroll;
        if (at > 0 && e->pos == e->len)
            at--;                            /* behind the last character: still on its row */
        if (at >= cols) {
            char tmp[24];
            int n = snprintf(tmp, sizeof(tmp), "\x1b[%dA\r\x1b[J", at / cols);
            out(e, tmp, (size_t)n);
        } else {
            outs(e, "\r\x1b[J");
        }
    }
    e->cols = cols;
    refresh(e);
}

void sh_ledit_hide(sh_ledit_t *e)
{
    outs(e, "\r\x1b[K");
    out_flush(e);
}

void sh_ledit_show(sh_ledit_t *e) { sh_ledit_start(e); }

void sh_ledit_done(sh_ledit_t *e)
{
    free(e->saved);
    free(e->kill);
    e->saved = e->kill = NULL;
}

int sh_ledit_feed(sh_ledit_t *e, int key)
{
    switch (key) {
    case '\r':
        outs(e, "\r\n");
        out_flush(e);
        if (e->hist && !(e->flags & SH_LE_NOHIST))
            sh_hist_add(e->hist, e->buf);
        return SH_LE_DONE;
    case CZ_TTY_CTRL('c'):
        outs(e, "^C\r\n");
        out_flush(e);
        e->len = e->pos = 0;
        e->buf[0] = 0;
        return SH_LE_INTR;
    case CZ_TTY_CTRL('d'):
        if (e->len == 0) {
            outs(e, "\r\n");
            out_flush(e);
            return SH_LE_EOF;
        }
        /* delete the char under the cursor */
        /* fall through */
    case CZ_TTY_KEY_DELETE:
        if (e->pos < e->len) {
            ed_delete(e, e->pos, next_cp(e->buf, e->len, e->pos));
            refresh(e);
        }
        break;
    case CZ_TTY_KEY_BACKSPACE:
        if (e->pos > 0) {
            ed_delete(e, prev_cp(e->buf, e->pos), e->pos);
            refresh(e);
        }
        break;
    case CZ_TTY_CTRL('a'):
    case CZ_TTY_KEY_HOME:
        e->pos = 0;
        refresh(e);
        break;
    case CZ_TTY_CTRL('e'):
    case CZ_TTY_KEY_END:
        e->pos = e->len;
        refresh(e);
        break;
    case CZ_TTY_CTRL('b'):
    case CZ_TTY_KEY_LEFT:
        if (e->pos > 0) {
            e->pos = prev_cp(e->buf, e->pos);
            refresh(e);
        }
        break;
    case CZ_TTY_CTRL('f'):
    case CZ_TTY_KEY_RIGHT:
        if (e->pos < e->len) {
            e->pos = next_cp(e->buf, e->len, e->pos);
            refresh(e);
        }
        break;
    case CZ_TTY_KEY_WORD_LEFT:
        e->pos = word_left(e, false);
        refresh(e);
        break;
    case CZ_TTY_KEY_WORD_RIGHT:
        e->pos = word_right(e);
        refresh(e);
        break;
    case CZ_TTY_CTRL('k'):
        set_kill(e, e->pos, e->len);
        ed_delete(e, e->pos, e->len);
        refresh(e);
        break;
    case CZ_TTY_CTRL('u'):
        set_kill(e, 0, e->pos);
        ed_delete(e, 0, e->pos);
        refresh(e);
        break;
    case CZ_TTY_CTRL('w'):
    case CZ_TTY_KEY_WORD_RUBOUT: {
        size_t p = word_left(e, key == CZ_TTY_CTRL('w'));
        set_kill(e, p, e->pos);
        ed_delete(e, p, e->pos);
        refresh(e);
        break;
    }
    case CZ_TTY_CTRL('y'):
        if (e->kill && ed_insert(e, e->kill, strlen(e->kill)))
            refresh(e);
        break;
    case CZ_TTY_CTRL('l'):
        outs(e, "\x1b[H\x1b[2J");
        refresh(e);
        break;
    case CZ_TTY_CTRL('p'):
    case CZ_TTY_KEY_UP:
        hist_move(e, -1);
        break;
    case CZ_TTY_CTRL('n'):
    case CZ_TTY_KEY_DOWN:
        hist_move(e, 1);
        break;
    case '\t':
        do_complete(e);
        break;
    default:
        if (key >= 0x20 && key <= 0xff && key != 0x7f) {
            char ch = (char)key;
            bool at_end = e->pos == e->len;
            if (!ed_insert(e, &ch, 1))
                break;
            if (e->flags & SH_LE_NOECHO)
                break;
            if (at_end && cols_between(e->buf, 0, e->pos) - e->scroll < avail_cols(e)) {
                out(e, &ch, 1);
                out_flush(e);
                break;
            }
            refresh(e);
        }
        break;
    }
    return SH_LE_MORE;
}
