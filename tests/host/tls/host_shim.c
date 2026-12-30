/* Host stand-ins for the kernel, socket and VFS calls net/tls uses: POSIX
 * sockets, files under $CZ_SD instead of /sd.  Threads are not run (the idle
 * connection thread is tested in QEMU). */
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/net.h>
#include <cz/vfs.h>

int shim_verbose, shim_connects;
i64 shim_clock_offset;

void cz_random_bytes(void *buf, size_t len) { arc4random_buf(buf, len); }
void cz__crypto_yield(void) {}
void cz_yield(void) {}
cz_thread_t *cz_thread_self(void) { static char me; return (cz_thread_t *)(void *)&me; }
int cz_away(int (*fn)(void *), void *arg, size_t stack) { (void)stack; return fn(arg); }
void cz_breathe(void) {}
bool cz_offload(void (*fn)(void *), void *arg) { fn(arg); return false; }
u64 cz_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000u + (u64)ts.tv_nsec / 1000u;
}
u64 cz_time_ms(void) { return cz_time_us() / 1000; }
i64 cz_wallclock(void) { return (i64)time(NULL) + shim_clock_offset; }
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (!shim_verbose && level >= CZ_LOG_INFO)
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%s] ", tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
void cz_mutex_lock(cz_mutex_t *m) { (void)m; }
void cz_mutex_unlock(cz_mutex_t *m) { (void)m; }
void cz_sem_post(cz_sem_t *s) { (void)s; }
int  cz_sem_wait(cz_sem_t *s, int t) { (void)s; (void)t; return 0; }
cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio)
{
    (void)name; (void)fn; (void)arg; (void)stack; (void)prio;
    static int x;
    return (cz_thread_t *)(void *)&x;
}

/* ---- sockets ---- */
struct cz_sock { int fd; };

int cz_ipaddr_from_str(const char *s, cz_ipaddr_t *out)
{
    memset(out, 0, sizeof(*out));
    if (inet_pton(AF_INET, s, &out->v4) == 1)
        out->family = 4;
    else if (inet_pton(AF_INET6, s, out->v6) == 1)
        out->family = 6;
    return out->family ? 0 : -CZ_EINVAL;
}

int cz_net_info(cz_netinfo_t *i)
{
    memset(i, 0, sizeof(*i));
    i->up = i->has_ip = true;
    i->ip = 1;
    return 0;
}

