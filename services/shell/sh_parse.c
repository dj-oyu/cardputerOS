/* Portable shell tokenizer + path/time helpers.
 *
 * Grammar (a small, predictable subset of POSIX sh):
 *   line     := list { (';' | '&') list }          ('&': run the list as a job)
 *   list     := pipeline { ('&&' | '||') pipeline }
 *   pipeline := command { '|' command }
 *   command  := { NAME=value } [ word { word } ] { ('>' | '>>' | '<') word }
 *   word     := characters, 'single quoted', "double quoted", \escape,
 *               $'ANSI-C \n \t \xHH \e quoted',
 *               $NAME ${NAME} $? $$ $! $0-$9, leading ~ (= $HOME)
 *   '#' at the start of a word starts a comment.
 * Expansions never split into several words (no IFS field splitting).
 * Unquoted * ? [ are wildcards (SH_PARSE_GLOB); the caller expands them. */
#include "sh_core.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char *out, *end;
    bool  overflow;
} sbuf_t;

static inline void emit(sbuf_t *b, char c)
{
    if (b->out < b->end)
        *b->out++ = c;
    else
        b->overflow = true;
}

static void emit_str(sbuf_t *b, const char *s)
{
    while (s && *s)
        emit(b, *s++);
}

bool sh_valid_name(const char *s, size_t n)
{
    if (n == 0 || isdigit((unsigned char)s[0]))
        return false;
    for (size_t i = 0; i < n; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_'))
            return false;
    return true;
}

static bool is_break(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ';' || c == '&' || c == '|' ||
           c == '<' || c == '>';
}

/* p points at '$'. Returns pointer after the expansion, or NULL on error. */
static const char *expand_var(const char *p, sbuf_t *b, sh_lookup_fn lookup, void *ctx, const char **err)
{
    char name[64];
    size_t n = 0;
    const char *q = p + 1;
    if (*q == '{') {
        q++;
        while (*q && *q != '}' && n < sizeof(name) - 1)
            name[n++] = *q++;
        if (*q != '}' || n == 0) {
            *err = "bad substitution";
            return NULL;
        }
        q++;
    } else if (*q == '?' || *q == '$' || *q == '!' || isdigit((unsigned char)*q)) {
        name[n++] = *q++;
    } else if (isalpha((unsigned char)*q) || *q == '_') {
        while ((isalnum((unsigned char)*q) || *q == '_') && n < sizeof(name) - 1)
            name[n++] = *q++;
    } else {
        emit(b, '$');                       /* lone '$' is literal */
        return p + 1;
    }
    name[n] = 0;
    char tmp[32];
    const char *v = lookup ? lookup(ctx, name, tmp, sizeof(tmp)) : NULL;
    emit_str(b, v);
    return q;
}

static int hexdig(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* $'...' (ANSI-C quoting): p points after "$'". Returns pointer after the
 * closing quote or NULL if unterminated. */
static const char *ansi_quote(const char *p, sbuf_t *b)
{
    while (*p && *p != '\'') {
        if (*p != '\\' || !p[1]) {
            emit(b, *p++);
            continue;
        }
        p++;
        char c = *p++;
        switch (c) {
        case 'n': emit(b, '\n'); break;
        case 't': emit(b, '\t'); break;
        case 'r': emit(b, '\r'); break;
        case 'a': emit(b, '\a'); break;
        case 'b': emit(b, '\b'); break;
        case 'e': case 'E': emit(b, 0x1b); break;
        case 'f': emit(b, '\f'); break;
        case 'v': emit(b, '\v'); break;
        case 'x': {
            int v = 0, n = 0;
            while (n < 2 && hexdig(*p) >= 0)
                v = v * 16 + hexdig(*p++), n++;
            if (n)
                emit(b, (char)v);
            else {
                emit(b, '\\');
                emit(b, 'x');
            }
            break;
        }
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            int v = c - '0', n = 1;
            while (n < 3 && *p >= '0' && *p <= '7')
                v = v * 8 + (*p++ - '0'), n++;
            emit(b, (char)v);
            break;
        }
        case '\\': case '\'': case '"': case '?': emit(b, c); break;
        default: emit(b, '\\'); emit(b, c); break;
        }
    }
    return *p == '\'' ? p + 1 : NULL;
}

/* Parse one word starting at *pp. Returns 0 ok, -1 error. *is_assign set if
 * the word has the form NAME=... with an unquoted, literal NAME. */
static int parse_word(const char **pp, sbuf_t *b, sh_lookup_fn lookup, void *ctx, bool *is_assign,
                      bool *quoted, const char **err, int flags)
{
    const char *p = *pp;
    *quoted = false;
    char *start = b->out;
    bool name_ok = true;      /* everything so far is a literal identifier */
    bool have_eq = false;
    if (*p == '~' && (p[1] == 0 || p[1] == '/' || is_break(p[1]))) {
        char tmp[32];
        const char *home = lookup ? lookup(ctx, "HOME", tmp, sizeof(tmp)) : NULL;
        emit_str(b, home ? home : "/");
        p++;
        name_ok = false;
    }
    while (*p && !is_break(*p)) {
        char c = *p;
        if (c == '\\') {
            p++;
            if (!*p)
                break;
            if (*p == '\n') {                /* line continuation */
                p++;
                continue;
            }
            emit(b, *p++);
            if (!have_eq)
                name_ok = false;
            continue;
        }
        if (c == '\'') {
            p++;
            *quoted = true;
            while (*p && *p != '\'')
                emit(b, *p++);
            if (*p != '\'') {
                *err = "unterminated '";
                return -1;
            }
            p++;
            if (!have_eq)
                name_ok = false;
            continue;
        }
        if (c == '"') {
            p++;
            *quoted = true;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1] && strchr("\"\\$`", p[1])) {
                    emit(b, p[1]);
                    p += 2;
                } else if (*p == '$') {
                    p = expand_var(p, b, lookup, ctx, err);
                    if (!p)
                        return -1;
                } else {
                    emit(b, *p++);
                }
            }
            if (*p != '"') {
                *err = "unterminated \"";
                return -1;
            }
            p++;
            if (!have_eq)
                name_ok = false;
            continue;
        }
        if (c == '$' && p[1] == '\'') {
            p = ansi_quote(p + 2, b);
            if (!p) {
                *err = "unterminated $'";
                return -1;
            }
            *quoted = true;
            if (!have_eq)
                name_ok = false;
            continue;
        }
        if (c == '$') {
            p = expand_var(p, b, lookup, ctx, err);
            if (!p)
                return -1;
            if (!have_eq)
                name_ok = false;
            continue;
        }
        if (!have_eq && c == '=') {
            if (name_ok && sh_valid_name(start, (size_t)(b->out - start)))
                have_eq = true;
            else
                name_ok = false;
        }
        if ((flags & SH_PARSE_GLOB) && (c == '*' || c == '?' || c == '[')) {
            emit(b, SH_GLOB_MARK);
            if (!have_eq)
                name_ok = false;
        }
        emit(b, c);
        p++;
    }
    emit(b, 0);
    *is_assign = have_eq;
    *pp = p;
    return 0;
}

