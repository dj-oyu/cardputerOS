/* String and memory functions (portable C).
 *
 * memcpy, memmove, memset, memcmp, strlen, strchr and strcmp are optimised
 * AArch64 assembly (lib/libc/arch/aarch64, from Arm optimized-routines).  The
 * portable C versions below are always built under the names cz_c_<name>:
 * the libc self test benchmarks them against the assembly, and with
 * -DCZ_LIBC_NO_ASM (non-AArch64 hosts) they provide the standard names.
 *
 * GCC may turn loops into memcpy/memset calls; module.json passes
 * -fno-tree-loop-distribute-patterns so the C versions never call themselves. */
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>

void *cz_c_memcpy(void *dst, const void *src, size_t n);
void *cz_c_memmove(void *dst, const void *src, size_t n);
void *cz_c_memset(void *dst, int c, size_t n);
int cz_c_memcmp(const void *a, const void *b, size_t n);
size_t cz_c_strlen(const char *s);
char *cz_c_strchr(const char *s, int c);
int cz_c_strcmp(const char *a, const char *b);

void *cz_c_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    if ((((uintptr_t)d | (uintptr_t)s) & 7) == 0) {
        while (n >= 32) {
            uint64_t a = ((const uint64_t *)s)[0], b = ((const uint64_t *)s)[1];
            uint64_t c = ((const uint64_t *)s)[2], e = ((const uint64_t *)s)[3];
            ((uint64_t *)d)[0] = a; ((uint64_t *)d)[1] = b;
            ((uint64_t *)d)[2] = c; ((uint64_t *)d)[3] = e;
            d += 32; s += 32; n -= 32;
        }
        while (n >= 8) {
            *(uint64_t *)d = *(const uint64_t *)s;
            d += 8; s += 8; n -= 8;
        }
    }
    while (n--)
        *d++ = *s++;
    return dst;
}

void *cz_c_memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    if (d == s || n == 0)
        return dst;
    if (d < s || d >= s + n)
        return cz_c_memcpy(dst, src, n);
    d += n; s += n;
    while (n--)
        *--d = *--s;
    return dst;
}

void *cz_c_memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    uint64_t v = (uint8_t)c;
    v |= v << 8; v |= v << 16; v |= v << 32;
    while (n && ((uintptr_t)d & 7)) { *d++ = (uint8_t)c; n--; }
    while (n >= 32) {
        ((uint64_t *)d)[0] = v; ((uint64_t *)d)[1] = v;
        ((uint64_t *)d)[2] = v; ((uint64_t *)d)[3] = v;
        d += 32; n -= 32;
    }
    while (n >= 8) { *(uint64_t *)d = v; d += 8; n -= 8; }
    while (n--)
        *d++ = (uint8_t)c;
    return dst;
}

int cz_c_memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i])
            return x[i] - y[i];
    return 0;
}

void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = s;
    for (size_t i = 0; i < n; i++)
        if (p[i] == (uint8_t)c)
            return (void *)(p + i);
    return NULL;
}

void *memrchr(const void *s, int c, size_t n)
{
    const uint8_t *p = s;
    while (n--)
        if (p[n] == (uint8_t)c)
            return (void *)(p + n);
    return NULL;
}

void *memmem(const void *h, size_t hl, const void *n, size_t nl)
{
    if (nl == 0)
        return (void *)h;
    if (hl < nl)
        return NULL;
    const uint8_t *p = h;
    for (size_t i = 0; i + nl <= hl; i++)
        if (p[i] == *(const uint8_t *)n && memcmp(p + i, n, nl) == 0)
            return (void *)(p + i);
    return NULL;
}

size_t cz_c_strlen(const char *s) { const char *p = s; while (*p) p++; return p - s; }
size_t strnlen(const char *s, size_t max) { size_t i = 0; while (i < max && s[i]) i++; return i; }
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++) != 0) {} return r; }

char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

size_t strlcpy(char *d, const char *s, size_t n)
{
    size_t l = strlen(s);
    if (n) {
        size_t c = l < n - 1 ? l : n - 1;
        memcpy(d, s, c);
        d[c] = 0;
    }
    return l;
}

size_t strlcat(char *d, const char *s, size_t n)
{
    size_t dl = strnlen(d, n);
    if (dl == n)
        return n + strlen(s);
    return dl + strlcpy(d + dl, s, n - dl);
}

char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }

char *strncat(char *d, const char *s, size_t n)
{
    char *p = d + strlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = 0;
    return d;
}

