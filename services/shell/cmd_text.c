/* Text filters for pipes: grep, wc, sort.  Each reads its FILE arguments, or
 * stdin when there are none and stdin is a pipe or "< FILE".               */
#include "sh_priv.h"
#include <ctype.h>

#define LR_BUF   8192
#define SORT_MAX (8u * 1024 * 1024)   /* bytes sort keeps in memory */

/* ---- line reader over a file or stdin ---------------------------------------------- */
typedef struct {
    cz_tty_t  *t;
    cz_file_t *f;              /* NULL: stdin */
    char      *buf;
    size_t     len, pos;
    bool       eof;
    int        err;
    u64        bytes;
} lr_t;

static int lr_fill(lr_t *r)
{
    if (r->pos) {
        memmove(r->buf, r->buf + r->pos, r->len - r->pos);
        r->len -= r->pos;
        r->pos = 0;
    }
    if (r->eof || r->len == LR_BUF)
        return 0;
    ssize_t n = r->f ? cz_read(r->f, r->buf + r->len, LR_BUF - r->len)
                     : cz_shell_read_stdin(r->t, r->buf + r->len, LR_BUF - r->len);
    if (n < 0) {
        r->err = (int)n;
        r->eof = true;
        return (int)n;
    }
    if (n == 0)
        r->eof = true;
    r->len += (size_t)n;
    r->bytes += (u64)n;
    return (int)n;
}

/* Next line without its '\n' (and '\r'); *nl = it ended with a newline.
 * Returns its length or -1 at the end.  Over-long lines come in pieces. */
static long lr_line(lr_t *r, char **line, bool *nl)
{
    for (;;) {
        char *s = r->buf + r->pos;
        size_t avail = r->len - r->pos;
        char *e = memchr(s, '\n', avail);
        if (e || (r->eof && avail) || (avail == LR_BUF)) {
            size_t n = e ? (size_t)(e - s) : avail;
            r->pos += n + (e ? 1 : 0);
            *nl = e != NULL;
            if (n && s[n - 1] == '\r')
                n--;
            *line = s;
            return (long)n;
        }
        if (r->eof)
            return -1;
        lr_fill(r);
    }
}

typedef int (*file_fn)(cz_tty_t *t, lr_t *r, const char *name, void *ctx);

/* Runs fn over every FILE operand (or stdin).  Returns the worst status. */
static int each_input(cz_tty_t *t, const char *cmd, int argc, char **argv, int first, file_fn fn, void *ctx)
{
    lr_t r;
    memset(&r, 0, sizeof(r));
    r.t = t;
    r.buf = cz_malloc(LR_BUF);
    if (!r.buf)
        return cz_shell_error(t, cmd, NULL, -CZ_ENOMEM);
    int rc = 0;
    if (first >= argc) {
        if (!cz_shell_stdin_redirected(t)) {
            cz_tty_printf(t, "%s: no FILE given (use a pipe: ... | %s, or %s < FILE)\n", cmd, cmd, cmd);
            cz_free(r.buf);
            return 2;
        }
        rc = fn(t, &r, NULL, ctx);
    }
    for (int i = first; i < argc && rc != 130; i++) {
        char path[SH_PATH_MAX];
        r.len = r.pos = 0;
        r.eof = false;
        r.err = 0;
        r.bytes = 0;
        r.f = NULL;
        if (!strcmp(argv[i], "-")) {
            int x = fn(t, &r, "-", ctx);
            rc = x > rc ? x : rc;
            continue;
        }
        if (!sh_vfs_check(t, cmd))
            return cz_free(r.buf), 1;
        int e = cz_shell_path(t, argv[i], path, sizeof(path)) < 0 ? -CZ_EINVAL : cz_open(path, CZ_O_RDONLY, &r.f);
        if (e < 0) {
            cz_shell_error(t, cmd, argv[i], e);
            rc = rc > 2 ? rc : 2;
            continue;
        }
        int x = fn(t, &r, argv[i], ctx);
        if (r.err && x < 2) {
            cz_shell_error(t, cmd, argv[i], r.err);
            x = 2;
        }
        cz_close(r.f);
        rc = x == 130 ? 130 : (x > rc ? x : rc);
    }
    cz_free(r.buf);
    return rc;
}

