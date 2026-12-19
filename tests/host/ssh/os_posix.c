/* Host (macOS/Linux) implementation of net/ssh/ssh_os.h for the test suite.
 * Cooperative scheduling is reproduced with one big lock: a thread runs core
 * code only while holding g_big and drops it inside every blocking call. */
#include "ssh_int.h"
#include "os_posix.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t g_big = PTHREAD_MUTEX_INITIALIZER;
int ssh_host_log_level = 2;

void host_lock(void) { pthread_mutex_lock(&g_big); }
void host_unlock(void) { pthread_mutex_unlock(&g_big); }

/* ---- wait queues / threads / time ------------------------------------------------ */
void ssh_wq_init(ssh_wq_t *w) { pthread_cond_init(&w->cv, NULL); }
void ssh_wq_destroy(ssh_wq_t *w) { pthread_cond_destroy(&w->cv); }

int ssh_wq_wait(ssh_wq_t *w, int timeout_ms)
{
    if (timeout_ms < 0) {
        pthread_cond_wait(&w->cv, &g_big);
        return 0;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&w->cv, &g_big, &ts) == ETIMEDOUT ? -CZ_ETIMEDOUT : 0;
}

void ssh_wq_wake(ssh_wq_t *w) { pthread_cond_broadcast(&w->cv); }

struct thr { void (*fn)(void *); void *arg; };

static void *thread_tramp(void *p)
{
    struct thr t = *(struct thr *)p;
    free(p);
    host_lock();
    t.fn(t.arg);
    host_unlock();
    return NULL;
}

int ssh_os_thread(const char *name, void (*fn)(void *), void *arg, size_t stack)
{
    (void)name;
    struct thr *t = malloc(sizeof(*t));
    if (!t)
        return -CZ_ENOMEM;
    t->fn = fn;
    t->arg = arg;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (stack)
        pthread_attr_setstacksize(&a, stack < 65536 ? 65536 : stack);
    pthread_t th;
    int r = pthread_create(&th, &a, thread_tramp, t);
    pthread_attr_destroy(&a);
    if (r) {
        free(t);
        return -CZ_ENOMEM;
    }
    return 0;
}

u64 ssh_os_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000 + (u64)ts.tv_nsec / 1000000;
}

void ssh_os_sleep_ms(u32 ms)
{
    host_unlock();
    usleep(ms * 1000);
    host_lock();
}

void ssh_os_yield(void)
{
    host_unlock();
    sched_yield();
    host_lock();
}

void ssh_os_log(int level, const char *fmt, ...)
{
    if (level > ssh_host_log_level)
        return;
    static const char *lv[] = { "E", "W", "I", "D" };
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[ssh %s] ", lv[level & 3]);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* ---- files ------------------------------------------------------------------------------- */
const char *ssh_os_dir(void)
{
    const char *d = getenv("CZSSH_DIR");
    return d && *d ? d : "./czssh";
}

int ssh_os_read_file(const char *path, char **data, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return errno == ENOENT ? -CZ_ENOENT : -CZ_EIO;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (!b) {
        fclose(f);
        return -CZ_ENOMEM;
    }
    size_t got = fread(b, 1, (size_t)n, f);
    fclose(f);
    b[got] = 0;
    *data = b;
    if (len)
        *len = got;
    return 0;
}

int ssh_os_write_file(const char *path, const void *data, size_t len, bool secret)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, secret ? 0600 : 0644);
    if (fd < 0)
        return -CZ_EIO;
    ssize_t w = write(fd, data, len);
    close(fd);
    return w == (ssize_t)len ? 0 : -CZ_EIO;
}

int ssh_os_append_file(const char *path, const void *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0)
        return -CZ_EIO;
    ssize_t w = write(fd, data, len);
    close(fd);
    return w == (ssize_t)len ? 0 : -CZ_EIO;
}

int ssh_os_mkdirs(const char *dir)
{
    char p[256];
    snprintf(p, sizeof(p), "%s", dir);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0700);
            *s = '/';
        }
    return mkdir(p, 0700) == 0 || errno == EEXIST ? 0 : -CZ_EIO;
}

/* ---- sockets -------------------------------------------------------------------------------- */
typedef struct { ssh_io_t io; int fd; } sock_io_t;

static int sock_read(ssh_io_t *io, void *buf, size_t n, int timeout_ms)
{
    int fd = ((sock_io_t *)io)->fd;
    host_unlock();
    int r;
    for (;;) {
        struct pollfd p = { fd, POLLIN, 0 };
        r = poll(&p, 1, timeout_ms);
        if (r < 0 && errno == EINTR)
            continue;
        if (r == 0)
            break;
        r = (int)recv(fd, buf, n, 0);
        if (r < 0 && errno == EINTR)
            continue;
        r = r == 0 ? -CZ_ECLOSED : r < 0 ? -CZ_ECONNRESET : r;
        break;
    }
    host_lock();
    return r;
}

static int sock_write(ssh_io_t *io, const void *buf, size_t n)
{
    int fd = ((sock_io_t *)io)->fd;
    const char *p = buf;
    size_t off = 0;
    host_unlock();
    while (off < n) {
        ssize_t w = send(fd, p + off, n - off, 0);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0) {
            host_lock();
            return -CZ_ECONNRESET;
        }
        off += (size_t)w;
    }
    host_lock();
    return (int)n;
}

static void sock_close(ssh_io_t *io)
{
    sock_io_t *s = (sock_io_t *)io;
    shutdown(s->fd, SHUT_RDWR);
    close(s->fd);
    free(s);
}

ssh_io_t *host_sock_io(int fd)
{
    sock_io_t *s = calloc(1, sizeof(*s));
    s->fd = fd;
    s->io.read = sock_read;
    s->io.write = sock_write;
    s->io.close = sock_close;
    s->io.ctx = s;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    if (getpeername(fd, (struct sockaddr *)&ss, &sl) == 0 && ss.ss_family == AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)&ss;
        char a[32];
        inet_ntop(AF_INET, &in->sin_addr, a, sizeof(a));
        snprintf(s->io.peer, sizeof(s->io.peer), "%s:%u", a, ntohs(in->sin_port));
    } else
        snprintf(s->io.peer, sizeof(s->io.peer), "fd%d", fd);
    return &s->io;
}

int ssh_os_tcp_connect(const char *host, u16 port, int timeout_ms, ssh_io_t **out)
{
    (void)timeout_ms;
    char ps[8];
    snprintf(ps, sizeof(ps), "%u", port);
    struct addrinfo hints = { 0 }, *res;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    host_unlock();
    int r = getaddrinfo(host, ps, &hints, &res);
    int fd = -1;
    if (r == 0) {
        fd = socket(res->ai_family, res->ai_socktype, 0);
        if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) < 0) {
            r = errno == ECONNREFUSED ? -CZ_ECONNREFUSED : -CZ_EHOSTUNREACH;
            close(fd);
            fd = -1;
        }
        freeaddrinfo(res);
    } else
        r = -CZ_ENOENT;
    host_lock();
    if (fd < 0)
        return r ? r : -CZ_EIO;
    *out = host_sock_io(fd);
    return 0;
}

int host_listen(u16 port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 8) < 0) {
        perror("bind/listen");
        close(fd);
        return -1;
    }
    return fd;
}

/* ---- randomness (lib/crypto/random.c is target-only) ------------------------------ */
void cz_random_bytes(void *buf, size_t len) { arc4random_buf(buf, len); }
uint32_t cz_random_u32(void) { return arc4random(); }
