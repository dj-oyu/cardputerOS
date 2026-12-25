/* edit FILE: a tiny full-screen ANSI text editor.
 * Keys: arrows, Home/End, PgUp/PgDn, typing, Backspace/Delete, Enter, Tab,
 * Ctrl+S save, Ctrl+Q (or Ctrl+C) quit, Ctrl+K cut line (to the clipboard;
 * several in a row collect), Ctrl+V paste, Ctrl+Z stop (fg continues),
 * Ctrl+L redraw.
 * The screen size comes from the tty; the last row is the status line.
 * Only the cursor line is redrawn while typing (cheap over serial).      */
#include "sh_priv.h"
#include <cz/clipboard.h>

#define TABSTOP   4
#define MAX_FILE  (1024 * 1024)

typedef struct {
    char *s;
    int   len, cap;
} eline_t;

typedef struct {
    cz_tty_t *t;
    eline_t  *ln;
    int       n, cap;
    int       cx, cy;               /* cursor: byte in line, line index */
    int       rowoff, coloff;       /* scroll (coloff in screen columns) */
    int       rows, cols;           /* text rows (screen rows - 1)       */
    bool      dirty, quit_armed, crlf, full;
    bool      cutting;              /* the last key was Ctrl+K */
    char      path[SH_PATH_MAX];
    const char *name;
    char      msg[96];
    u64       msg_until;
    char     *ob;                   /* output buffer */
    size_t    olen, ocap;
} ed_t;

/* ---- output buffer ---- */
static void ob_put(ed_t *e, const char *s, size_t n)
{
    if (e->olen + n > e->ocap) {
        size_t nc = (e->olen + n) * 2 + 256;
        char *nb = cz_realloc(e->ob, nc);
        if (!nb)
            return;
        e->ob = nb;
        e->ocap = nc;
    }
    memcpy(e->ob + e->olen, s, n);
    e->olen += n;
}

static void ob_str(ed_t *e, const char *s) { ob_put(e, s, strlen(s)); }

static void ob_flush(ed_t *e)
{
    if (e->olen) {
        cz_tty_t *t = e->t;
        t->write(t, e->ob, e->olen);
        e->olen = 0;
    }
}

/* ---- lines ---- */
static bool line_reserve(eline_t *l, int need)
{
    if (need + 1 <= l->cap)
        return true;
    int nc = (need + 1) * 3 / 2 + 16;
    char *ns = cz_realloc(l->s, (size_t)nc);
    if (!ns)
        return false;
    l->s = ns;
    l->cap = nc;
    return true;
}

static bool insert_line(ed_t *e, int at, const char *s, int len)
{
    if (e->n == e->cap) {
        int nc = e->cap ? e->cap * 2 : 64;
        eline_t *nl = cz_realloc(e->ln, (size_t)nc * sizeof(*nl));
        if (!nl)
            return false;
        e->ln = nl;
        e->cap = nc;
    }
    eline_t l = { NULL, 0, 0 };
    if (!line_reserve(&l, len))
        return false;
    memcpy(l.s, s, (size_t)len);
    l.s[len] = 0;
    l.len = len;
    memmove(&e->ln[at + 1], &e->ln[at], (size_t)(e->n - at) * sizeof(eline_t));
    e->ln[at] = l;
    e->n++;
    return true;
}

static void delete_line(ed_t *e, int at)
{
    cz_free(e->ln[at].s);
    memmove(&e->ln[at], &e->ln[at + 1], (size_t)(e->n - at - 1) * sizeof(eline_t));
    e->n--;
}

static void free_lines(ed_t *e)
{
    for (int i = 0; i < e->n; i++)
        cz_free(e->ln[i].s);
    cz_free(e->ln);
    e->ln = NULL;
    e->n = e->cap = 0;
}

/* ---- columns: tabs expand, UTF-8 continuation bytes take no space ---- */
static int cx_to_rx(const eline_t *l, int cx)
{
    int rx = 0;
    for (int i = 0; i < cx && i < l->len; i++) {
        unsigned char c = (unsigned char)l->s[i];
        if (c == '\t')
            rx += TABSTOP - rx % TABSTOP;
        else if ((c & 0xC0) != 0x80)
            rx++;
    }
    return rx;
}

