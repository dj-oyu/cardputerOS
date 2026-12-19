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
    u32 ip;
    u16 port;
    if (cz_sock_peer(s, &ip, &port) == 0) {
        char a[16];
        cz_ip_to_str(ip, a);
        snprintf(si->io.peer, sizeof(si->io.peer), "%s:%u", a, port);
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