static bool out_line(cz_tty_t *t, const char *prefix, const char *s, size_t n)
{
    if (prefix && cz_tty_puts(t, prefix) < 0)
        return false;
    if (n && cz_tty_write(t, s, n) < 0)
        return false;
    return cz_tty_write(t, "\n", 1) >= 0;
}

/* ======================= grep ======================================================== */
/* Basic regular expressions: . [] [^] * ^ $ \ (escape); -F fixed strings. */
typedef struct {
    bool icase, invert, number, count, list, quiet, fixed, names;
#define GREP_MAX_PAT 16
    const char *pats[GREP_MAX_PAT];
    int npat;
    long matches;
    bool any;
} grep_t;

static int fold(int c, bool icase)
{
    return icase ? tolower(c) : c;
}

/* p points at one atom; returns its length in the pattern and whether c matches. */
static size_t atom(const char *p, int c, bool icase, bool *ok)
{
    if (*p == '\\' && p[1]) {
        *ok = fold(c, icase) == fold((unsigned char)p[1], icase);
        return 2;
    }
    if (*p == '.') {
        *ok = c != 0;
        return 1;
    }
    if (*p == '[') {
        const char *q = p + 1;
        bool neg = false, hit = false;
        if (*q == '^') {
            neg = true;
            q++;
        }
        bool first = true;
        while (*q && (*q != ']' || first)) {
            first = false;
            int lo = (unsigned char)*q, hi = lo;
            if (q[1] == '-' && q[2] && q[2] != ']') {
                hi = (unsigned char)q[2];
                q += 3;
            } else {
                q++;
            }
            int fc = fold(c, icase);
            if ((c >= lo && c <= hi) || (icase && ((fc >= fold(lo, true) && fc <= fold(hi, true)) ||
                                                   (toupper(c) >= lo && toupper(c) <= hi))))
                hit = true;
        }
        if (*q != ']') {                    /* unclosed: a literal '[' */
            *ok = c == '[';
            return 1;
        }
        *ok = c != 0 && hit != neg;
        return (size_t)(q + 1 - p);
    }
    *ok = c != 0 && fold(c, icase) == fold((unsigned char)*p, icase);
    return 1;
}

static bool match_here(const char *p, const char *s, const char *end, bool icase)
{
    for (;;) {
        if (!*p)
            return true;
        if (p[0] == '$' && !p[1])
            return s == end;
        bool ok;
        size_t al = atom(p, s < end ? (unsigned char)*s : 0, icase, &ok);
        if (p[al] == '*') {
            const char *t = s;
            for (;;) {                       /* longest first */
                bool m;
                atom(p, t < end ? (unsigned char)*t : 0, icase, &m);
                if (!m)
                    break;
                t++;
            }
            for (;; t--) {
                if (match_here(p + al + 1, t, end, icase))
                    return true;
                if (t == s)
                    return false;
            }
        }
        if (!ok)
            return false;
        p += al;
        s++;
    }
}

static bool match_one(const grep_t *g, const char *pat, const char *s, size_t n)
{
    if (g->fixed) {
        size_t pl = strlen(pat);
        if (!pl)
            return true;
        for (size_t i = 0; i + pl <= n; i++) {
            size_t k = 0;
            while (k < pl && fold((unsigned char)s[i + k], g->icase) == fold((unsigned char)pat[k], g->icase))
                k++;
            if (k == pl)
                return true;
        }
        return false;
    }
    if (pat[0] == '^')
        return match_here(pat + 1, s, s + n, g->icase);
    for (size_t i = 0; i <= n; i++)
        if (match_here(pat, s + i, s + n, g->icase))
            return true;
    return false;
}

static bool grep_match(const grep_t *g, const char *s, size_t n)
{
    for (int i = 0; i < g->npat; i++)
        if (match_one(g, g->pats[i], s, n))
            return true;
    return false;
}