int sh_parse_next(const char **line, sh_cmd_t *cmd, char *store, size_t storelen,
                  sh_lookup_fn lookup, void *ctx, const char **err)
{
    return sh_parse_next_ex(line, cmd, store, storelen, lookup, ctx, err, 0);
}

int sh_parse_next_ex(const char **line, sh_cmd_t *cmd, char *store, size_t storelen,
                     sh_lookup_fn lookup, void *ctx, const char **err, int flags)
{
    const char *p = *line;
    sbuf_t b = { store, store + storelen, false };
    memset(cmd, 0, sizeof(*cmd));
    *err = NULL;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    if (!*p) {
        *line = p;
        return 0;
    }
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
            p++;
        char c = *p;
        if (c == 0) {
            cmd->sep = SH_SEP_END;
            break;
        }
        if (c == '#') {                       /* comment to end of line */
            p += strlen(p);
            cmd->sep = SH_SEP_END;
            break;
        }
        if (c == ';') {
            p++;
            cmd->sep = SH_SEP_SEQ;
            break;
        }
        if (c == '&') {
            if (p[1] == '&') {
                p += 2;
                cmd->sep = SH_SEP_AND;
                break;
            }
            if (p[1] == '>') {
                *err = "&> is not supported (use >: there is one output only)";
                return -1;
            }
            p++;
            cmd->sep = SH_SEP_BG;
            break;
        }
        if (c == '|') {
            if (p[1] == '|') {
                p += 2;
                cmd->sep = SH_SEP_OR;
                break;
            }
            p++;
            cmd->sep = SH_SEP_PIPE;
            break;
        }
        if (c == '>' || c == '<') {
            bool in = c == '<';
            if (!in)
                cmd->redir = p[1] == '>' ? SH_REDIR_APPEND : SH_REDIR_TRUNC;
            p += !in && p[1] == '>' ? 2 : 1;
            while (*p == ' ' || *p == '\t')
                p++;
            if (!*p || is_break(*p)) {
                *err = in ? "missing file name after <" : "missing file name after >";
                return -1;
            }
            char *w = b.out;
            bool as, q;
            if (parse_word(&p, &b, lookup, ctx, &as, &q, err, flags) < 0)
                return -1;
            if (in)
                cmd->in_path = w;
            else
                cmd->redir_path = w;
            continue;
        }
        if (cmd->argc >= SH_MAX_ARGS) {
            *err = "too many arguments";
            return -1;
        }
        char *w = b.out;
        bool as = false, q = false;
        if (parse_word(&p, &b, lookup, ctx, &as, &q, err, flags) < 0)
            return -1;
        if (!q && w < b.end && !*w) {       /* unquoted word that expanded to nothing */
            b.out = w;
            continue;
        }
        if (as && cmd->nassign == cmd->argc)
            cmd->nassign++;
        cmd->argv[cmd->argc++] = w;
    }
    if (b.overflow) {
        *err = "line too long";
        return -1;
    }
    cmd->argv[cmd->argc] = NULL;
    if (cmd->argc == 0 && (cmd->redir || cmd->in_path)) {
        *err = cmd->redir ? "missing command before >" : "missing command before <";
        return -1;
    }
    if (cmd->argc == 0 && cmd->sep == SH_SEP_PIPE) {
        *err = "syntax error near |";
        return -1;
    }
    if (cmd->argc == 0 && cmd->sep != SH_SEP_END && cmd->sep != SH_SEP_SEQ) {
        *err = cmd->sep == SH_SEP_BG ? "syntax error near &" : "syntax error near && / ||";
        return -1;
    }
    if (cmd->sep == SH_SEP_PIPE) {                  /* "a |" at the end of the line */
        const char *q = p;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')
            q++;
        if (!*q || *q == ';' || *q == '|' || *q == '&' || *q == '#') {
            *err = "syntax error near |";
            return -1;
        }
    }
    *line = p;
    return 1;
}