int cz_c_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b || !*a)
            return (unsigned char)*a - (unsigned char)*b;
    }
    return 0;
}

int strcasecmp(const char *a, const char *b)
{
    while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { a++; b++; }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x)
            return x - y;
    }
    return 0;
}

char *cz_c_strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return NULL;
    }
}

char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (;; s++) {
        if (*s == (char)c) r = s;
        if (!*s) return (char *)r;
    }
}

char *strstr(const char *h, const char *n)
{
    size_t nl = strlen(n);
    if (!nl) return (char *)h;
    for (; *h; h++)
        if (*h == *n && strncmp(h, n, nl) == 0)
            return (char *)h;
    return NULL;
}

char *strcasestr(const char *h, const char *n)
{
    size_t nl = strlen(n);
    if (!nl) return (char *)h;
    for (; *h; h++)
        if (strncasecmp(h, n, nl) == 0)
            return (char *)h;
    return NULL;
}

char *strdup(const char *s)
{
    size_t l = strlen(s) + 1;
    char *d = malloc(l);
    if (d) memcpy(d, s, l);
    return d;
}

char *strndup(const char *s, size_t n)
{
    size_t l = strnlen(s, n);
    char *d = malloc(l + 1);
    if (d) { memcpy(d, s, l); d[l] = 0; }
    return d;
}

size_t strspn(const char *s, const char *a) { size_t i = 0; while (s[i] && strchr(a, s[i])) i++; return i; }
size_t strcspn(const char *s, const char *r) { size_t i = 0; while (s[i] && !strchr(r, s[i])) i++; return i; }
char *strpbrk(const char *s, const char *a) { s += strcspn(s, a); return *s ? (char *)s : NULL; }

char *strtok_r(char *s, const char *delim, char **save)
{
    if (!s) s = *save;
    s += strspn(s, delim);
    if (!*s) { *save = s; return NULL; }
    char *e = s + strcspn(s, delim);
    if (*e) *e++ = 0;
    *save = e;
    return s;
}

char *strtok(char *s, const char *delim) { static char *save; return strtok_r(s, delim, &save); }

char *strsep(char **sp, const char *delim)
{
    char *s = *sp;
    if (!s) return NULL;
    char *e = s + strcspn(s, delim);
    if (*e) { *e = 0; *sp = e + 1; } else *sp = NULL;
    return s;
}

static const char *const err_text[] = {
    [0] = "Success", [EPERM] = "Operation not permitted", [ENOENT] = "No such file or directory",
    [ESRCH] = "No such process", [EINTR] = "Interrupted", [EIO] = "I/O error",
    [ENXIO] = "No such device or address", [E2BIG] = "Argument list too long",
    [ENOEXEC] = "Exec format error", [EBADF] = "Bad file descriptor", [ECHILD] = "No child process",
    [EAGAIN] = "Try again", [ENOMEM] = "Out of memory", [EACCES] = "Permission denied",
    [EFAULT] = "Bad address", [EBUSY] = "Busy", [EEXIST] = "File exists",
    [EXDEV] = "Cross-device link", [ENODEV] = "No such device", [ENOTDIR] = "Not a directory",
    [EISDIR] = "Is a directory", [EINVAL] = "Invalid argument", [ENFILE] = "Too many open files in system",
    [EMFILE] = "Too many open files", [ENOTTY] = "Not a tty", [EFBIG] = "File too large",
    [ENOSPC] = "No space left on device", [ESPIPE] = "Invalid seek", [EROFS] = "Read-only file system",
    [EMLINK] = "Too many links", [EPIPE] = "Broken pipe", [EDOM] = "Domain error",
    [ERANGE] = "Result not representable", [EDEADLK] = "Deadlock", [ENAMETOOLONG] = "Filename too long",
    [ENOLCK] = "No locks available", [ENOSYS] = "Not implemented", [ENOTEMPTY] = "Directory not empty",
    [ELOOP] = "Too many symbolic links", [ENOMSG] = "No message", [ENODATA] = "No data",
    [ETIME] = "Timer expired", [EPROTO] = "Protocol error", [EBADMSG] = "Bad message",
    [EOVERFLOW] = "Value too large", [EILSEQ] = "Illegal byte sequence", [ENOTSOCK] = "Not a socket",
    [EDESTADDRREQ] = "Destination address required", [EMSGSIZE] = "Message too large",
    [EPROTOTYPE] = "Protocol wrong type for socket", [ENOPROTOOPT] = "Protocol not available",
    [EPROTONOSUPPORT] = "Protocol not supported", [EOPNOTSUPP] = "Not supported",
    [EAFNOSUPPORT] = "Address family not supported", [EADDRINUSE] = "Address in use",
    [EADDRNOTAVAIL] = "Address not available", [ENETDOWN] = "Network is down",
    [ENETUNREACH] = "Network unreachable", [ENETRESET] = "Connection reset by network",
    [ECONNABORTED] = "Connection aborted", [ECONNRESET] = "Connection reset",
    [ENOBUFS] = "No buffer space", [EISCONN] = "Already connected", [ENOTCONN] = "Not connected",
    [ESHUTDOWN] = "Endpoint shut down", [ETIMEDOUT] = "Timed out", [ECONNREFUSED] = "Connection refused",
    [EHOSTDOWN] = "Host is down", [EHOSTUNREACH] = "Host unreachable", [EALREADY] = "Operation already in progress",
    [EINPROGRESS] = "Operation in progress", [ECANCELED] = "Operation canceled",
};