static void set_msg(ed_t *e, const char *m)
{
    strlcpy(e->msg, m, sizeof(e->msg));
    e->msg_until = cz_time_ms() + 4000;
}

/* ---- load / save ---- */
static int load(ed_t *e)
{
    char *data = NULL;
    size_t len = 0;
    int r = sh_read_file(e->path, MAX_FILE, &data, &len);
    if (r == -CZ_ENOENT) {
        set_msg(e, "New file");
        return insert_line(e, 0, "", 0) ? 0 : -CZ_ENOMEM;
    }
    if (r < 0)
        return r;
    /* lines = split(data, '\n'): a trailing newline gives a final empty
     * line, so save() = join(lines, '\n') round-trips the file exactly. */
    size_t p = 0;
    for (;;) {
        size_t q = p;
        while (q < len && data[q] != '\n')
            q++;
        size_t l = q - p;
        if (q < len && l && data[p + l - 1] == '\r') {
            l--;
            e->crlf = true;
        }
        if (!insert_line(e, e->n, data + p, (int)l)) {
            cz_free(data);
            return -CZ_ENOMEM;
        }
        if (q >= len)
            break;
        p = q + 1;
    }
    cz_free(data);
    if (e->n == 0 && !insert_line(e, 0, "", 0))
        return -CZ_ENOMEM;
    return 0;
}

static int save(ed_t *e)
{
    cz_file_t *f;
    int r = cz_open(e->path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f);
    if (r < 0)
        return r;
    u64 total = 0;
    const char *eol = e->crlf ? "\r\n" : "\n";
    size_t eoll = strlen(eol);
    for (int i = 0; i < e->n && r >= 0; i++) {
        if (e->ln[i].len) {
            ssize_t w = cz_write(f, e->ln[i].s, (size_t)e->ln[i].len);
            if (w != e->ln[i].len)
                r = w < 0 ? (int)w : -CZ_ENOSPC;
            total += (u64)e->ln[i].len;
        }
        /* lines are joined with newlines, and a non-empty last line gets
         * one too (text files end with '\n') */
        if (r >= 0 && (i + 1 < e->n || e->ln[i].len > 0)) {
            if (cz_write(f, eol, eoll) != (ssize_t)eoll)
                r = -CZ_ENOSPC;
            total += eoll;
        }
    }
    int cr = cz_close(f);
    if (r >= 0 && cr < 0)
        r = cr;
    if (r < 0)
        return r;
    char m[64];
    snprintf(m, sizeof(m), "Saved %llu bytes", (unsigned long long)total);
    set_msg(e, m);
    e->dirty = false;
    return 0;
}

/* ---- drawing ---- */
static void draw_row(ed_t *e, int y)
{
    char tmp[16];
    int fr = y + e->rowoff;
    snprintf(tmp, sizeof(tmp), "\x1b[%d;1H", y + 1);
    ob_str(e, tmp);
    if (fr < e->n) {
        const eline_t *l = &e->ln[fr];
        int rx = 0;
        for (int i = 0; i < l->len; i++) {
            unsigned char c = (unsigned char)l->s[i];
            if (c == '\t') {
                int nx = rx + TABSTOP - rx % TABSTOP;
                for (; rx < nx; rx++)
                    if (rx >= e->coloff && rx < e->coloff + e->cols)
                        ob_put(e, " ", 1);
                continue;
            }
            if ((c & 0xC0) == 0x80) {            /* continuation of a visible char */
                if (rx - 1 >= e->coloff && rx - 1 < e->coloff + e->cols)
                    ob_put(e, (char *)&c, 1);
                continue;
            }
            if (rx >= e->coloff && rx < e->coloff + e->cols) {
                char ch = (c < 0x20 || c == 0x7f) ? '?' : (char)c;
                ob_put(e, &ch, 1);
            }
            rx++;
            if (rx >= e->coloff + e->cols && c < 0x80)
                break;
        }
    } else {
        ob_str(e, "\x1b[2m~\x1b[0m");
    }
    ob_str(e, "\x1b[K");
}

