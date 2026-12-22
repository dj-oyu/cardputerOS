/* Selecting text of a terminal emulator and turning text into terminal input:
 * portable (host tests in tests/host/term/test_select.c).
 *
 * Positions name a line by its number since the terminal was created, so they
 * stay on the same text while new output scrolls it into the scrollback.     */
#include <cz/term_vt.h>
#include <cz/utf8.h>
#include <stdlib.h>
#include <string.h>

int cz_vt_line_first(cz_vt_t *vt)
{
    return (int)cz_vt_scrolled_lines(vt) - cz_vt_scrollback_count(vt);
}

int cz_vt_line_last(cz_vt_t *vt)
{
    int rows;
    cz_vt_size(vt, NULL, &rows);
    return (int)cz_vt_scrolled_lines(vt) + rows - 1;
}

const cz_vt_cell_t *cz_vt_line(cz_vt_t *vt, int line)
{
    if (line < cz_vt_line_first(vt) || line > cz_vt_line_last(vt))
        return NULL;
    int r = line - (int)cz_vt_scrolled_lines(vt);
    return r >= 0 ? cz_vt_row(vt, r) : cz_vt_view_row(vt, -r, 0);
}

static int ncols(cz_vt_t *vt)
{
    int c;
    cz_vt_size(vt, &c, NULL);
    return c;
}

static bool wraps(cz_vt_t *vt, int line)
{
    const cz_vt_cell_t *r = cz_vt_line(vt, line);
    return r && (r[ncols(vt) - 1].attr & CZ_VT_A_WRAP) && line < cz_vt_line_last(vt);
}

int cz_vt_pos_cmp(cz_vt_pos_t a, cz_vt_pos_t b)
{
    return a.line != b.line ? (a.line < b.line ? -1 : 1) : a.col != b.col ? (a.col < b.col ? -1 : 1) : 0;
}

cz_vt_pos_t cz_vt_pos_clamp(cz_vt_t *vt, cz_vt_pos_t p)
{
    p.line = CZ_CLAMP(p.line, cz_vt_line_first(vt), cz_vt_line_last(vt));
    p.col = CZ_CLAMP(p.col, 0, ncols(vt) - 1);
    const cz_vt_cell_t *r = cz_vt_line(vt, p.line);
    if (p.col > 0 && (r[p.col].attr & CZ_VT_A_WIDE_CONT))
        p.col--;
    return p;
}

/* The empty last cell of a row whose next character was too wide for it. */
static bool wrap_pad(cz_vt_t *vt, cz_vt_pos_t p)
{
    return p.col == ncols(vt) - 1 && !cz_vt_line(vt, p.line)[p.col].cp &&
           !(cz_vt_line(vt, p.line)[p.col].attr & CZ_VT_A_WIDE_CONT) && wraps(vt, p.line);
}

/* One character on: *p moves over wrapped line ends (any: over every line
 * end).  False at the end of the text. */
static bool step(cz_vt_t *vt, cz_vt_pos_t *p, int dir, bool any)
{
    cz_vt_pos_t q = *p;
    const cz_vt_cell_t *r = cz_vt_line(vt, q.line);
    if (dir > 0) {
        q.col += (r[q.col].attr & CZ_VT_A_WIDE) ? 2 : 1;
        if (q.col < ncols(vt) && wrap_pad(vt, q))
            q.col++;
        if (q.col >= ncols(vt)) {
            if (any ? q.line >= cz_vt_line_last(vt) : !wraps(vt, q.line))
                return false;
            q.line++;
            q.col = 0;
        }
    } else if (q.col > 0) {
        q.col--;
    } else {
        if (q.line <= cz_vt_line_first(vt) || (!any && !wraps(vt, q.line - 1)))
            return false;
        q.line--;
        q.col = ncols(vt) - 1;
        if (q.col > 0 && wrap_pad(vt, q))
            q.col--;
    }
    *p = cz_vt_pos_clamp(vt, q);
    return true;
}

static u32 cp_at(cz_vt_t *vt, cz_vt_pos_t p)
{
    return cz_vt_line(vt, p.line)[p.col].cp;
}

/* 0 blank, 1 part of a word (names, paths, URLs), 2 other */
static int char_class(u32 c)
{
    if (c == 0 || c == ' ' || c == 0xA0 || c == 0x3000)
        return 0;
    if (c >= 0x80)
        return (c >= 0x2000 && c < 0x2E80) || (c >= 0x3001 && c <= 0x3002) ? 2 : 1;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
        return 1;
    return strchr("-_./~:@%+=?&#,", (int)c) ? 1 : 2;
}

cz_vt_pos_t cz_vt_word_next(cz_vt_t *vt, cz_vt_pos_t p, int dir)
{
    p = cz_vt_pos_clamp(vt, p);
    if (dir > 0) {                              /* the start of the next word */
        int c = char_class(cp_at(vt, p)), line = p.line;
        while (c && char_class(cp_at(vt, p)) == c && (p.line == line || wraps(vt, p.line - 1)))
            if (!step(vt, &p, 1, true))
                return p;
        while (!char_class(cp_at(vt, p)))
            if (!step(vt, &p, 1, true))
                return p;
        return p;
    }
    if (!step(vt, &p, -1, true))
        return p;
    while (!char_class(cp_at(vt, p)))
        if (!step(vt, &p, -1, true))
            return p;
    int c = char_class(cp_at(vt, p));
    cz_vt_pos_t q = p;
    while (step(vt, &q, -1, false) && char_class(cp_at(vt, q)) == c)
        p = q;
    return p;
}