int cz_tcp_connect_ip(const cz_ipaddr_t *addr, u16 port, int timeout_ms, cz_sock_t **out)
{
    (void)timeout_ms;
    cz_ipaddr_t ip = *addr;
    int fd, r;
    fd = socket(ip.family == 6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (ip.family == 6) {
        struct sockaddr_in6 a = { .sin6_family = AF_INET6, .sin6_port = htons(port) };
        memcpy(&a.sin6_addr, ip.v6, 16);
        r = connect(fd, (struct sockaddr *)&a, sizeof(a));
    } else {
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = ip.v4 };
        r = connect(fd, (struct sockaddr *)&a, sizeof(a));
    }
    if (r < 0) {
        close(fd);
        return -CZ_ECONNREFUSED;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    shim_connects++;
    *out = malloc(sizeof(**out));
    (*out)->fd = fd;
    return 0;
}

int cz_tcp_connect(const char *host, u16 port, int timeout_ms, cz_sock_t **out)
{
    cz_ipaddr_t ip;
    if (cz_ipaddr_from_str(host, &ip) < 0) {            /* every name is this machine */
        ip.family = 4;
        ip.v4 = htonl(INADDR_LOOPBACK);
    }
    return cz_tcp_connect_ip(&ip, port, timeout_ms, out);
}

ssize_t cz_sock_read(cz_sock_t *s, void *buf, size_t n, int timeout_ms)
{
    struct pollfd p = { .fd = s->fd, .events = POLLIN };
    if (poll(&p, 1, timeout_ms) == 0)
        return 0;
    ssize_t r = read(s->fd, buf, n);
    return r > 0 ? r : r == 0 ? -CZ_ECLOSED : -CZ_ECONNRESET;
}

ssize_t cz_sock_write(cz_sock_t *s, const void *buf, size_t n)
{
    const char *p = buf;
    for (size_t d = 0; d < n;) {
        ssize_t r = write(s->fd, p + d, n - d);
        if (r <= 0)
            return -CZ_ECONNRESET;
        d += (size_t)r;
    }
    return (ssize_t)n;
}

int cz_sock_close(cz_sock_t *s) { close(s->fd); free(s); return 0; }
void cz_sock_cancel(cz_sock_t *s) { shutdown(s->fd, SHUT_RDWR); }
int cz_sock_abort(cz_sock_t *s) { return cz_sock_close(s); }
void cz_sock_set_notify(cz_sock_t *s, cz_sem_t *sem) { (void)s; (void)sem; }

/* ---- files ---- */
struct cz_file { int fd; };
struct cz_dir { DIR *d; char path[512]; };

static const char *map(const char *path, char *buf, size_t n)
{
    const char *root = getenv("CZ_SD");
    if (root && !strncmp(path, "/sd/", 4)) {
        snprintf(buf, n, "%s/%s", root, path + 4);
        return buf;
    }
    return path;
}

int cz_open(const char *path, int flags, cz_file_t **out)
{
    char b[512];
    int fd = open(map(path, b, sizeof(b)), flags & CZ_O_CREAT ? O_RDWR | O_CREAT | O_TRUNC : O_RDONLY, 0644);
    if (fd < 0)
        return -CZ_ENOENT;
    *out = malloc(sizeof(**out));
    (*out)->fd = fd;
    return 0;
}
ssize_t cz_read(cz_file_t *f, void *buf, size_t n) { return read(f->fd, buf, n); }
ssize_t cz_write(cz_file_t *f, const void *buf, size_t n) { return write(f->fd, buf, n); }
int cz_close(cz_file_t *f) { close(f->fd); free(f); return 0; }
int cz_unlink(const char *path) { char b[512]; return unlink(map(path, b, sizeof(b))) ? -CZ_ENOENT : 0; }
int cz_rename(const char *a, const char *c)
{
    char b[512], d[512];
    return rename(map(a, b, sizeof(b)), map(c, d, sizeof(d))) ? -CZ_EIO : 0;
}
int cz_stat(const char *path, cz_stat_t *st)
{
    char b[512];
    struct stat s;
    memset(st, 0, sizeof(*st));
    if (stat(map(path, b, sizeof(b)), &s))
        return -CZ_ENOENT;
    st->size = (u64)s.st_size;
    return 0;
}
int cz_read_file(const char *path, char **data, size_t *len)
{
    cz_stat_t st;
    cz_file_t *f;
    if (cz_stat(path, &st) < 0 || cz_open(path, 0, &f) < 0)
        return -CZ_ENOENT;
    *data = malloc(st.size + 1);
    ssize_t r = cz_read(f, *data, st.size);
    cz_close(f);
    *len = r < 0 ? 0 : (size_t)r;
    (*data)[*len] = 0;
    return 0;
}
int cz_path_join(char *out, size_t n, const char *cwd, const char *path)
{
    snprintf(out, n, "%s/%s", cwd, path);
    return 0;
}
int cz_opendir(const char *path, cz_dir_t **out)
{
    char b[512];
    DIR *d = opendir(map(path, b, sizeof(b)));
    if (!d)
        return -CZ_ENOENT;
    *out = calloc(1, sizeof(**out));
    (*out)->d = d;
    snprintf((*out)->path, sizeof((*out)->path), "%s", map(path, b, sizeof(b)));
    return 0;
}
int cz_readdir(cz_dir_t *d, cz_dirent_t *e)
{
    struct dirent *x;
    do
        x = readdir(d->d);
    while (x && x->d_name[0] == '.');
    if (!x)
        return 0;
    memset(e, 0, sizeof(*e));
    snprintf(e->name, sizeof(e->name), "%s", x->d_name);
    char p[1024];
    struct stat s;
    snprintf(p, sizeof(p), "%s/%s", d->path, x->d_name);
    if (stat(p, &s) == 0)
        e->size = (u64)s.st_size;
    return 1;
}
int cz_closedir(cz_dir_t *d) { closedir(d->d); free(d); return 0; }
const char *cz_os_version(void) { return "test"; }