static void draw_status(ed_t *e)
{
    char left[128], right[64], line[300];
    snprintf(left, sizeof(left), " %s%s", e->name, e->dirty ? " [+]" : "");
    snprintf(right, sizeof(right), "Ln %d/%d Col %d ", e->cy + 1, e->n, cx_to_rx(&e->ln[e->cy], e->cx) + 1);
    const char *mid = cz_time_ms() < e->msg_until ? e->msg : "^S save ^Q quit";
    snprintf(line, sizeof(line), "%s | %s", left, mid);
    int w = e->cols, ll = (int)strlen(line), rl = (int)strlen(right);
    if (ll > w)
        ll = w;
    char tmp[24];
    snprintf(tmp, sizeof(tmp), "\x1b[%d;1H\x1b[7m", e->rows + 1);
    ob_str(e, tmp);
    ob_put(e, line, (size_t)ll);
    int pad = w - ll - rl;
    if (pad < 1) {
        for (int i = ll; i < w; i++)
            ob_put(e, " ", 1);
    } else {
        for (int i = 0; i < pad; i++)
            ob_put(e, " ", 1);
        ob_put(e, right, (size_t)rl);
    }
    ob_str(e, "\x1b[0m");
}

static void refresh(ed_t *e)
{
    /* keep the cursor visible */
    int rx = cx_to_rx(&e->ln[e->cy], e->cx);
    int oldr = e->rowoff, oldc = e->coloff;
    if (e->cy < e->rowoff)
        e->rowoff = e->cy;
    if (e->cy >= e->rowoff + e->rows)
        e->rowoff = e->cy - e->rows + 1;
    if (rx < e->coloff)
        e->coloff = rx;
    if (rx >= e->coloff + e->cols)
        e->coloff = rx - e->cols + 1;
    if (oldr != e->rowoff || oldc != e->coloff)
        e->full = true;
    ob_str(e, "\x1b[?25l");
    if (e->full) {
        for (int y = 0; y < e->rows; y++)
            draw_row(e, y);
        e->full = false;
    } else {
        draw_row(e, e->cy - e->rowoff);
    }
    draw_status(e);
    char tmp[24];
    snprintf(tmp, sizeof(tmp), "\x1b[%d;%dH\x1b[?25h", e->cy - e->rowoff + 1, rx - e->coloff + 1);
    ob_str(e, tmp);
    ob_flush(e);
}

/* ---- editing ---- */
static void ins_char(ed_t *e, char c)
{
    eline_t *l = &e->ln[e->cy];
    if (!line_reserve(l, l->len + 1))
        return;
    memmove(l->s + e->cx + 1, l->s + e->cx, (size_t)(l->len - e->cx + 1));
    l->s[e->cx++] = c;
    l->len++;
    e->dirty = true;
}

static void ins_newline(ed_t *e)
{
    eline_t *l = &e->ln[e->cy];
    if (!insert_line(e, e->cy + 1, l->s + e->cx, l->len - e->cx))
        return;
    l = &e->ln[e->cy];                      /* array may have moved */
    l->len = e->cx;
    l->s[l->len] = 0;
    e->cy++;
    e->cx = 0;
    e->dirty = e->full = true;
}

static int prev_cx(const eline_t *l, int cx)
{
    if (cx <= 0)
        return 0;
    cx--;
    while (cx > 0 && ((unsigned char)l->s[cx] & 0xC0) == 0x80)
        cx--;
    return cx;
}

static int next_cx(const eline_t *l, int cx)
{
    if (cx >= l->len)
        return l->len;
    cx++;
    while (cx < l->len && ((unsigned char)l->s[cx] & 0xC0) == 0x80)
        cx++;
    return cx;
}

static void join_next(ed_t *e)               /* append line cy+1 to cy */
{
    if (e->cy + 1 >= e->n)
        return;
    eline_t *l = &e->ln[e->cy], *nx = &e->ln[e->cy + 1];
    if (!line_reserve(l, l->len + nx->len))
        return;
    memcpy(l->s + l->len, nx->s, (size_t)nx->len + 1);
    l->len += nx->len;
    delete_line(e, e->cy + 1);
    e->dirty = e->full = true;
}