int cz_vt_line_end(cz_vt_t *vt, int line)
{
    const cz_vt_cell_t *r = cz_vt_line(vt, line);
    int x = ncols(vt) - 1;
    while (r && x > 0 && (r[x].cp == 0 || r[x].cp == ' ') && !(r[x].attr & CZ_VT_A_WIDE_CONT))
        x--;
    return x;
}

void cz_vt_sel_range(cz_vt_t *vt, cz_vt_pos_t a, cz_vt_pos_t b, int unit, cz_vt_pos_t *from, cz_vt_pos_t *to)
{
    a = cz_vt_pos_clamp(vt, a);
    b = cz_vt_pos_clamp(vt, b);
    if (cz_vt_pos_cmp(a, b) > 0) {
        cz_vt_pos_t x = a;
        a = b;
        b = x;
    }
    if (unit == CZ_VT_SEL_LINE) {
        while (a.line > cz_vt_line_first(vt) && wraps(vt, a.line - 1))
            a.line--;
        while (wraps(vt, b.line))
            b.line++;
        a.col = 0;
        b.col = ncols(vt) - 1;
    } else if (unit == CZ_VT_SEL_WORD) {
        cz_vt_pos_t q = a;
        int c = char_class(cp_at(vt, a));
        while (c == 1 && step(vt, &q, -1, false) && char_class(cp_at(vt, q)) == c)
            a = q;
        q = b;
        c = char_class(cp_at(vt, b));
        while (c == 1 && step(vt, &q, 1, false) && char_class(cp_at(vt, q)) == c)
            b = q;
    }
    if (b.col + 1 < ncols(vt) && (cz_vt_line(vt, b.line)[b.col].attr & CZ_VT_A_WIDE))
        b.col++;
    *from = a;
    *to = b;
}

char *cz_vt_copy_text(cz_vt_t *vt, cz_vt_pos_t from, cz_vt_pos_t to, size_t *len)
{
    int cols = ncols(vt);
    from.line = CZ_MAX(from.line, cz_vt_line_first(vt));
    to.line = CZ_MIN(to.line, cz_vt_line_last(vt));
    size_t n = 0, cap = 0;
    char *out = NULL;
    for (int l = from.line; l <= to.line; l++) {
        const cz_vt_cell_t *r = cz_vt_line(vt, l);
        int x0 = l == from.line ? from.col : 0, x1 = l == to.line ? CZ_MIN(to.col, cols - 1) : cols - 1;
        bool wrap = wraps(vt, l);
        if (n + (size_t)cols * 4 + 2 > cap) {
            cap = cap * 2 + (size_t)cols * 4 + 256;
            char *no = realloc(out, cap);
            if (!no) {
                free(out);
                return NULL;
            }
            out = no;
        }
        /* blanks up to the end of the line are not text, unless it goes on */
        size_t keep = n;
        for (int x = x0; x <= x1; x++) {
            if (r[x].attr & CZ_VT_A_WIDE_CONT)
                continue;
            if (wrap && x == cols - 1 && !r[x].cp)
                continue;                       /* a wide character did not fit here */
            u32 c = r[x].cp ? r[x].cp : ' ';
            n += (size_t)cz_utf8_encode(c, out + n);
            if (c != ' ')
                keep = n;
        }
        if (!wrap && x1 >= cz_vt_line_end(vt, l))
            n = keep;
        if (!wrap && l < to.line)
            out[n++] = '\n';
    }
    if (!out && !(out = malloc(1)))
        return NULL;
    while (n && out[n - 1] == '\n')             /* empty rows below the text */
        n--;
    out[n] = 0;
    if (len)
        *len = n;
    return out;
}

size_t cz_term_paste_encode(const char *text, size_t n, bool bracketed, char *out)
{
    size_t o = 0;
    if (bracketed) {
        memcpy(out, "\x1b[200~", 6);
        o = 6;
    }
    for (size_t i = 0; i < n; i++) {
        u8 c = (u8)text[i];
        if (c == '\n' || c == '\r') {
            if (c == '\r' && i + 1 < n && text[i + 1] == '\n')
                i++;
            out[o++] = '\r';                    /* what Enter sends */
        } else if (c == 0xC2 && i + 1 < n && (u8)text[i + 1] >= 0x80 && (u8)text[i + 1] < 0xA0) {
            i++;                                /* C1 controls: U+009B is CSI */
        } else if (c == '\t' || (c >= 0x20 && c != 0x7f)) {
            out[o++] = (char)c;
        }
    }
    if (bracketed) {
        memcpy(out + o, "\x1b[201~", 6);
        o += 6;
    }
    return o;
}
