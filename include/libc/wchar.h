/* Minimal wide character support.  wchar_t is a 32-bit code point; the only
 * multibyte encoding is UTF-8 (see also include/cz/utf8.h). */
#ifndef _CZ_LIBC_WCHAR_H
#define _CZ_LIBC_WCHAR_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifndef __cplusplus
#ifndef __WINT_TYPE__
#define __WINT_TYPE__ unsigned int
#endif
typedef __WINT_TYPE__ wint_t;
#endif
typedef struct { unsigned count; uint32_t partial; } mbstate_t;
#define WEOF ((wint_t)-1)
#ifndef WCHAR_MIN
#define WCHAR_MIN __WCHAR_MIN__
#define WCHAR_MAX __WCHAR_MAX__
#endif

size_t  wcslen(const wchar_t *s);
int     wcscmp(const wchar_t *a, const wchar_t *b);
int     wcsncmp(const wchar_t *a, const wchar_t *b, size_t n);
wchar_t *wcscpy(wchar_t *d, const wchar_t *s);
wchar_t *wcsncpy(wchar_t *d, const wchar_t *s, size_t n);
wchar_t *wcscat(wchar_t *d, const wchar_t *s);
wchar_t *wcschr(const wchar_t *s, wchar_t c);
wchar_t *wcsrchr(const wchar_t *s, wchar_t c);
wchar_t *wmemcpy(wchar_t *d, const wchar_t *s, size_t n);
wchar_t *wmemmove(wchar_t *d, const wchar_t *s, size_t n);
wchar_t *wmemset(wchar_t *d, wchar_t c, size_t n);
int     wmemcmp(const wchar_t *a, const wchar_t *b, size_t n);
wchar_t *wmemchr(const wchar_t *s, wchar_t c, size_t n);
int     mbsinit(const mbstate_t *ps);
size_t  mbrlen(const char *s, size_t n, mbstate_t *ps);
size_t  mbrtowc(wchar_t *pwc, const char *s, size_t n, mbstate_t *ps);
size_t  wcrtomb(char *s, wchar_t wc, mbstate_t *ps);
size_t  mbsrtowcs(wchar_t *dst, const char **src, size_t len, mbstate_t *ps);
size_t  wcsrtombs(char *dst, const wchar_t **src, size_t len, mbstate_t *ps);
wint_t  btowc(int c);
int     wctob(wint_t c);
int     wcwidth(wchar_t c);           /* 0 combining, 2 East Asian wide, 1 otherwise, -1 control */
int     wcswidth(const wchar_t *s, size_t n);
#ifdef __cplusplus
}
#endif
#endif
