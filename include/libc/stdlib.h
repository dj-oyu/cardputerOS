/* <stdlib.h> (lib/libc/stdlib.c, strtod.c, wchar.c).  malloc maps to the
 * kernel heap (cz_malloc).  exit() ends the calling thread. */
#ifndef _CZ_LIBC_STDLIB_H
#define _CZ_LIBC_STDLIB_H
#include <stddef.h>
#include <alloca.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifndef NULL
#define NULL ((void *)0)
#endif
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 0x7fffffff
#define MB_CUR_MAX 4                 /* UTF-8 */
void *malloc(size_t n);
void *calloc(size_t n, size_t sz);
void *realloc(void *p, size_t n);
void *reallocarray(void *p, size_t n, size_t sz);
void  free(void *p);
void *aligned_alloc(size_t align, size_t n);
int   posix_memalign(void **out, size_t align, size_t n);
int   abs(int x);
long  labs(long x);
long long llabs(long long x);
int   atoi(const char *s);
long  atol(const char *s);
long long atoll(const char *s);
double atof(const char *s);
long  strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
long long strtoll(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
/* correctly rounded (musl floatscan): decimal, hex floats, inf, nan */
double strtod(const char *s, char **end);
float  strtof(const char *s, char **end);
long double strtold(const char *s, char **end);   /* parsed as double precision */
void  qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
void  qsort_r(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *, void *), void *arg);
void *bsearch(const void *key, const void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
int   rand(void);
int   rand_r(unsigned *seed);
void  srand(unsigned seed);
long  random(void);
void  srandom(unsigned seed);
__attribute__((noreturn)) void abort(void);
__attribute__((noreturn)) void exit(int code);
__attribute__((noreturn)) void _Exit(int code);
int   atexit(void (*fn)(void));      /* accepted, never called (threads do not exit the system) */
char *getenv(const char *name);      /* always NULL */
int   setenv(const char *name, const char *value, int overwrite);   /* -1, ENOSYS */
int   unsetenv(const char *name);
int   system(const char *cmd);       /* -1 */
typedef struct { int quot, rem; } div_t;
typedef struct { long quot, rem; } ldiv_t;
typedef struct { long long quot, rem; } lldiv_t;
div_t div(int a, int b);
ldiv_t ldiv(long a, long b);
lldiv_t lldiv(long long a, long long b);
/* multibyte = UTF-8 */
int    mblen(const char *s, size_t n);
int    mbtowc(wchar_t *pwc, const char *s, size_t n);
int    wctomb(char *s, wchar_t wc);
size_t mbstowcs(wchar_t *dst, const char *src, size_t n);
size_t wcstombs(char *dst, const wchar_t *src, size_t n);
#ifdef __cplusplus
}
#endif
#endif
