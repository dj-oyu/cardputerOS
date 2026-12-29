/* What the Blood runtime calls and our libc does not have (see web.c). */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "web.h"

#define MAPS 512

/* ---- memory ----
 * tools/web_engine.py renames the library's malloc family to these.  All its
 * memory counts against one limit, and every few allocations, or a large one, are a place
 * where other threads get the CPU or the computation another core (an interrupt does the same, engine.c).
 * All of this runs where the renderer does, on any core: only the heap and web_engine_*() may be called. */
static size_t held, limit = 128u << 20;
size_t web_engine_mapped(void) { return held; }
void web_engine_limit(size_t bytes) { limit = bytes; }

static void breathe(size_t size)
{
    static u32 n;
    if (++n % 32 == 0 || size >= 65536)
        web_engine_look();
}

static bool fits(size_t n)
{
    breathe(n);
    if (n <= limit && held <= limit - n)
        return true;
    web_engine_say("over the limit of %u MB", (unsigned)(limit >> 20));
    errno = ENOMEM;
    return false;
}

/* In front of every block, so that web_engine_reset() finds them all. */
typedef struct block { struct block *prev, *next; void *base; size_t size; } block_t;
static block_t *blocks;
_Static_assert(sizeof(block_t) == 32, "keeps 16-byte alignment");

static void *add(u8 *base, size_t before, size_t n)
{
    if (!base)
        return NULL;
    block_t *b = (block_t *)(base + before) - 1;
    *b = (block_t){ NULL, blocks, base, n };
    if (blocks)
        blocks->prev = b;
    blocks = b;
    held += n;
    return b + 1;
}
static void drop(block_t *b)
{
    if (b->prev)
        b->prev->next = b->next;
    else
        blocks = b->next;
    if (b->next)
        b->next->prev = b->prev;
    held -= b->size;
}

void *cz_web_malloc(size_t n) { return fits(n) ? add(cz_malloc(n + sizeof(block_t)), sizeof(block_t), n) : NULL; }
void *cz_web_calloc(size_t n, size_t each)
{
    if (each && n > SIZE_MAX / each)
        return NULL;
    void *p = cz_web_malloc(n * each);
    return p ? memset(p, 0, n * each) : NULL;
}
void cz_web_free(void *p)
{
    if (!p)
        return;
    block_t *b = (block_t *)p - 1;
    drop(b);
    cz_free(b->base);
}
void *cz_web_realloc(void *p, size_t n)
{
    if (!p)
        return cz_web_malloc(n);
    if (!n) {
        cz_web_free(p);
        return NULL;
    }
    block_t *b = (block_t *)p - 1;
    size_t old = b->size;
    if (n > old && !fits(n - old))
        return NULL;
    if (b->base != b) {                      /* from posix_memalign */
        void *q = cz_web_malloc(n);
        if (q) {
            memcpy(q, p, CZ_MIN(old, n));
            cz_web_free(p);
        }
        return q;
    }
    drop(b);
    u8 *q = cz_realloc(b, n + sizeof *b);
    if (!q) {
        add((u8 *)b, sizeof *b, old);
        return NULL;
    }
    return add(q, sizeof *b, n);
}
int cz_web_posix_memalign(void **out, size_t align, size_t n)
{
    size_t before = CZ_MAX(align, sizeof(block_t));
    void *p = fits(n) ? add(cz_memalign(align, n + before), before, n) : NULL;
    if (!p)
        return ENOMEM;
    *out = p;
    return 0;
}

#define MAP_FAILED ((void *)-1)
static struct { u8 *p; size_t size, gone; } maps[MAPS];

/* Anonymous memory only.  The runtime maps more than it needs and unmaps the
 * ends to align a block: a mapping is freed once all of it is unmapped. */
void *mmap(void *at, size_t n, int prot, int flags, int fd, long off)
{
    (void)at; (void)prot; (void)flags; (void)off;
    n = (n + 4095) & ~4095ul;
    if (fd >= 0 || !fits(n))
        return MAP_FAILED;
    for (int i = 0; i < MAPS; i++) {
        if (maps[i].p)
            continue;
        u8 *p = cz_memalign(4096, n);
        if (!p)
            break;
        memset(p, 0, n);
        maps[i].p = p;
        maps[i].size = n;
        maps[i].gone = 0;
        held += n;
        return p;
    }
    web_engine_say("mmap of %u KB failed", (unsigned)(n / 1024));
    errno = ENOMEM;
    return MAP_FAILED;
}

