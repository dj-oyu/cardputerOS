/* Wide characters: wchar_t = Unicode code point, multibyte = UTF-8. */
#include <wchar.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <cz/utf8.h>

size_t wcslen(const wchar_t *s) { const wchar_t *p = s; while (*p) p++; return (size_t)(p - s); }

int wcscmp(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a < *b ? -1 : *a > *b;
}

int wcsncmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (; n; n--, a++, b++)
        if (*a != *b || !*a)
            return *a < *b ? -1 : *a > *b;
    return 0;
}

wchar_t *wcscpy(wchar_t *d, const wchar_t *s) { wchar_t *r = d; while ((*d++ = *s++) != 0) {} return r; }

wchar_t *wcsncpy(wchar_t *d, const wchar_t *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

wchar_t *wcscat(wchar_t *d, const wchar_t *s) { wcscpy(d + wcslen(d), s); return d; }

wchar_t *wcschr(const wchar_t *s, wchar_t c)
{
    for (;; s++) {
        if (*s == c) return (wchar_t *)s;
        if (!*s) return NULL;
    }
}

wchar_t *wcsrchr(const wchar_t *s, wchar_t c)
{
    const wchar_t *r = NULL;
    for (;; s++) {
        if (*s == c) r = s;
        if (!*s) return (wchar_t *)r;
    }
}

wchar_t *wmemcpy(wchar_t *d, const wchar_t *s, size_t n) { return memcpy(d, s, n * sizeof(wchar_t)); }
wchar_t *wmemmove(wchar_t *d, const wchar_t *s, size_t n) { return memmove(d, s, n * sizeof(wchar_t)); }
wchar_t *wmemset(wchar_t *d, wchar_t c, size_t n) { for (size_t i = 0; i < n; i++) d[i] = c; return d; }
int wmemcmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}
wchar_t *wmemchr(const wchar_t *s, wchar_t c, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (s[i] == c)
            return (wchar_t *)(s + i);
    return NULL;
}

/* ---- UTF-8 conversion with restartable state ------------------------------------
 * mbstate_t keeps the bytes of an incomplete sequence (count + up to 3 bytes). */
static mbstate_t internal_state;

int mbsinit(const mbstate_t *ps) { return !ps || ps->count == 0; }

size_t mbrtowc(wchar_t *pwc, const char *s, size_t n, mbstate_t *ps)
{
    if (!ps)
        ps = &internal_state;
    if (!s) {
        if (ps->count) {
            ps->count = 0;
            errno = EILSEQ;
            return (size_t)-1;
        }
        return 0;
    }
    if (!n)
        return (size_t)-2;
    char buf[CZ_UTF8_MAX];
    unsigned have = ps->count;
    for (unsigned i = 0; i < have; i++)
        buf[i] = (char)(ps->partial >> (8 * i));
    size_t take = n < CZ_UTF8_MAX - have ? n : CZ_UTF8_MAX - have;
    memcpy(buf + have, s, take);
    uint32_t cp;
    int r = cz_utf8_decode(buf, have + take, &cp);
    if (r == 0) {
        /* incomplete: remember everything */
        ps->partial = 0;
        for (unsigned i = 0; i < have + take; i++)
            ps->partial |= (uint32_t)(unsigned char)buf[i] << (8 * i);
        ps->count = have + (unsigned)take;
        return (size_t)-2;
    }
    if (r == 1 && cp == CZ_UTF8_REPLACEMENT && (unsigned char)buf[0] >= 0x80) {
        ps->count = 0;
        errno = EILSEQ;
        return (size_t)-1;
    }
    ps->count = 0;
    if (pwc)
        *pwc = (wchar_t)cp;
    return cp ? (size_t)r - have : 0;
}

size_t mbrlen(const char *s, size_t n, mbstate_t *ps)
{
    static mbstate_t st;
    return mbrtowc(NULL, s, n, ps ? ps : &st);
}

size_t wcrtomb(char *s, wchar_t wc, mbstate_t *ps)
{
    (void)ps;
    char tmp[CZ_UTF8_MAX];
    if (!s)
        return 1;
    uint32_t cp = (uint32_t)wc;
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    int n = cz_utf8_encode(cp, tmp);
    memcpy(s, tmp, (size_t)n);
    return (size_t)n;
}

size_t mbsrtowcs(wchar_t *dst, const char **src, size_t len, mbstate_t *ps)
{
    const char *s = *src;
    size_t n = 0;
    while (!dst || n < len) {
        wchar_t wc;
        size_t r = mbrtowc(&wc, s, CZ_UTF8_MAX, ps);
        if (r == (size_t)-1) {
            if (dst) *src = s;
            return (size_t)-1;
        }
        if (r == (size_t)-2) {      /* truncated by the end of the string */
            errno = EILSEQ;
            if (dst) *src = s;
            return (size_t)-1;
        }
        if (r == 0) {
            if (dst) {
                dst[n] = 0;
                *src = NULL;
            }
            return n;
        }
        if (dst) dst[n] = wc;
        s += r;
        n++;
    }
    *src = s;
    return n;
}

size_t wcsrtombs(char *dst, const wchar_t **src, size_t len, mbstate_t *ps)
{
    const wchar_t *ws = *src;
    size_t n = 0;
    char tmp[CZ_UTF8_MAX];
    for (;; ws++) {
        if (!*ws) {
            if (dst) {
                if (n < len) dst[n] = 0;
                if (n < len) *src = NULL;
                else *src = ws;
            }
            return n;
        }
        size_t r = wcrtomb(tmp, *ws, ps);
        if (r == (size_t)-1) {
            if (dst) *src = ws;
            return (size_t)-1;
        }
        if (dst) {
            if (n + r > len) {
                *src = ws;
                return n;
            }
            memcpy(dst + n, tmp, r);
        }
        n += r;
    }
}

wint_t btowc(int c) { return c >= 0 && c < 0x80 ? (wint_t)c : WEOF; }
int wctob(wint_t c) { return c < 0x80 ? (int)c : -1; }

int wcwidth(wchar_t c) { return cz_utf8_width((uint32_t)c); }

int wcswidth(const wchar_t *s, size_t n)
{
    int w = 0;
    for (; n && *s; n--, s++) {
        int c = cz_utf8_width((uint32_t)*s);
        if (c < 0)
            return -1;
        w += c;
    }
    return w;
}

/* ---- <stdlib.h> multibyte functions ----------------------------------------- */
int mblen(const char *s, size_t n)
{
    return mbtowc(NULL, s, n);
}

int mbtowc(wchar_t *pwc, const char *s, size_t n)
{
    if (!s)
        return 0;            /* stateless encoding */
    if (!n)
        return -1;
    uint32_t cp;
    int r = cz_utf8_decode(s, n, &cp);
    if (r <= 0 || (r == 1 && cp == CZ_UTF8_REPLACEMENT && (unsigned char)*s >= 0x80)) {
        errno = EILSEQ;
        return -1;
    }
    if (pwc)
        *pwc = (wchar_t)cp;
    return cp ? r : 0;
}

int wctomb(char *s, wchar_t wc)
{
    if (!s)
        return 0;
    size_t r = wcrtomb(s, wc, NULL);
    return r == (size_t)-1 ? -1 : (int)r;
}

size_t mbstowcs(wchar_t *dst, const char *src, size_t n)
{
    mbstate_t st = { 0, 0 };
    return mbsrtowcs(dst, &src, n, &st);
}

size_t wcstombs(char *dst, const wchar_t *src, size_t n)
{
    return wcsrtombs(dst, &src, n, NULL);
}
