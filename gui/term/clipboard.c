/* The system clipboard (cz/clipboard.h).  Portable: host tests in tests/host/term. */
#include <cz/clipboard.h>
#include <cz/utf8.h>
#include <stdlib.h>
#include <string.h>

static char  *text;             /* NUL terminated, NULL = empty */
static size_t len;
static u32    seq;

int cz_clipboard_set(const char *s, size_t n)
{
    char *nt = NULL;
    size_t o = 0;
    if (n > CZ_CLIPBOARD_MAX)
        return -CZ_ENOSPC;
    if (n) {
        size_t bad = 0;
        for (size_t i = 0; i < n;) {        /* U+FFFD is longer than the byte it replaces */
            uint32_t cp;
            int k = cz_utf8_decode(s + i, n - i, &cp);
            bad += cp == CZ_UTF8_REPLACEMENT;
            i += k > 0 ? (size_t)k : 1;
        }
        if (!(nt = malloc(n + 3 * bad + 1)))
            return -CZ_ENOMEM;
        for (size_t i = 0; i < n;) {
            uint32_t cp;
            int k = cz_utf8_decode(s + i, n - i, &cp);
            i += k > 0 ? (size_t)k : 1;
            if (cp)
                o += (size_t)cz_utf8_encode(cp, nt + o);
        }
        nt[o] = 0;
        if (o > CZ_CLIPBOARD_MAX) {
            free(nt);
            return -CZ_ENOSPC;
        }
    }
    free(text);
    text = nt;
    len = o;
    seq++;
    return 0;
}

size_t cz_clipboard_get(char *buf, size_t n)
{
    if (!buf || !n)
        return 0;
    size_t k = len ? cz_utf8_truncate(text, len, n - 1) : 0;
    if (k)
        memcpy(buf, text, k);
    buf[k] = 0;
    return k;
}

char *cz_clipboard_dup(size_t *n)
{
    char *p = len ? malloc(len + 1) : NULL;
    if (p)
        memcpy(p, text, len + 1);
    if (n)
        *n = p ? len : 0;
    return p;
}

size_t cz_clipboard_len(void) { return len; }
u32    cz_clipboard_seq(void) { return seq; }
