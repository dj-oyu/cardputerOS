/* See plain.h.  One pass with a short stack of open brackets: pages are written by strangers, so no text may make this slow
 * or deep. */
#ifdef CZ_WEB
#include <string.h>
#include "plain.h"

#define OPEN 8                           /* brackets in brackets; more are plain text */
#define LOST 4000000

/* line: where the line ends; none: no ')' before this place; lost: characters looked at in vain. */
typedef struct { size_t line, none, lost; } find_t;

/* s[i] is the '(' behind "]": the place after its ')', or 0. */
static size_t address_end(const char *s, size_t n, size_t i, find_t *f)
{
    if (i < f->none || f->lost > LOST)
        return 0;
    if (i >= f->line) {
        const char *e = memchr(s + i, '\n', n - i);
        f->line = e ? (size_t)(e - s) : n;
    }
    size_t end = f->line;
    if (end - i > 5 && !memcmp(s + i + 1, "data:", 5)) {      /* may be long, and has no brackets */
        const char *close = memchr(s + i, ')', end - i);
        f->none = close ? f->none : end;
        return close ? (size_t)(close - s) + 1 : 0;
    }
    end = CZ_MIN(end, i + 4096);
    int depth = 0;
    char quote = 0;
    for (size_t k = i; k < end; k++) {
        if (s[k] == '\\' && k + 1 < end)
            k++;
        else if (quote)
            quote = s[k] == quote ? 0 : quote;
        else if (s[k] == '"' && s[k - 1] == ' ')
            quote = '"';
        else if (s[k] == '(')
            depth++;
        else if (s[k] == ')' && !--depth)
            return k + 1;
    }
    f->lost += end - i;
    return 0;
}

static bool blank(const char *s, size_t n)
{
    while (n && (*s == ' ' || *s == '\t'))
        s++, n--;
    return !n;
}

/* Only marks of a list or a quotation: what was behind them is gone. */
static bool only_marks(const char *s, size_t n)
{
    int marks = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '-' || s[i] == '*' || s[i] == '>' || s[i] == '+')
            marks++;
        else if (s[i] != ' ' && s[i] != '\t')
            return false;
    }
    return marks == 1;
}

static bool fence(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '>' || s[i] == '\t'))
        i++;
    return n - i >= 3 && !memcmp(s + i, "```", 3);
}

static size_t line_end(const char *s, size_t n, size_t i)
{
    const char *e = i < n ? memchr(s + i, '\n', n - i) : NULL;
    return e ? (size_t)(e - s) + 1 : n;
}

size_t web_plain(char *s, size_t n, bool links)
{
    struct { size_t out; bool picture; } open[OPEN];
    int nopen = 0;
    size_t o = 0;
    find_t f = { 0 };
    bool code = false;
    for (size_t i = 0; i < n;) {
        if (!i || s[i - 1] == '\n') {
            size_t e = line_end(s, n, i);
            bool mark = fence(s + i, e - i);
            if (mark || code) {
                code = code != mark;
                memmove(s + o, s + i, e - i);
                o += e - i;
                i = e;
                nopen = 0;
                continue;
            }
            if (s[i] == '\n')
                nopen = 0;
        }
        char c = s[i];
        if (c == '\\' && i + 1 < n && s[i + 1] != '\n') {
            s[o++] = c;
            s[o++] = s[i + 1];
            i += 2;
        } else if (c == '[' || (c == '!' && i + 1 < n && s[i + 1] == '[')) {
            if (nopen < OPEN) {
                open[nopen].out = o;
                open[nopen++].picture = c == '!';
            }
            s[o++] = c;
            i++;
            if (c == '!')
                s[o++] = s[i++];
        } else if (c == ']' && nopen) {
            size_t at = open[--nopen].out, end = i + 1 < n && s[i + 1] == '(' ? address_end(s, n, i + 1, &f) : 0;
            if (!end) {
                s[o++] = c;
                i++;
            } else if (open[nopen].picture || blank(s + at + 1, o - at - 1)) {
                o = at;
                i = end;
            } else if (links) {
                memmove(s + o, s + i, end - i);
                o += end - i;
                i = end;
            } else {
                memmove(s + at, s + at + 1, o - at - 1);
                o--;
                i = end;
            }
        } else {
            s[o++] = c;
            i++;
        }
    }
    /* Lines that have nothing left. */
    n = o;
    o = 0;
    code = false;
    int empty = 1;
    for (size_t i = 0; i < n;) {
        size_t e = line_end(s, n, i), l = e - i - (s[e - 1] == '\n');
        bool mark = fence(s + i, l);
        bool gone = !code && !mark && (blank(s + i, l) || only_marks(s + i, l));
        code = code != mark;
        if (!gone || !empty) {
            if (gone) {
                s[o++] = '\n';
            } else {
                memmove(s + o, s + i, e - i);
                o += e - i;
            }
        }
        empty = gone;
        i = e;
    }
    while (o && s[o - 1] == '\n' && (o == 1 || s[o - 2] == '\n'))
        o--;
    return o;
}

size_t web_plain_cut(const char *s, size_t n, size_t max)
{
    if (n <= max)
        return n;
    size_t cut = max;
    while (cut && ((u8)s[cut] & 0xc0) == 0x80)
        cut--;
    for (size_t i = cut; i && cut - i < 1000; i--)
        if (s[i - 1] == '\n')
            return i;
    return cut;
}

static bool private4(const u8 *a)
{
    return a[0] == 0 || a[0] == 10 || a[0] == 127 || a[0] >= 224 || (a[0] == 100 && (a[1] & 0xc0) == 64) || (a[0] == 169 && a[1] == 254) ||
           (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168) || (a[0] == 192 && a[1] == 0 && a[2] == 0) ||
           (a[0] == 198 && (a[1] & 0xfe) == 18);
}

bool web_is_private(const cz_ipaddr_t *ip)
{
    static const u8 zero[12];
    static const u8 mapped[12] = { [10] = 0xff, [11] = 0xff }, nat64[12] = { 0, 0x64, 0xff, 0x9b };
    const u8 *a = ip->v6;
    if (ip->family == 4)
        return private4((const u8 *)&ip->v4);
    if (ip->family != 6)
        return true;
    if (!memcmp(a, zero, 12))            /* ::, ::1 and the old form with an IPv4 address */
        return true;
    if (!memcmp(a, mapped, 12) || !memcmp(a, nat64, 12))
        return private4(a + 12);
    if (a[0] == 0x20 && a[1] == 2)       /* 6to4 */
        return private4(a + 2);
    return (a[0] & 0xfe) == 0xfc || (a[0] == 0xfe && (a[1] & 0x80)) || a[0] == 0xff;
}
#endif