static int grep_file(cz_tty_t *t, lr_t *r, const char *name, void *ctx)
{
    grep_t *g = ctx;
    char *line;
    bool nl;
    long n, lineno = 0, count = 0;
    char prefix[SH_PATH_MAX + 24];
    while ((n = lr_line(r, &line, &nl)) >= 0) {
        lineno++;
        if (grep_match(g, line, (size_t)n) == g->invert)
            continue;
        count++;
        g->any = true;
        if (g->quiet)
            return 0;
        if (g->list)
            break;
        if (g->count)
            continue;
        int o = 0;
        prefix[0] = 0;
        if (g->names)
            o += snprintf(prefix + o, sizeof(prefix) - (size_t)o, "%s:", name ? name : "(stdin)");
        if (g->number)
            snprintf(prefix + o, sizeof(prefix) - (size_t)o, "%ld:", lineno);
        if (!out_line(t, prefix, line, (size_t)n) || cz_shell_interrupted(t))
            return 130;
    }
    if (g->list && count)
        cz_tty_printf(t, "%s\n", name ? name : "(stdin)");
    else if (g->count) {
        if (g->names)
            cz_tty_printf(t, "%s:", name ? name : "(stdin)");
        cz_tty_printf(t, "%ld\n", count);
    }
    return 0;
}

static int cmd_grep(cz_tty_t *t, int argc, char **argv)
{
    grep_t g;
    memset(&g, 0, sizeof(g));
    /* every -e PAT (or -ePAT) adds a pattern; the rest goes to sh_getopt */
    int na = 0;
    for (int k = 0; k < argc; k++) {
        if (k > 0 && !strcmp(argv[k], "--")) {
            while (k < argc)
                argv[na++] = argv[k++];
            break;
        }
        if (k > 0 && argv[k][0] == '-' && argv[k][1] == 'e') {
            const char *p = argv[k][2] ? argv[k] + 2 : k + 1 < argc ? argv[++k] : NULL;
            if (!p || g.npat >= GREP_MAX_PAT) {
                cz_tty_puts(t, p ? "grep: too many patterns\n" : "grep: -e needs a pattern\n");
                return 2;
            }
            g.pats[g.npat++] = p;
            continue;
        }
        argv[na++] = argv[k];
    }
    argc = na;
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, "ivnclqFH", &o);
    if (i < 0)
        return 2;
    g.icase = o.on['i'];
    g.invert = o.on['v'];
    g.number = o.on['n'];
    g.count = o.on['c'];
    g.list = o.on['l'];
    g.quiet = o.on['q'];
    g.fixed = o.on['F'];
    if (!g.npat && i < argc)
        g.pats[g.npat++] = argv[i++];
    else if (!g.npat) {
        cz_tty_puts(t, "usage: grep [-ivnclqFH] [-e PATTERN]... PATTERN [FILE...]\n");
        return 2;
    }
    g.names = o.on['H'] || argc - i > 1;
    int rc = each_input(t, "grep", argc, argv, i, grep_file, &g);
    if (rc >= 2 || rc == 130)
        return rc;
    return g.any ? 0 : 1;
}
CZ_SHELL_CMD(grep, "grep [-ivnclqF] PATTERN [FILE...] - print matching lines (. [] * ^ $)", cmd_grep);

/* ======================= wc ========================================================== */
typedef struct {
    bool l, w, c;
    u64 tl, tw, tc;
    int files;
} wc_t;

static void wc_print(cz_tty_t *t, const wc_t *w, u64 l, u64 wd, u64 c, const char *name)
{
    char out[96];
    int o = 0;
    if (w->l)
        o += snprintf(out + o, sizeof(out) - (size_t)o, "%8llu", (unsigned long long)l);
    if (w->w)
        o += snprintf(out + o, sizeof(out) - (size_t)o, "%8llu", (unsigned long long)wd);
    if (w->c)
        o += snprintf(out + o, sizeof(out) - (size_t)o, "%8llu", (unsigned long long)c);
    cz_tty_printf(t, "%s%s%s\n", out, name ? " " : "", name ? name : "");
}

static int wc_file(cz_tty_t *t, lr_t *r, const char *name, void *ctx)
{
    wc_t *w = ctx;
    u64 lines = 0, words = 0;
    bool inword = false;
    for (;;) {
        if (r->pos == r->len) {
            r->pos = r->len = 0;
            if (r->eof || lr_fill(r) <= 0)
                break;
        }
        char ch = r->buf[r->pos++];
        if (ch == '\n')
            lines++;
        bool sp = ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
        if (!sp && !inword)
            words++;
        inword = !sp;
        if ((r->pos & 0xffff) == 0 && cz_shell_interrupted(t))
            return 130;
    }
    w->tl += lines;
    w->tw += words;
    w->tc += r->bytes;
    w->files++;
    wc_print(t, w, lines, words, r->bytes, name);
    return 0;
}