/* accepts errno values and negative CZ_E* codes (same numbers) */
char *strerror(int err)
{
    unsigned e = err < 0 ? 0u - (unsigned)err : (unsigned)err;
    if (e < sizeof(err_text) / sizeof(err_text[0]) && err_text[e])
        return (char *)err_text[e];
    switch (e) {
    case 200: return "Closed";                 /* CZ_ECLOSED */
    case 201: return "Authentication failed";  /* CZ_EAUTH */
    default: return "Unknown error";
    }
}

int strerror_r(int err, char *buf, size_t n)
{
    const char *s = strerror(err);
    if (strlcpy(buf, s, n) >= n)
        return ERANGE;
    return 0;
}

char *strsignal(int sig)
{
    static char buf[24];
    switch (sig) {
    case SIGINT: return "Interrupt";
    case SIGABRT: return "Aborted";
    case SIGSEGV: return "Segmentation fault";
    case SIGTERM: return "Terminated";
    case SIGKILL: return "Killed";
    case SIGPIPE: return "Broken pipe";
    default:
        snprintf(buf, sizeof buf, "Signal %d", sig);
        return buf;
    }
}

char *strchrnul(const char *s, int c)
{
    while (*s && *s != (char)c)
        s++;
    return (char *)s;
}

char *stpcpy(char *d, const char *s)
{
    while ((*d = *s++) != 0)
        d++;
    return d;
}

char *stpncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    char *end = d + i;
    for (; i < n; i++) d[i] = 0;
    return end;
}

void *memccpy(void *dst, const void *src, int c, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    for (size_t i = 0; i < n; i++) {
        d[i] = s[i];
        if (s[i] == (unsigned char)c)
            return d + i + 1;
    }
    return NULL;
}

void *mempcpy(void *dst, const void *src, size_t n) { return (char *)memcpy(dst, src, n) + n; }
int strcoll(const char *a, const char *b) { return strcmp(a, b); }

size_t strxfrm(char *d, const char *s, size_t n)
{
    size_t l = strlen(s);
    if (l < n)
        memcpy(d, s, l + 1);
    return l;
}

void explicit_bzero(void *p, size_t n)
{
    memset(p, 0, n);
    __asm__ volatile("" :: "r"(p) : "memory");
}

void bzero(void *p, size_t n) { memset(p, 0, n); }
void bcopy(const void *src, void *dst, size_t n) { memmove(dst, src, n); }
int bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
char *index(const char *s, int c) { return strchr(s, c); }
char *rindex(const char *s, int c) { return strrchr(s, c); }

#ifdef CZ_LIBC_NO_ASM
/* no assembly versions for this target: the C versions get the standard names */
void *memcpy(void *d, const void *s, size_t n) { return cz_c_memcpy(d, s, n); }
void *memmove(void *d, const void *s, size_t n) { return cz_c_memmove(d, s, n); }
void *memset(void *d, int c, size_t n) { return cz_c_memset(d, c, n); }
int memcmp(const void *a, const void *b, size_t n) { return cz_c_memcmp(a, b, n); }
size_t strlen(const char *s) { return cz_c_strlen(s); }
char *strchr(const char *s, int c) { return cz_c_strchr(s, c); }
int strcmp(const char *a, const char *b) { return cz_c_strcmp(a, b); }
#endif
