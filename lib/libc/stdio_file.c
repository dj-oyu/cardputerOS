/* stdio FILE streams on top of the VFS (include/cz/vfs.h).
 *
 * One buffer per stream (CZF_BUFSZ bytes, allocated on first use) that is
 * either a read window or pending write data.  Mixed read/write ("r+",
 * "w+", "a+") switches direction transparently (the C standard requires an
 * fseek/fflush in between; we do not).  Append mode seeks to the end before
 * every buffer flush, so it does not depend on VFS O_APPEND semantics.
 *
 * stdout/stderr are unbuffered console streams (cz_console_write); printf()
 * stages its output in 256 byte chunks, so one call is one or a few console
 * writes.  stdin always reports EOF (the shell owns console input).
 *
 * No locking: threads are cooperative, but VFS calls can block, so do not
 * use one FILE from several threads at the same time without a mutex.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <cz/vfs.h>
#include <cz/kernel.h>
#include "stdio_impl.h"

static struct cz_FILE f_stdin  = { .flags = CZF_READ  | CZF_CONSOLE | CZF_STATIC, .bufmode = _IONBF };
static struct cz_FILE f_stdout = { .flags = CZF_WRITE | CZF_CONSOLE | CZF_STATIC, .bufmode = _IONBF };
static struct cz_FILE f_stderr = { .flags = CZF_WRITE | CZF_CONSOLE | CZF_STATIC, .bufmode = _IONBF };
FILE *stdin = &f_stdin;
FILE *stdout = &f_stdout;
FILE *stderr = &f_stderr;

static FILE *open_list;

static int set_err(FILE *f, int e)
{
    f->flags |= CZF_ERR;
    errno = e;
    return EOF;
}

static int ensure_buf(FILE *f)
{
    if (f->buf)
        return 0;
    if (!f->bufsize)
        f->bufsize = CZF_BUFSZ;
    f->buf = malloc(CZF_UNGET + f->bufsize);
    if (!f->buf) {
        errno = ENOMEM;
        f->bufsize = 0;
        return -1;
    }
    f->flags |= CZF_OWNBUF;
    f->rpos = f->rend = CZF_UNGET;
    return 0;
}

/* write all of p[0..n) to the VFS file */
static int vfs_write_all(FILE *f, const unsigned char *p, size_t n)
{
    if (f->flags & CZF_APPEND) {
        i64 r = cz_seek(f->vf, 0, CZ_SEEK_END);
        if (r < 0)
            return set_err(f, (int)-r);
    }
    while (n) {
        ssize_t r = cz_write(f->vf, p, n);
        if (r <= 0)
            return set_err(f, r < 0 ? (int)-r : ENOSPC);
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int flush_write(FILE *f)
{
    if (f->mode != 2)
        return 0;
    size_t n = f->wlen;
    f->wlen = 0;
    f->mode = 0;
    if (!n)
        return 0;
    return vfs_write_all(f, f->buf + CZF_UNGET, n);
}

/* drop the read window; seek the VFS back to the logical position */
static int drop_read(FILE *f)
{
    if (f->mode != 1)
        return 0;
    size_t unread = f->rend - f->rpos;
    f->rpos = f->rend = CZF_UNGET;
    f->mode = 0;
    if (unread) {
        i64 r = cz_seek(f->vf, -(i64)unread, CZ_SEEK_CUR);
        if (r < 0)
            return set_err(f, (int)-r);
    }
    return 0;
}

static int to_read(FILE *f)
{
    if (!(f->flags & CZF_READ))
        return set_err(f, EBADF);
    if (f->mode == 1)
        return 0;
    if (f->mode == 2 && flush_write(f))
        return EOF;
    if (ensure_buf(f))
        return set_err(f, ENOMEM);
    f->rpos = f->rend = CZF_UNGET;
    f->mode = 1;
    return 0;
}

static int to_write(FILE *f)
{
    if (!(f->flags & CZF_WRITE))
        return set_err(f, EBADF);
    if (f->mode == 2)
        return 0;
    if (f->mode == 1 && drop_read(f))
        return EOF;
    if (ensure_buf(f))
        return set_err(f, ENOMEM);
    f->wlen = 0;
    f->mode = 2;
    return 0;
}

/* refill the read window; returns bytes available, 0 at EOF, -1 on error */
static ssize_t fill(FILE *f)
{
    if (f->flags & CZF_CONSOLE) {
        f->flags |= CZF_EOF;
        return 0;
    }
    ssize_t r = cz_read(f->vf, f->buf + CZF_UNGET, f->bufsize);
    if (r < 0) {
        set_err(f, (int)-r);
        return -1;
    }
    if (r == 0) {
        f->flags |= CZF_EOF;
        return 0;
    }
    f->rpos = CZF_UNGET;
    f->rend = CZF_UNGET + (size_t)r;
    return r;
}

/* ---- open / close ------------------------------------------------------ */
static int parse_mode(const char *mode, unsigned *fl)
{
    int o;
    switch (*mode) {
    case 'r': o = CZ_O_RDONLY; *fl = CZF_READ; break;
    case 'w': o = CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC; *fl = CZF_WRITE; break;
    case 'a': o = CZ_O_WRONLY | CZ_O_CREAT | CZ_O_APPEND; *fl = CZF_WRITE | CZF_APPEND; break;
    default: return -1;
    }
    for (const char *m = mode + 1; *m; m++) {
        if (*m == '+') {
            o = (o & ~3) | CZ_O_RDWR;
            *fl |= CZF_READ | CZF_WRITE;
        } else if (*m == 'x') {
            o |= CZ_O_EXCL;
        } else if (*m != 'b' && *m != 'e' && *m != 't') {
            return -1;
        }
    }
    return o;
}

static FILE *open_into(FILE *f, const char *path, const char *mode)
{
    unsigned fl;
    int o = parse_mode(mode, &fl);
    if (o < 0) {
        errno = EINVAL;
        return NULL;
    }
    cz_file_t *vf;
    int r = cz_open(path, o, &vf);
    if (r < 0) {
        errno = -r;
        return NULL;
    }
    /* "a+": reads start at the beginning (glibc/POSIX); writes still append */
    if ((fl & CZF_APPEND) && (fl & CZF_READ))
        cz_seek(vf, 0, CZ_SEEK_SET);
    f->vf = vf;
    f->flags = fl | (f->flags & (CZF_STATIC | CZF_OWNBUF));
    f->mode = 0;
    f->wlen = 0;
    f->rpos = f->rend = CZF_UNGET;
    return f;
}

FILE *fopen(const char *path, const char *mode)
{
    if (!path || !mode) {
        errno = EINVAL;
        return NULL;
    }
    FILE *f = calloc(1, sizeof(*f));
    if (!f) {
        errno = ENOMEM;
        return NULL;
    }
    f->bufmode = _IOFBF;
    if (!open_into(f, path, mode)) {
        free(f);
        return NULL;
    }
    f->next = open_list;
    open_list = f;
    return f;
}

static void unlink_stream(FILE *f)
{
    for (FILE **pp = &open_list; *pp; pp = &(*pp)->next) {
        if (*pp == f) {
            *pp = f->next;
            break;
        }
    }
}

static int close_vf(FILE *f)
{
    int ret = 0;
    if (f->mode == 2 && flush_write(f))
        ret = EOF;
    if (f->vf) {
        int r = cz_close(f->vf);
        if (r < 0 && !ret) {
            errno = -r;
            ret = EOF;
        }
        f->vf = NULL;
    }
    f->mode = 0;
    return ret;
}

int fclose(FILE *f)
{
    if (!f)
        return EOF;
    if (f->flags & CZF_CONSOLE)
        return 0;
    int ret = close_vf(f);
    unlink_stream(f);
    if (f->flags & CZF_OWNBUF)
        free(f->buf);
    if (!(f->flags & CZF_STATIC))
        free(f);
    else
        f->buf = NULL, f->flags &= ~CZF_OWNBUF;
    return ret;
}

FILE *freopen(const char *path, const char *mode, FILE *f)
{
    if (!f)
        return NULL;
    if (!path) {
        errno = EINVAL;     /* changing the mode of an open stream: unsupported */
        return NULL;
    }
    if (!(f->flags & CZF_CONSOLE))
        close_vf(f);
    unsigned keep = f->flags & (CZF_STATIC | CZF_OWNBUF);
    f->flags = keep;
    if (f->bufmode == _IONBF && (keep & CZF_STATIC))
        f->bufmode = _IOFBF;
    if (!open_into(f, path, mode)) {
        unlink_stream(f);
        if (!(keep & CZF_STATIC)) {
            if (keep & CZF_OWNBUF)
                free(f->buf);
            free(f);
        }
        return NULL;
    }
    unlink_stream(f);
    f->next = open_list;
    open_list = f;
    return f;
}

/* ---- writing ------------------------------------------------------------ */
size_t __cz_fwrite(const void *p, size_t n, FILE *f)
{
    if (!n)
        return 0;
    if (f->flags & CZF_CONSOLE) {
        if (!(f->flags & CZF_WRITE)) {
            set_err(f, EBADF);
            return 0;
        }
        cz_console_write(p, n);
        return n;
    }
    if (to_write(f))
        return 0;
    const unsigned char *s = p;
    if (n >= f->bufsize) {
        /* large write: bypass the buffer */
        if (flush_write(f) || vfs_write_all(f, s, n))
            return 0;
        f->mode = 0;
        return n;
    }
    size_t left = n;
    while (left) {
        size_t c = f->bufsize - f->wlen;
        if (c > left)
            c = left;
        memcpy(f->buf + CZF_UNGET + f->wlen, s, c);
        f->wlen += c;
        s += c;
        left -= c;
        if (f->wlen == f->bufsize) {
            if (flush_write(f))
                return n - left - c;   /* bytes of this chunk are lost with the error */
            f->mode = 2;
        }
    }
    if (f->bufmode == _IONBF || (f->bufmode == _IOLBF && memchr(p, '\n', n))) {
        if (flush_write(f))
            return 0;
    }
    return n;
}

size_t fwrite(const void *buf, size_t size, size_t n, FILE *f)
{
    if (!size || !n)
        return 0;
    if (n > SIZE_MAX / size) {
        set_err(f, EOVERFLOW);
        return 0;
    }
    size_t w = __cz_fwrite(buf, size * n, f);
    return w == size * n ? n : w / size;
}

int fputc(int c, FILE *f)
{
    unsigned char ch = (unsigned char)c;
    if (f->mode == 2 && f->wlen + 1 < f->bufsize && f->bufmode == _IOFBF) {
        f->buf[CZF_UNGET + f->wlen++] = ch;
        return ch;
    }
    return __cz_fwrite(&ch, 1, f) == 1 ? ch : EOF;
}

int putc(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }

int fputs(const char *s, FILE *f)
{
    size_t n = strlen(s);
    return __cz_fwrite(s, n, f) == n ? 0 : EOF;
}

int puts(const char *s)
{
    if (fputs(s, stdout) == EOF || fputc('\n', stdout) == EOF)
        return EOF;
    return 0;
}

/* ---- reading ------------------------------------------------------------ */
int __cz_fgetc(FILE *f)
{
    if (f->mode == 1 && f->rpos < f->rend)
        return f->buf[f->rpos++];
    if (f->flags & CZF_CONSOLE) {
        if (!(f->flags & CZF_READ)) {
            set_err(f, EBADF);
            return EOF;
        }
        f->flags |= CZF_EOF;
        return EOF;
    }
    if (to_read(f))
        return EOF;
    if (f->rpos >= f->rend && fill(f) <= 0)
        return EOF;
    return f->buf[f->rpos++];
}

int fgetc(FILE *f) { return __cz_fgetc(f); }
int getc(FILE *f) { return __cz_fgetc(f); }
int getchar(void) { return __cz_fgetc(stdin); }

int __cz_fungetc(int c, FILE *f)
{
    if (c == EOF)
        return EOF;
    if (f->flags & CZF_CONSOLE)
        return EOF;
    if (to_read(f))
        return EOF;
    if (f->rpos == 0)
        return EOF;           /* more than CZF_UNGET pushed back bytes */
    f->buf[--f->rpos] = (unsigned char)c;
    f->flags &= ~CZF_EOF;
    return (unsigned char)c;
}

int ungetc(int c, FILE *f) { return __cz_fungetc(c, f); }

size_t fread(void *buf, size_t size, size_t n, FILE *f)
{
    if (!size || !n)
        return 0;
    if (n > SIZE_MAX / size) {
        set_err(f, EOVERFLOW);
        return 0;
    }
    size_t total = size * n, got = 0;
    unsigned char *d = buf;
    if (f->flags & CZF_CONSOLE) {
        f->flags |= CZF_EOF;
        return 0;
    }
    if (to_read(f))
        return 0;
    while (got < total) {
        size_t avail = f->rend - f->rpos;
        if (avail) {
            size_t c = total - got < avail ? total - got : avail;
            memcpy(d + got, f->buf + f->rpos, c);
            f->rpos += c;
            got += c;
            continue;
        }
        size_t want = total - got;
        if (want >= f->bufsize) {
            /* large read: straight into the caller's buffer */
            ssize_t r = cz_read(f->vf, d + got, want);
            if (r < 0) { set_err(f, (int)-r); break; }
            if (r == 0) { f->flags |= CZF_EOF; break; }
            got += (size_t)r;
            continue;
        }
        if (fill(f) <= 0)
            break;
    }
    return got / size;
}

char *fgets(char *s, int n, FILE *f)
{
    if (n <= 0)
        return NULL;
    int i = 0;
    while (i < n - 1) {
        if (f->mode == 1 && f->rpos < f->rend) {
            /* fast path: copy from the buffer up to a newline */
            size_t avail = f->rend - f->rpos, room = (size_t)(n - 1 - i);
            size_t c = avail < room ? avail : room;
            unsigned char *nl = memchr(f->buf + f->rpos, '\n', c);
            if (nl)
                c = (size_t)(nl - (f->buf + f->rpos)) + 1;
            memcpy(s + i, f->buf + f->rpos, c);
            f->rpos += c;
            i += (int)c;
            if (nl)
                break;
            continue;
        }
        int c = __cz_fgetc(f);
        if (c == EOF)
            break;
        s[i++] = (char)c;
        if (c == '\n')
            break;
    }
    if (i == 0)
        return NULL;
    s[i] = 0;
    return s;
}

ssize_t getdelim(char **line, size_t *cap, int delim, FILE *f)
{
    if (!line || !cap) {
        errno = EINVAL;
        return -1;
    }
    size_t len = 0;
    for (;;) {
        int c = __cz_fgetc(f);
        if (c == EOF)
            break;
        if (len + 2 > *cap || !*line) {
            size_t nc = *cap < 64 ? 128 : *cap * 2;
            char *nl = realloc(*line, nc);
            if (!nl) {
                set_err(f, ENOMEM);
                return -1;
            }
            *line = nl;
            *cap = nc;
        }
        (*line)[len++] = (char)c;
        if (c == delim)
            break;
    }
    if (!len)
        return -1;
    (*line)[len] = 0;
    return (ssize_t)len;
}

ssize_t getline(char **line, size_t *cap, FILE *f) { return getdelim(line, cap, '\n', f); }

/* ---- positioning ------------------------------------------------------- */
int fseek(FILE *f, long off, int whence)
{
    if (f->flags & CZF_CONSOLE) {
        errno = ESPIPE;
        return -1;
    }
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) {
        errno = EINVAL;
        return -1;
    }
    if (f->mode == 2 && flush_write(f))
        return -1;
    if (whence == SEEK_CUR) {
        /* resolve against the logical position (read-ahead and ungetc
         * included) so a failing seek leaves the stream untouched */
        long cur = ftell(f);
        if (cur < 0)
            return -1;
        off += cur;
        whence = SEEK_SET;
    }
    if (whence == SEEK_SET && off < 0) {
        errno = EINVAL;
        return -1;
    }
    i64 r = cz_seek(f->vf, off, whence);
    if (r < 0) {
        errno = (int)-r;
        return -1;
    }
    f->rpos = f->rend = CZF_UNGET;
    f->mode = 0;
    f->flags &= ~CZF_EOF;
    return 0;
}

long ftell(FILE *f)
{
    if (f->flags & CZF_CONSOLE) {
        errno = ESPIPE;
        return -1;
    }
    i64 pos;
    if (f->mode == 2 && (f->flags & CZF_APPEND)) {
        pos = cz_fsize(f->vf);
        if (pos >= 0)
            pos += (i64)f->wlen;
    } else {
        pos = cz_tell(f->vf);
        if (pos >= 0) {
            if (f->mode == 1)
                pos -= (i64)(f->rend - f->rpos);
            else if (f->mode == 2)
                pos += (i64)f->wlen;
        }
    }
    if (pos < 0) {
        errno = pos < 0 ? (int)-pos : EIO;
        return -1;
    }
    return (long)pos;
}

int fseeko(FILE *f, off_t off, int whence) { return fseek(f, off, whence); }
off_t ftello(FILE *f) { return ftell(f); }
int fgetpos(FILE *f, fpos_t *pos) { long p = ftell(f); if (p < 0) return -1; *pos = p; return 0; }
int fsetpos(FILE *f, const fpos_t *pos) { return fseek(f, *pos, SEEK_SET); }

void rewind(FILE *f)
{
    fseek(f, 0, SEEK_SET);
    f->flags &= ~CZF_ERR;
}

/* ---- state / buffering ------------------------------------------------- */
int feof(FILE *f) { return !!(f->flags & CZF_EOF); }
int ferror(FILE *f) { return !!(f->flags & CZF_ERR); }
void clearerr(FILE *f) { f->flags &= ~(CZF_EOF | CZF_ERR); }

static int flush_one(FILE *f)
{
    if (f->flags & CZF_CONSOLE)
        return 0;
    if (f->mode == 2) {
        if (flush_write(f))
            return EOF;
        int r = cz_fsync(f->vf);   /* make the data durable (FAT directory entry) */
        if (r < 0) {
            set_err(f, -r);
            return EOF;
        }
    } else if (f->mode == 1) {
        if (drop_read(f))
            return EOF;
    }
    return 0;
}

int fflush(FILE *f)
{
    if (f)
        return flush_one(f);
    int ret = 0;
    for (FILE *p = open_list; p; p = p->next)
        if (p->mode == 2 && flush_one(p))
            ret = EOF;
    return ret;
}

int setvbuf(FILE *f, char *buf, int mode, size_t size)
{
    if (mode != _IOFBF && mode != _IOLBF && mode != _IONBF) {
        errno = EINVAL;
        return -1;
    }
    if (f->mode != 0 || (f->flags & CZF_CONSOLE)) {
        /* after I/O (or for the console) only the mode can change */
        f->bufmode = (f->flags & CZF_CONSOLE) ? _IONBF : mode;
        return (f->flags & CZF_CONSOLE) ? 0 : -1;
    }
    f->bufmode = mode;
    if (buf && size > CZF_UNGET + 16) {
        if (f->flags & CZF_OWNBUF)
            free(f->buf);
        f->flags &= ~CZF_OWNBUF;
        f->buf = (unsigned char *)buf;
        f->bufsize = size - CZF_UNGET;
    } else if (size && size != f->bufsize) {
        if (f->flags & CZF_OWNBUF)
            free(f->buf);
        f->flags &= ~CZF_OWNBUF;
        f->buf = NULL;
        f->bufsize = size < 64 ? 64 : size;
    }
    f->rpos = f->rend = CZF_UNGET;
    return 0;
}

void setbuf(FILE *f, char *buf)
{
    setvbuf(f, buf, buf ? _IOFBF : _IONBF, BUFSIZ);
}

/* ---- files -------------------------------------------------------------- */
int remove(const char *path)
{
    int r = cz_unlink(path);
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return 0;
}

int rename(const char *from, const char *to)
{
    int r = cz_rename(from, to);
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return 0;
}

void perror(const char *s)
{
    int e = errno;
    if (s && *s)
        fprintf(stderr, "%s: %s\n", s, strerror(e));
    else
        fprintf(stderr, "%s\n", strerror(e));
}

FILE *tmpfile(void)
{
    errno = ENOSYS;
    return NULL;
}