int sh_sep_len(int sep)
{
    return sep == SH_SEP_END ? 0 : sep == SH_SEP_AND || sep == SH_SEP_OR ? 2 : 1;
}

int sh_parse_list(const char **line, size_t *len, bool *bg, char *store, size_t storelen, const char **err)
{
    const char *p = *line;
    sh_cmd_t c;
    int r, n = 0;
    do {
        r = sh_parse_next(&p, &c, store, storelen, NULL, NULL, err);
        n += r == 1;
    } while (r == 1 && (c.sep == SH_SEP_PIPE || c.sep == SH_SEP_AND || c.sep == SH_SEP_OR));
    if (r < 0 || !n)
        return r;
    *bg = r == 1 && c.sep == SH_SEP_BG;
    *len = (size_t)(p - *line) - (r == 1 ? (size_t)sh_sep_len(c.sep) : 0);
    *line = p;
    return 1;
}

/* ======================= wildcards ========================================= */
bool sh_has_glob(const char *w)
{
    for (; *w; w++)
        if (*w == SH_GLOB_MARK && (w[1] == '*' || w[1] == '?' || w[1] == '['))
            return true;
    return false;
}

void sh_glob_strip(char *w)
{
    char *o = w;
    for (; *w; w++)
        if (*w != SH_GLOB_MARK)
            *o++ = *w;
    *o = 0;
}

/* One UTF-8 character: its length. */
static size_t u8len(const char *s)
{
    unsigned char c = (unsigned char)*s;
    size_t n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    for (size_t i = 1; i < n; i++)
        if (!s[i])
            return i;
    return n;
}

/* p points after a marked '['.  Sets *ok if c is in the class; returns the
 * pointer after ']' or NULL if the class is not closed. */
static const char *match_class(const char *p, const char *c, size_t clen, bool *ok)
{
    bool neg = false, hit = false;
    if (*p == '!' || *p == '^') {
        neg = true;
        p++;
    }
    bool first = true;
    while (*p && (*p != ']' || first)) {
        if (*p == SH_GLOB_MARK) {
            p++;
            continue;
        }
        first = false;
        size_t l = u8len(p);
        if (p[l] == '-' && p[l + 1] && p[l + 1] != ']') {
            /* range: compare single bytes (ASCII ranges) */
            unsigned lo = (unsigned char)*p, hi = (unsigned char)p[l + 1];
            if (clen == 1 && (unsigned char)*c >= lo && (unsigned char)*c <= hi)
                hit = true;
            p += l + 2;
            continue;
        }
        if (l == clen && !memcmp(p, c, l))
            hit = true;
        p += l;
    }
    if (*p != ']')
        return NULL;
    *ok = hit != neg;
    return p + 1;
}

static bool gmatch(const char *p, const char *s)
{
    while (*p) {
        if (*p == SH_GLOB_MARK && p[1] == '*') {
            while (*p == SH_GLOB_MARK && p[1] == '*')
                p += 2;
            if (!*p)
                return true;
            for (;;) {
                if (gmatch(p, s))
                    return true;
                if (!*s)
                    return false;
                s += u8len(s);
            }
        }
        if (!*s)
            return false;
        if (*p == SH_GLOB_MARK && p[1] == '?') {
            p += 2;
            s += u8len(s);
            continue;
        }
        if (*p == SH_GLOB_MARK && p[1] == '[') {
            bool ok = false;
            size_t cl = u8len(s);
            const char *q = match_class(p + 2, s, cl, &ok);
            if (q) {
                if (!ok)
                    return false;
                p = q;
                s += cl;
                continue;
            }
            p++;                            /* unclosed '[': a literal '[' */
        }
        if (*p == SH_GLOB_MARK) {
            p++;
            continue;
        }
        if (*p != *s)
            return false;
        p++;
        s++;
    }
    return !*s;
}

