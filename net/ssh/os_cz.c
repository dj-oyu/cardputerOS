/* CardputerOS implementation of ssh_os.h: cooperative kernel threads, wait
 * queues, cz_sock_t streams and the VFS. */
#include "ssh_int.h"
#include <cz/kernel.h>
#include <cz/net.h>
#include <cz/vfs.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- wait queues / threads / time ---------------------------------------------- */
void ssh_wq_init(ssh_wq_t *w) { cz_waitq_init(w); }
void ssh_wq_destroy(ssh_wq_t *w) { (void)w; }
int  ssh_wq_wait(ssh_wq_t *w, int timeout_ms) { return cz_waitq_wait(w, timeout_ms); }
void ssh_wq_wake(ssh_wq_t *w) { cz_waitq_wake_all(w); }

int ssh_os_thread(const char *name, void (*fn)(void *), void *arg, size_t stack)
{
    return cz_thread_create(name, fn, arg, stack, CZ_PRIO_NORMAL) ? 0 : -CZ_ENOMEM;
}

u64  ssh_os_now_ms(void) { return cz_time_ms(); }
void ssh_os_sleep_ms(u32 ms) { cz_sleep_ms(ms); }
void ssh_os_yield(void) { cz_yield(); }

void ssh_os_log(int level, const char *fmt, ...)
{
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    cz_log(level, "ssh", "%s", buf);
}

/* ---- files ------------------------------------------------------------------------- */
const char *ssh_os_dir(void) { return "/sd/system/ssh"; }

int ssh_os_read_file(const char *path, char **data, size_t *len)
{
    size_t l = 0;
    int r = cz_read_file(path, data, &l);
    if (r < 0)
        return r;
    if (len)
        *len = l;
    return 0;
}

int ssh_os_write_file(const char *path, const void *data, size_t len, bool secret)
{
    (void)secret;                       /* FAT has no permissions */
    int r = cz_write_file(path, data, len);
    return r < 0 ? r : 0;
}

int ssh_os_append_file(const char *path, const void *data, size_t len)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_APPEND, &f);
    if (r < 0)
        return r;
    ssize_t w = cz_write(f, data, len);
    cz_close(f);
    return w == (ssize_t)len ? 0 : -CZ_EIO;
}

int ssh_os_mkdirs(const char *dir)
{
    char p[160];
    snprintf(p, sizeof(p), "%s", dir);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            if (strcmp(p, "/sd"))       /* mount point */
                cz_mkdir(p);
            *s = '/';
        }
    int r = cz_mkdir(p);
    return r == 0 || r == -CZ_EEXIST ? 0 : r;
}

/* ---- sockets ------------------------------------------------------------------------- */
typedef struct { ssh_io_t io; cz_sock_t *s; } sock_io_t;

static int sock_read(ssh_io_t *io, void *buf, size_t n, int timeout_ms)
{
    ssize_t r = cz_sock_read(((sock_io_t *)io)->s, buf, n, timeout_ms);
    return r > 0x7fffffff ? 0x7fffffff : (int)r;   /* 0 = timeout, <0 = closed / error */
}

static int sock_write(ssh_io_t *io, const void *buf, size_t n)
{
    ssize_t r = cz_sock_write(((sock_io_t *)io)->s, buf, n);
    return r < 0 ? (int)r : (int)n;
}

static void sock_close(ssh_io_t *io)
{
    cz_sock_close(((sock_io_t *)io)->s);
    free(io);
}

ssh_io_t *ssh_cz_sock_io(cz_sock_t *s)
{
    sock_io_t *si = calloc(1, sizeof(*si));
    if (!si)
        return NULL;
    si->s = s;
    si->io.read = sock_read;
    si->io.write = sock_write;
    si->io.close = sock_close;
    si->io.ctx = si;
    cz_ipaddr_t ip;
    u16 port;
    if (cz_sock_peer_ip(s, &ip, &port) == 0) {
        char a[CZ_IPADDR_STRLEN];
        cz_ipaddr_to_str(&ip, a);
        snprintf(si->io.peer, sizeof(si->io.peer), ip.family == 6 ? "[%s]:%u" : "%s:%u", a, port);
    }
    return &si->io;
}

int ssh_os_tcp_connect(const char *host, u16 port, int timeout_ms, ssh_io_t **out)
{
    cz_sock_t *s;
    int r = cz_tcp_connect(host, port, timeout_ms, &s);
    if (r < 0)
        return r;
    *out = ssh_cz_sock_io(s);
    if (!*out) {
        cz_sock_close(s);
        return -CZ_ENOMEM;
    }
    return 0;
}

/* ---- file system (SFTP / scp) -------------------------------------------------------- */
struct ssh_ofile { cz_file_t *f; u64 pos; };
struct ssh_odir  { cz_dir_t *d; char path[256]; };

int ssh_os_fopen(const char *path, int flags, ssh_ofile_t **out)
{
    int fl = (flags & SSH_FO_WRITE) ? ((flags & SSH_FO_READ) ? CZ_O_RDWR : CZ_O_WRONLY) : CZ_O_RDONLY;
    if (flags & SSH_FO_CREAT)
        fl |= CZ_O_CREAT;
    if (flags & SSH_FO_TRUNC)
        fl |= CZ_O_TRUNC;
    if (flags & SSH_FO_EXCL)
        fl |= CZ_O_EXCL;
    if (flags & SSH_FO_APPEND)
        fl |= CZ_O_APPEND;
    cz_stat_t st;
    if (cz_stat(path, &st) == 0 && st.is_dir)
        return -CZ_EISDIR;
    ssh_ofile_t *o = calloc(1, sizeof(*o));
    if (!o)
        return -CZ_ENOMEM;
    int r = cz_open(path, fl, &o->f);
    if (r < 0) {
        free(o);
        return r;
    }
    *out = o;
    return 0;
}