static int cmd_wc(cz_tty_t *t, int argc, char **argv)
{
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, "lwc", &o);
    if (i < 0)
        return 2;
    wc_t w;
    memset(&w, 0, sizeof(w));
    w.l = o.on['l'];
    w.w = o.on['w'];
    w.c = o.on['c'];
    if (!w.l && !w.w && !w.c)
        w.l = w.w = w.c = true;
    int rc = each_input(t, "wc", argc, argv, i, wc_file, &w);
    if (w.files > 1)
        wc_print(t, &w, w.tl, w.tw, w.tc, "total");
    return rc;
}
CZ_SHELL_CMD(wc, "wc [-lwc] [FILE...] - count lines, words and bytes", cmd_wc);

/* ======================= sort ======================================================== */
typedef struct {
    char **lines;
    size_t n, cap, bytes;
    bool numeric, reverse, unique, icase, full;
} sort_t;

static int sort_file(cz_tty_t *t, lr_t *r, const char *name, void *ctx)
{
    (void)name;
    sort_t *so = ctx;
    char *line;
    bool nl;
    long n;
    while ((n = lr_line(r, &line, &nl)) >= 0) {
        if (so->bytes + (size_t)n + 1 > SORT_MAX) {
            so->full = true;
            return 2;
        }
        if (so->n == so->cap) {
            size_t nc = so->cap ? so->cap * 2 : 256;
            char **nv = cz_realloc(so->lines, nc * sizeof(char *));
            if (!nv)
                return so->full = true, 2;
            so->lines = nv;
            so->cap = nc;
        }
        char *c = cz_malloc((size_t)n + 1);
        if (!c)
            return so->full = true, 2;
        memcpy(c, line, (size_t)n);
        c[n] = 0;
        so->lines[so->n++] = c;
        so->bytes += (size_t)n + 1;
        if ((so->n & 1023) == 0 && cz_shell_interrupted(t))
            return 130;
    }
    return 0;
}

static bool g_sort_num, g_sort_icase;

static int sort_cmp(const void *a, const void *b)
{
    const char *x = *(char *const *)a, *y = *(char *const *)b;
    if (g_sort_num) {
        double dx = strtod(x, NULL), dy = strtod(y, NULL);
        if (dx != dy)
            return dx < dy ? -1 : 1;
    }
    return g_sort_icase ? strcasecmp(x, y) : strcmp(x, y);
}

static int cmd_sort(cz_tty_t *t, int argc, char **argv)
{
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, "nruf", &o);
    if (i < 0)
        return 2;
    sort_t so;
    memset(&so, 0, sizeof(so));
    int rc = each_input(t, "sort", argc, argv, i, sort_file, &so);
    if (so.full)
        cz_tty_printf(t, "sort: input too large (more than %u MiB) or out of memory\n", SORT_MAX >> 20);
    if (rc == 0 && !so.full) {
        g_sort_num = o.on['n'];
        g_sort_icase = o.on['f'];
        qsort(so.lines, so.n, sizeof(char *), sort_cmp);   /* one thread at a time: the flags are safe */
        for (size_t k = 0; k < so.n; k++) {
            size_t idx = o.on['r'] ? so.n - 1 - k : k;
            if (o.on['u'] && k && !sort_cmp(&so.lines[idx], &so.lines[o.on['r'] ? idx + 1 : idx - 1]))
                continue;
            if (!out_line(t, NULL, so.lines[idx], strlen(so.lines[idx])) || cz_shell_interrupted(t)) {
                rc = 130;
                break;
            }
        }
    }
    for (size_t k = 0; k < so.n; k++)
        cz_free(so.lines[k]);
    cz_free(so.lines);
    return so.full ? 2 : rc;
}
CZ_SHELL_CMD(sort, "sort [-nruf] [FILE...] - sort lines (numeric, reverse, unique, ignore case)", cmd_sort);