bool sh_glob_match(const char *pat, const char *name)
{
    if (name[0] == '.') {                   /* hidden: only a literal leading '.' */
        const char *p = pat;
        while (*p == SH_GLOB_MARK && p[1] && p[1] != '*' && p[1] != '?' && p[1] != '[')
            p++;
        if (*p != '.')
            return false;
    }
    return gmatch(pat, name);
}

/* ======================= paths ============================================= */
int sh_path_join(char *out, size_t outlen, const char *cwd, const char *path)
{
    char tmp[512];
    size_t n = 0;
    if (!path)
        path = "";
    if (path[0] != '/') {
        size_t cl = strlen(cwd ? cwd : "/");
        if (cl + 1 >= sizeof(tmp))
            return -1;
        memcpy(tmp, cwd ? cwd : "/", cl);
        n = cl;
        tmp[n++] = '/';
    }
    size_t pl = strlen(path);
    if (n + pl + 1 > sizeof(tmp))
        return -1;
    memcpy(tmp + n, path, pl + 1);

    /* normalise into out */
    if (outlen < 2)
        return -1;
    size_t o = 0;
    out[o++] = '/';
    const char *s = tmp;
    while (*s) {
        while (*s == '/')
            s++;
        if (!*s)
            break;
        const char *e = s;
        while (*e && *e != '/')
            e++;
        size_t len = (size_t)(e - s);
        if (len == 1 && s[0] == '.') {
            /* skip */
        } else if (len == 2 && s[0] == '.' && s[1] == '.') {
            while (o > 1 && out[o - 1] != '/')
                o--;
            if (o > 1)
                o--;                      /* remove the '/' too */
        } else {
            if (o > 1) {
                if (o + 1 >= outlen)
                    return -1;
                out[o++] = '/';
            }
            if (o + len >= outlen)
                return -1;
            memcpy(out + o, s, len);
            o += len;
        }
        s = e;
    }
    out[o] = 0;
    return 0;
}

const char *sh_basename(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* ======================= time ============================================== */
/* Howard Hinnant's civil-from-days / days-from-civil algorithms. */
static long long days_from_civil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

void sh_time_format(long long t, char out[20])
{
    long long days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400);
    long long secs = t - days * 86400;
    long long z = days + 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = (long long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    snprintf(out, 20, "%04lld-%02u-%02u %02u:%02u:%02u", y % 10000, m, d,
             (unsigned)(secs / 3600), (unsigned)(secs / 60 % 60), (unsigned)(secs % 60));
}

static const char *num(const char *s, int digits_max, long *v)
{
    long x = 0;
    int n = 0;
    while (isdigit((unsigned char)*s) && n < digits_max) {
        x = x * 10 + (*s++ - '0');
        n++;
    }
    if (n == 0)
        return NULL;
    *v = x;
    return s;
}

int sh_time_parse(const char *s, long long *t)
{
    long y, mo, d, h, mi, se = 0;
    while (*s == ' ')
        s++;
    if (!(s = num(s, 4, &y)) || *s++ != '-' || !(s = num(s, 2, &mo)) || *s++ != '-' ||
        !(s = num(s, 2, &d)))
        return -1;
    if (*s != ' ' && *s != 'T')
        return -1;
    s++;
    if (!(s = num(s, 2, &h)) || *s++ != ':' || !(s = num(s, 2, &mi)))
        return -1;
    if (*s == ':' && !(s = num(s + 1, 2, &se)))
        return -1;
    while (*s == ' ')
        s++;
    if (*s == 'Z')
        s++;
    if (*s)
        return -1;
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 60)
        return -1;
    *t = days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 + h * 3600 + mi * 60 + se;
    return 0;
}

long sh_parse_seconds(const char *s)
{
    long ms = 0;
    int n = 0;
    while (isdigit((unsigned char)*s) && ms < 100000000) {
        ms = ms * 10 + (*s++ - '0');
        n++;
    }
    ms *= 1000;
    if (*s == '.') {
        s++;
        long scale = 100;
        while (isdigit((unsigned char)*s)) {
            ms += (*s++ - '0') * scale;
            scale /= 10;
            n++;
        }
    }
    if (*s == 's')
        s++;
    return (n == 0 || *s) ? -1 : ms;
}