static int seek_to(ssh_ofile_t *o, u64 off)
{
    if (o->pos == off)
        return 0;
    i64 p = cz_seek(o->f, (i64)off, CZ_SEEK_SET);
    if (p < 0)
        return (int)p;
    o->pos = (u64)p;
    return o->pos == off ? 0 : -CZ_EIO;
}

int ssh_os_fread(ssh_ofile_t *o, u64 off, void *buf, size_t n)
{
    i64 sz = cz_fsize(o->f);
    if (sz >= 0 && off >= (u64)sz)
        return 0;
    int r = seek_to(o, off);
    if (r < 0)
        return r;
    ssize_t g = cz_read(o->f, buf, n);
    if (g < 0)
        return (int)g;
    o->pos += (u64)g;
    return (int)g;
}

int ssh_os_fwrite(ssh_ofile_t *o, u64 off, const void *buf, size_t n)
{
    i64 sz = cz_fsize(o->f);
    if (sz >= 0 && off > (u64)sz) {             /* FAT has no holes: extend with zeros */
        static const u8 zero[512];
        int r = seek_to(o, (u64)sz);
        while (r == 0 && o->pos < off) {
            size_t k = (size_t)CZ_MIN((u64)sizeof(zero), off - o->pos);
            ssize_t w = cz_write(o->f, zero, k);
            if (w != (ssize_t)k)
                return w < 0 ? (int)w : -CZ_ENOSPC;
            o->pos += k;
        }
        if (r < 0)
            return r;
    }
    int r = seek_to(o, off);
    if (r < 0)
        return r;
    ssize_t w = cz_write(o->f, buf, n);
    if (w < 0)
        return (int)w;
    o->pos += (u64)w;
    return w == (ssize_t)n ? (int)n : -CZ_ENOSPC;
}

int ssh_os_ftruncate(ssh_ofile_t *o, u64 size)
{
    o->pos = (u64)-1;               /* position unknown afterwards */
    return cz_ftruncate(o->f, size);
}

int ssh_os_fsync(ssh_ofile_t *o) { return cz_fsync(o->f); }

int ssh_os_fstat(ssh_ofile_t *o, ssh_fattr_t *a)
{
    i64 sz = cz_fsize(o->f);
    if (sz < 0)
        return (int)sz;
    memset(a, 0, sizeof(*a));
    a->size = (u64)sz;
    return 0;
}

int ssh_os_fclose(ssh_ofile_t *o)
{
    int r = cz_close(o->f);
    free(o);
    return r;
}

int ssh_os_stat(const char *path, ssh_fattr_t *a)
{
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0) {
        if (!strcmp(path, "/")) {           /* the VFS root (mount points) */
            memset(a, 0, sizeof(*a));
            a->is_dir = true;
            return 0;
        }
        return r;
    }
    a->size = st.size;
    a->mtime = st.mtime;
    a->is_dir = st.is_dir;
    return 0;
}

int ssh_os_opendir(const char *path, ssh_odir_t **out)
{
    ssh_odir_t *d = calloc(1, sizeof(*d));
    if (!d)
        return -CZ_ENOMEM;
    int r = cz_opendir(path, &d->d);
    if (r < 0) {
        free(d);
        return r;
    }
    snprintf(d->path, sizeof(d->path), "%s", path);
    *out = d;
    return 0;
}

int ssh_os_readdir(ssh_odir_t *d, char *name, size_t len, ssh_fattr_t *a)
{
    cz_dirent_t *e = malloc(sizeof(*e));
    if (!e)
        return -CZ_ENOMEM;
    int r = cz_readdir(d->d, e);
    if (r == 1) {
        snprintf(name, len, "%s", e->name);
        memset(a, 0, sizeof(*a));
        a->is_dir = e->is_dir;
        a->size = e->size;
        char p[512];                        /* the directory entry has no time: stat it */
        snprintf(p, sizeof(p), "%s%s%s", d->path, d->path[strlen(d->path) - 1] == '/' ? "" : "/", e->name);
        cz_stat_t st;
        if (cz_stat(p, &st) == 0)
            a->mtime = st.mtime;
    }
    free(e);
    return r;
}

void ssh_os_closedir(ssh_odir_t *d)
{
    cz_closedir(d->d);
    free(d);
}

int ssh_os_mkdir(const char *path) { return cz_mkdir(path); }

int ssh_os_remove(const char *path)
{
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0)
        return r;
    return st.is_dir ? -CZ_EISDIR : cz_unlink(path);
}

int ssh_os_rmdir(const char *path)
{
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0)
        return r;
    return !st.is_dir ? -CZ_ENOTDIR : cz_unlink(path);
}

int ssh_os_rename(const char *from, const char *to)
{
    cz_stat_t st;
    if (cz_stat(to, &st) == 0)
        return -CZ_EEXIST;
    return cz_rename(from, to);
}

int ssh_os_set_mtime(const char *path, i64 mtime)
{
    (void)path;
    (void)mtime;
    return -CZ_ENOSYS;
}

int ssh_os_statfs(const char *path, u64 *total, u64 *avail) { return cz_statfs(path, total, avail); }