static void del_char(ed_t *e, bool backwards)
{
    eline_t *l = &e->ln[e->cy];
    if (backwards) {
        if (e->cx == 0) {
            if (e->cy == 0)
                return;
            e->cy--;
            e->cx = e->ln[e->cy].len;
            join_next(e);
            return;
        }
        int p = prev_cx(l, e->cx);
        memmove(l->s + p, l->s + e->cx, (size_t)(l->len - e->cx + 1));
        l->len -= e->cx - p;
        e->cx = p;
    } else {
        if (e->cx >= l->len) {
            join_next(e);
            return;
        }
        int q = next_cx(l, e->cx);
        memmove(l->s + e->cx, l->s + q, (size_t)(l->len - q + 1));
        l->len -= q - e->cx;
    }
    e->dirty = true;
}

static void clamp_cx(ed_t *e)
{
    if (e->cx > e->ln[e->cy].len)
        e->cx = e->ln[e->cy].len;
    while (e->cx > 0 && ((unsigned char)e->ln[e->cy].s[e->cx] & 0xC0) == 0x80)
        e->cx--;
}

/* Ctrl+K: the line goes to the clipboard, after the ones cut just before it */
static void cut_line(ed_t *e, bool more)
{
    const eline_t *l = &e->ln[e->cy];
    size_t n = 0;
    char *old = more ? cz_clipboard_dup(&n) : NULL;
    if (!old)
        n = 0;
    char *b = cz_malloc(n + (size_t)l->len + 1);
    if (b) {
        if (old)
            memcpy(b, old, n);
        memcpy(b + n, l->s, (size_t)l->len);
        b[n + (size_t)l->len] = '\n';
        if (cz_clipboard_set(b, n + (size_t)l->len + 1) < 0)
            set_msg(e, "Too much for the clipboard");
    }
    cz_free(b);
    cz_free(old);
}

static void paste(ed_t *e)
{
    size_t n = 0;
    char *b = cz_clipboard_dup(&n);
    if (!n)
        set_msg(e, "The clipboard is empty");
    for (size_t i = 0; i < n; i++) {
        if (b[i] == '\n')
            ins_newline(e);
        else if (b[i] == '\t' || (u8)b[i] >= 0x20)
            ins_char(e, b[i]);
    }
    cz_free(b);
}

/* also between keys: the terminal window may have been resized */
static void fit_screen(ed_t *e)
{
    int cols, rows;
    cz_tty_size(e->t, &cols, &rows);
    if (e->cols == cols && e->rows == rows - 1)
        return;
    e->cols = cols;
    e->rows = rows - 1;
    e->full = true;
}

static void open_screen(ed_t *e)
{
    fit_screen(e);
    e->full = true;
    ob_str(e, "\x1b[?1049h\x1b[H\x1b[2J");
}

static void close_screen(ed_t *e)
{
    ob_str(e, "\x1b[2J\x1b[H\x1b[?1049l");
    ob_flush(e);
}

