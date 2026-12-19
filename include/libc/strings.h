#ifndef _CZ_LIBC_STRINGS_H
#define _CZ_LIBC_STRINGS_H
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
void bzero(void *p, size_t n);
void bcopy(const void *src, void *dst, size_t n);
int  bcmp(const void *a, const void *b, size_t n);
char *index(const char *s, int c);
char *rindex(const char *s, int c);
#define ffs(x)   __builtin_ffs(x)
#define ffsl(x)  __builtin_ffsl(x)
#define ffsll(x) __builtin_ffsll(x)
#ifdef __cplusplus
}
#endif
#endif
