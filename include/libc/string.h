/* <string.h>.  memcpy/memmove/memset/memcmp/strlen/strchr/strcmp are
 * optimised AArch64 assembly (lib/libc/arch/aarch64, from Arm
 * optimized-routines); the rest is portable C (lib/libc/string.c). */
#ifndef _CZ_LIBC_STRING_H
#define _CZ_LIBC_STRING_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifndef NULL
#define NULL ((void *)0)
#endif
void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
void  *memset(void *dst, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
void  *memchr(const void *s, int c, size_t n);
void  *memrchr(const void *s, int c, size_t n);
void  *memmem(const void *h, size_t hl, const void *n, size_t nl);
void  *memccpy(void *dst, const void *src, int c, size_t n);
void  *mempcpy(void *dst, const void *src, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t max);
char  *strcpy(char *d, const char *s);
char  *strncpy(char *d, const char *s, size_t n);
char  *stpcpy(char *d, const char *s);
char  *stpncpy(char *d, const char *s, size_t n);
size_t strlcpy(char *d, const char *s, size_t n);
size_t strlcat(char *d, const char *s, size_t n);
char  *strcat(char *d, const char *s);
char  *strncat(char *d, const char *s, size_t n);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
int    strcoll(const char *a, const char *b);          /* = strcmp ("C" locale) */
size_t strxfrm(char *d, const char *s, size_t n);
int    strcasecmp(const char *a, const char *b);
int    strncasecmp(const char *a, const char *b, size_t n);
char  *strchr(const char *s, int c);
char  *strchrnul(const char *s, int c);
char  *strrchr(const char *s, int c);
char  *strstr(const char *h, const char *n);
char  *strcasestr(const char *h, const char *n);
char  *strdup(const char *s);
char  *strndup(const char *s, size_t n);
char  *strtok_r(char *s, const char *delim, char **save);
char  *strtok(char *s, const char *delim);
char  *strsep(char **s, const char *delim);
size_t strspn(const char *s, const char *accept);
size_t strcspn(const char *s, const char *reject);
char  *strpbrk(const char *s, const char *accept);
char  *strerror(int err);                 /* accepts errno values and -CZ_E* codes */
int    strerror_r(int err, char *buf, size_t n);
char  *strsignal(int sig);
void   explicit_bzero(void *p, size_t n); /* not optimised away (for secrets) */
#ifdef __cplusplus
}
#endif
#endif