int munmap(void *at, size_t n)
{
    n = (n + 4095) & ~4095ul;
    for (int i = 0; i < MAPS; i++) {
        if (!maps[i].p || (u8 *)at < maps[i].p || (u8 *)at + n > maps[i].p + maps[i].size)
            continue;
        maps[i].gone += n;
        if (maps[i].gone >= maps[i].size) {
            cz_free(maps[i].p);
            held -= maps[i].size;
            maps[i].p = NULL;
        }
        return 0;
    }
    web_engine_say("munmap of an unknown range");
    errno = EINVAL;
    return -1;
}

/* The library as it was linked: all its memory freed, its variables as at boot.  After a trap nothing
 * less gives back what the lost session held.  Its archive has sections of its own (linker.ld). */
extern u8 __web_data[], __web_data_end[], __web_bss[], __web_bss_end[];
bool web_engine_reset(void)
{
    static u8 *first;                        /* .data before anyone used it */
    size_t n = (size_t)(__web_data_end - __web_data);
    while (blocks)
        cz_web_free(blocks + 1);
    for (int i = 0; i < MAPS; i++) {
        cz_free(maps[i].p);
        maps[i].p = NULL;
    }
    held = 0;
    if (!first) {
        first = cz_malloc(n);
        if (!first)
            return false;
        memcpy(first, __web_data, n);
    }
    memcpy(__web_data, first, n);
    memset(__web_bss, 0, (size_t)(__web_bss_end - __web_bss));
    return true;
}

/* MADV_DONTNEED must leave zeros; the others are advice. */
int madvise(void *p, size_t n, int advice)
{
    if (advice == 4)
        memset(p, 0, n);
    return 0;
}
int mprotect(void *p, size_t n, int prot) { (void)p; (void)n; (void)prot; return 0; }

static int refuse(const char *what)
{
    web_engine_say("%s refused", what);
    errno = ENOSYS;
    return -1;
}
long syscall(long nr, ...) { web_engine_say("syscall %ld refused", nr); errno = ENOSYS; return -1; }
int open(const char *path, int flags, ...) { (void)path; (void)flags; return refuse("open"); }
int close(int fd) { (void)fd; return refuse("close"); }
int fcntl(int fd, int cmd, ...) { (void)fd; (void)cmd; return refuse("fcntl"); }
int fstat(int fd, void *st) { (void)fd; (void)st; return refuse("fstat"); }

int *__errno_location(void) { return &errno; }
char *cz_web_environ[1];
extern char **environ __attribute__((alias("cz_web_environ_ptr")));
char **cz_web_environ_ptr = cz_web_environ;
/* No optional CPU features: no LSE atomics, no crypto instructions. */
unsigned long getauxval(unsigned long type) { return type == 6 ? 4096 : 0; }
unsigned long __getauxval(unsigned long type) { return getauxval(type); }
int getppid(void) { return 1; }
int sched_yield(void) { web_engine_look(); return 0; }
int sigprocmask(int how, const void *set, void *old) { (void)how; (void)set; (void)old; return 0; }
void *dlsym(void *h, const char *name) { (void)h; (void)name; return NULL; }
char *dlerror(void) { return NULL; }
unsigned long pthread_self(void) { return 1; }              /* there is one, on whatever core */
int pthread_key_create(unsigned *key, void (*fn)(void *)) { (void)fn; *key = 0; return 0; }
int pthread_setspecific(unsigned key, const void *v) { (void)key; (void)v; return 0; }
int pthread_atfork(void (*a)(void), void (*b)(void), void (*c)(void)) { (void)a; (void)b; (void)c; return 0; }

/* What a trap prints. */
int cz_web_dprintf(int fd, const char *fmt, ...)
{
    char s[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    (void)fd;
    web_engine_say("%s", s);
    return n;
}
int cz_web_printf(const char *fmt, ...)
{
    char s[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    web_engine_say("%s", s);
    return n;
}
ssize_t cz_web_write(int fd, const void *p, size_t n)
{
    (void)fd;
    web_engine_say("%.*s", (int)CZ_MIN(n, 199u), (const char *)p);
    return (ssize_t)n;
}
int cz_web_putchar(int c) { return c; }
int cz_web_fflush(void *f) { (void)f; return 0; }

CZ_NORETURN void _exit(int code) { cz_panic("web: _exit(%d)", code); }
#endif
