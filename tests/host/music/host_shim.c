/* Host implementations of the few kernel/VFS functions lib/codecs and the
 * player DSP use, so they can be unit tested with the host compiler. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <time.h>
#include <cz/kernel.h>
#include <cz/vfs.h>

struct cz_file { FILE *f; };

int cz_open(const char *path, int flags, cz_file_t **out)
{
    (void)flags;
    FILE *f = fopen(path, "rb");
    if (!f)
        return -CZ_ENOENT;
    cz_file_t *h = malloc(sizeof(*h));
    h->f = f;
    *out = h;
    return 0;
}

ssize_t cz_read(cz_file_t *f, void *buf, size_t n)
{
    /* short reads on purpose: exercise the decoders' read loops */
    static unsigned salt;
    if (n > 3000 && (++salt & 3) == 0)
        n = 3000;
    size_t r = fread(buf, 1, n, f->f);
    return ferror(f->f) ? -CZ_EIO : (ssize_t)r;
}

i64 cz_seek(cz_file_t *f, i64 off, int whence)
{
    if (fseeko(f->f, off, whence) != 0)
        return -CZ_EINVAL;
    return ftello(f->f);
}

i64 cz_tell(cz_file_t *f) { return ftello(f->f); }

i64 cz_fsize(cz_file_t *f)
{
    off_t cur = ftello(f->f);
    fseeko(f->f, 0, SEEK_END);
    off_t sz = ftello(f->f);
    fseeko(f->f, cur, SEEK_SET);
    return sz;
}

int cz_close(cz_file_t *f)
{
    fclose(f->f);
    free(f);
    return 0;
}

int yield_count;
void cz_yield(void) { yield_count++; }

u64 cz_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000u + (u64)ts.tv_nsec / 1000u;
}

u64 cz_time_ms(void) { return cz_time_us() / 1000; }

void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (level > CZ_LOG_INFO)
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%s] ", tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
