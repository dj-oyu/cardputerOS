/* Host implementations of the kernel / VFS / settings APIs that lib/libc
 * uses, so the libc can be unit tested on the development machine. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

/* console: captured for the printf/stdout tests */
char shim_console[65536] = { 0 };
size_t shim_console_len;
void cz_console_write(const char *s, size_t n)
{
    for (size_t i = 0; i < n && shim_console_len + 1 < sizeof(shim_console); i++)
        shim_console[shim_console_len++] = s[i];
    shim_console[shim_console_len] = 0;
}
void cz_console_putc(char c) { cz_console_write(&c, 1); }
int cz_console_getc(void) { return -1; }

void *cz_malloc(size_t n) { return malloc(n); }
void *cz_calloc(size_t n, size_t sz) { return calloc(n, sz); }
void *cz_realloc(void *p, size_t n) { return realloc(p, n); }
void cz_free(void *p) { free(p); }
void *cz_memalign(size_t a, size_t n) { void *p = NULL; return posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n) ? NULL : p; }

void cz_panic(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "cz_panic: ");
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    abort();
}
void cz_thread_exit(void) { exit(0); }
void cz_yield(void) {}

uint64_t cz_time_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000u + tv.tv_usec;
}
uint64_t cz_time_ms(void) { return cz_time_us() / 1000; }
int64_t shim_wallclock = 1700000000;
int64_t cz_wallclock(void) { return shim_wallclock; }
uint64_t shim_slept_us;
void cz_sleep_us(uint64_t us) { shim_slept_us += us; }
void cz_sleep_ms(uint32_t ms) { shim_slept_us += ms * 1000ull; }
int shim_tz_offset_min;
int cz_setting_get_int(const char *key, int def)
{
    if (strcmp(key, "time.tz_offset_min") == 0) return shim_tz_offset_min;
    return def;
}
const char *cz_setting_get(const char *key, const char *def) { return def; }

/* ---- VFS on top of POSIX ---- */
struct cz_file { int fd; };
enum { CZ_O_RDONLY = 0, CZ_O_WRONLY = 1, CZ_O_RDWR = 2, CZ_O_CREAT = 0x40,
       CZ_O_TRUNC = 0x200, CZ_O_APPEND = 0x400, CZ_O_EXCL = 0x80 };
int shim_open_count;

int cz_open(const char *path, int flags, struct cz_file **out)
{
    int f = (flags & 3) == CZ_O_WRONLY ? O_WRONLY : (flags & 3) == CZ_O_RDWR ? O_RDWR : O_RDONLY;
    if (flags & CZ_O_CREAT) f |= O_CREAT;
    if (flags & CZ_O_TRUNC) f |= O_TRUNC;
    if (flags & CZ_O_EXCL) f |= O_EXCL;
    /* CZ_O_APPEND deliberately not mapped: like FatFs it only positions at
     * open; libc must seek to the end before every append write itself. */
    if (flags & CZ_O_APPEND) f |= 0;
    int fd = open(path, f, 0644);
    if (fd < 0) return -errno;
    if (flags & CZ_O_APPEND) lseek(fd, 0, SEEK_END);
    struct cz_file *cf = malloc(sizeof(*cf));
    cf->fd = fd;
    *out = cf;
    shim_open_count++;
    return 0;
}
long cz_read(struct cz_file *f, void *buf, size_t n) { ssize_t r = read(f->fd, buf, n); return r < 0 ? -errno : r; }
long cz_write(struct cz_file *f, const void *buf, size_t n) { ssize_t r = write(f->fd, buf, n); return r < 0 ? -errno : r; }
int64_t cz_seek(struct cz_file *f, int64_t off, int whence)
{
    off_t r = lseek(f->fd, off, whence);
    return r < 0 ? -errno : r;
}
int64_t cz_tell(struct cz_file *f) { return lseek(f->fd, 0, SEEK_CUR); }
int64_t cz_fsize(struct cz_file *f) { struct stat st; fstat(f->fd, &st); return st.st_size; }
int cz_fsync(struct cz_file *f) { return 0; }
int cz_close(struct cz_file *f) { close(f->fd); free(f); shim_open_count--; return 0; }
int cz_unlink(const char *path) { return unlink(path) ? -errno : 0; }
int cz_rename(const char *a, const char *b) { return rename(a, b) ? -errno : 0; }
typedef struct { uint64_t size; bool is_dir; int64_t mtime; } shim_stat_t;
int cz_stat(const char *path, shim_stat_t *st)
{
    struct stat s;
    if (stat(path, &s)) return -errno;
    st->size = (uint64_t)s.st_size;
    st->is_dir = S_ISDIR(s.st_mode);
    st->mtime = s.st_mtime;
    return 0;
}
void cz_wallclock_set(int64_t t) { shim_wallclock = t; }