/* returns false when the editor should quit */
static bool handle_key(ed_t *e, int k)
{
    bool was_armed = e->quit_armed, was_cutting = e->cutting;
    e->quit_armed = e->cutting = false;
    switch (k) {
    case CZ_TTY_CTRL('q'):
    case CZ_TTY_CTRL('c'):
        if (e->dirty && !was_armed) {
            set_msg(e, "Unsaved changes! ^Q again to discard, ^S to save");
            e->quit_armed = true;
            return true;
        }
        return false;
    case CZ_TTY_CTRL('s'): {
        int r = save(e);
        if (r < 0) {
            char m[96];
            snprintf(m, sizeof(m), "Save failed: %s", sh_strerror(r));
            set_msg(e, m);
        }
        return true;
    }
    case CZ_TTY_CTRL('l'):
        e->full = true;
        ob_str(e, "\x1b[2J");
        return true;
    case CZ_TTY_CTRL('v'):
        paste(e);
        return true;
    case CZ_TTY_CTRL('z'):
        close_screen(e);
        do {
            if (!cz_shell_suspend(e->t))
                break;
        } while (cz_shell_background(e->t));     /* bg: it needs the screen */
        open_screen(e);
        return true;
    case CZ_TTY_CTRL('k'):
        cut_line(e, was_cutting);
        e->cutting = true;
        if (e->n > 1) {
            delete_line(e, e->cy);
            if (e->cy >= e->n)
                e->cy = e->n - 1;
        } else {
            e->ln[0].len = 0;
            e->ln[0].s[0] = 0;
        }
        e->cx = 0;
        e->dirty = e->full = true;
        return true;
    case CZ_TTY_KEY_UP:
        if (e->cy > 0)
            e->cy--;
        clamp_cx(e);
        return true;
    case CZ_TTY_KEY_DOWN:
        if (e->cy + 1 < e->n)
            e->cy++;
        clamp_cx(e);
        return true;
    case CZ_TTY_KEY_LEFT:
        if (e->cx > 0)
            e->cx = prev_cx(&e->ln[e->cy], e->cx);
        else if (e->cy > 0) {
            e->cy--;
            e->cx = e->ln[e->cy].len;
        }
        return true;
    case CZ_TTY_KEY_RIGHT:
        if (e->cx < e->ln[e->cy].len)
            e->cx = next_cx(&e->ln[e->cy], e->cx);
        else if (e->cy + 1 < e->n) {
            e->cy++;
            e->cx = 0;
        }
        return true;
    case CZ_TTY_KEY_HOME:
    case CZ_TTY_CTRL('a'):
        e->cx = 0;
        return true;
    case CZ_TTY_KEY_END:
    case CZ_TTY_CTRL('e'):
        e->cx = e->ln[e->cy].len;
        return true;
    case CZ_TTY_KEY_PGUP:
        e->cy = e->cy > e->rows ? e->cy - e->rows : 0;
        clamp_cx(e);
        return true;
    case CZ_TTY_KEY_PGDN:
        e->cy = e->cy + e->rows < e->n ? e->cy + e->rows : e->n - 1;
        clamp_cx(e);
        return true;
    case '\r':
        ins_newline(e);
        return true;
    case CZ_TTY_KEY_BACKSPACE:
        del_char(e, true);
        return true;
    case CZ_TTY_KEY_DELETE:
    case CZ_TTY_CTRL('d'):
        del_char(e, false);
        return true;
    case '\t':
        ins_char(e, '\t');
        return true;
    default:
        if (k >= 0x20 && k <= 0xff && k != 0x7f)
            ins_char(e, (char)k);
        return true;
    }
}

static int cmd_edit(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "edit"))
        return 1;
    if (argc != 2) {
        cz_tty_puts(t, "usage: edit FILE\n");
        return 2;
    }
    if (!sh_is_terminal(t)) {
        cz_tty_puts(t, "edit: output is not a terminal\n");
        return 1;
    }
    ed_t *e = cz_calloc(1, sizeof(*e));
    if (!e)
        return cz_shell_error(t, "edit", NULL, -CZ_ENOMEM);
    e->t = t;
    if (cz_shell_path(t, argv[1], e->path, sizeof(e->path)) < 0) {
        cz_free(e);
        return cz_shell_error(t, "edit", argv[1], -CZ_EINVAL);
    }
    e->name = argv[1];
    cz_stat_t st;
    if (cz_stat(e->path, &st) == 0 && st.is_dir) {
        cz_free(e);
        return cz_shell_error(t, "edit", argv[1], -CZ_EISDIR);
    }
    int r = load(e);
    if (r < 0) {
        free_lines(e);
        cz_free(e);
        return cz_shell_error(t, "edit", argv[1], r);
    }
    while (cz_shell_background(t) && cz_shell_suspend(t))
        ;                                     /* `edit f &`: wait for fg */
    open_screen(e);
    for (;;) {
        fit_screen(e);
        refresh(e);
        u64 now = cz_time_ms();
        int timeout = e->msg_until > now ? (int)(e->msg_until - now) + 10 : -1;
        int k = cz_tty_getkey(t, timeout);
        if (k == -CZ_ETIMEDOUT)
            continue;                         /* message expired: redraw status */
        if (k < 0)
            break;                            /* tty closed */
        if (!handle_key(e, k))
            break;
    }
    close_screen(e);
    free_lines(e);
    cz_free(e->ob);
    cz_free(e);
    return 0;
}
CZ_SHELL_CMD(edit, "edit FILE - full-screen text editor (^S save, ^Q quit)", cmd_edit);
