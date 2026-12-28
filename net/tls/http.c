/* HTTP/1.1 client over TCP or TLS: any method, request bodies, redirects,
 * Content-Length and chunked bodies, gzip / deflate, kept connections.
 *
 * Kept connections: after a response that was read to its end the connection
 * goes into a small pool.  There is no timer: a thread that exists only while
 * the pool is not empty sleeps on the sockets' notify semaphore and closes a
 * connection when its server does (or sends anything unasked); entries older
 * than IDLE_MAX_MS are closed by the next request.  An idle connection costs
 * memory (~45 KiB with TLS) but no wakeups.
 *
 * Everything from the server is limited: the head (lines, number, total), the
 * number of redirects and of interim responses, and the framing is strict
 * (request smuggling and response splitting live on lenient parsers). */
#include <cz/kernel.h>
#include <cz/crypto.h>
#include <cz/tls.h>
#include <cz/vfs.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "inflate.h"
#include "tls_priv.h"

#define TAG "http"
#define URL_MAX      2048
#define MAX_REDIRS   5
#define LINE_MAX_    2048
#define LONG_LINE    8192             /* with CZ_HTTP_STEP: a cookie may have 4 KiB */
#define HEAD_MAX     (64 * 1024)      /* response headers in total */
#define POOL_MAX     4
#define IDLE_MAX_MS  30000            /* servers usually drop an idle connection after 5 s to 2 min */
#define DRAIN_MAX    (16 * 1024)      /* read the rest of a body we do not want, to keep the connection */
#define CONNECT_MS   30000

extern const char *cz_os_version(void) __attribute__((weak));

static char http_err[128];

const char *cz_http_last_error(void) { return http_err; }

/* Sets the error text; returns code. */
static int CZ_PRINTF(2, 3) fail(int code, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(http_err, sizeof(http_err), fmt, ap);
    va_end(ap);
    return code;
}

/* ---- URLs --------------------------------------------------------------------------- */
typedef struct {
    bool tls;
    bool v6;                   /* host is an IPv6 literal (without its brackets) */
    char host[256];
    u16 port;
    const char *path;          /* points into the URL: "/...", "?..." or "" */
} url_t;

static int url_parse(const char *u, url_t *o)
{
    memset(o, 0, sizeof(*o));
    for (const char *p = u; *p; p++)
        if ((u8)*p < 0x20 || *p == 0x7f)
            return -CZ_EINVAL;           /* a line break would end the request line */
    if (!strncasecmp(u, "https://", 8)) {
        o->tls = true;
        u += 8;
        o->port = 443;
    } else if (!strncasecmp(u, "http://", 7)) {
        u += 7;
        o->port = 80;
    } else {
        return -CZ_EINVAL;
    }
    const char *end = u + strcspn(u, "/?#"), *h = u, *he;
    if (memchr(u, '@', (size_t)(end - u)))
        return -CZ_EINVAL;               /* user names in URLs: use an Authorization header */
    if (*u == '[') {
        o->v6 = true;
        h = u + 1;
        he = memchr(h, ']', (size_t)(end - h));
        if (!he)
            return -CZ_EINVAL;
        u = he + 1;
    } else {
        he = memchr(u, ':', (size_t)(end - u));
        u = he = he ? he : end;
    }
    size_t hl = (size_t)(he - h);
    if (!hl || hl >= sizeof(o->host))
        return -CZ_EINVAL;
    for (size_t i = 0; i < hl; i++) {
        if (h[i] == ' ' || h[i] == '"' || h[i] == '\\')
            return -CZ_EINVAL;
        o->host[i] = (char)tolower((u8)h[i]);
    }
    if (u < end) {
        if (*u++ != ':')
            return -CZ_EINVAL;
        u32 p = 0;
        if (u < end)                     /* "host:" is the default port */
            o->port = 0;
        for (; u < end; u++) {
            if (!isdigit((u8)*u) || (p = p * 10 + (u32)(*u - '0')) > 65535)
                return -CZ_EINVAL;
            o->port = (u16)p;
        }
        if (!o->port)
            return -CZ_EINVAL;
    }
    o->path = end;
    return 0;
}

static bool same_origin(const url_t *a, const url_t *b)
{
    return a->tls == b->tls && a->port == b->port && !strcmp(a->host, b->host);
}

/* Location: absolute, scheme-relative, absolute path or relative path. */
static int url_resolve(const char *base, const char *loc, char *out, size_t n)
{
    if (!strncasecmp(loc, "http://", 7) || !strncasecmp(loc, "https://", 8)) {
        snprintf(out, n, "%s", loc);
    } else if (loc[0] == '/' && loc[1] == '/') {
        const char *c = strchr(base, ':');
        snprintf(out, n, "%.*s:%s", c ? (int)(c - base) : 5, c ? base : "https", loc);
    } else if (loc[strcspn(loc, ":/?#")] == ':') {
        return -CZ_EINVAL;               /* another scheme */
    } else {
        url_t b;
        if (url_parse(base, &b) < 0)
            return -CZ_EINVAL;
        size_t origin = (size_t)(b.path - base);
        if (loc[0] == '/') {
            snprintf(out, n, "%.*s%s", (int)origin, base, loc);
        } else {
            const char *q = b.path + strcspn(b.path, "?#");
            const char *slash = q;
            while (slash > b.path && slash[-1] != '/')
                slash--;
            int dir = (int)(slash - base);
            if (slash == b.path)
                snprintf(out, n, "%.*s/%s", dir, base, loc);
            else
                snprintf(out, n, "%.*s%s", dir, base, loc);
        }
    }
    return strlen(out) + 1 < n ? 0 : -CZ_EINVAL;
}

int cz_http_resolve(const char *base, const char *location, char *out, size_t n)
{
    url_t *u = malloc(sizeof(*u));           /* 270 bytes of a small stack */
    int r = !u ? -CZ_ENOMEM : url_resolve(base, location, out, n);
    r = r < 0 ? r : url_parse(out, u);
    free(u);
    return r;
}

/* ---- connection -------------------------------------------------------------------- */
typedef struct {
    cz_tls_t *t;
    cz_sock_t *s;
    int timeout;
    u8 buf[4096];
    size_t pos, len;
    bool eof;
    bool reused, answered;     /* from the pool; the server sent something for this request */
    /* what it is connected to */
    bool tls;
    char host[256];
    u16 port;
    int flags;
    u32 net_ip;                /* our address then */
    u64 idle_since;
} conn_t;

/* ---- stopped by another thread: cz_http_cancel() ---- */
#ifndef CZ_USER_LIB
typedef struct going {
    struct going *next;
    cz_thread_t *thread;
    conn_t *c;                 /* while it is used */
    bool stop;
} going_t;
static going_t *going;

static void going_on(going_t *g) { *g = (going_t){ .next = going, .thread = cz_thread_self() }, going = g; }
static void going_off(going_t *g)
{
    for (going_t **p = &going; *p; p = &(*p)->next)
        if (*p == g) {
            *p = g->next;
            break;
        }
}
static bool going_with(going_t *g, conn_t *c) { g->c = g->stop ? NULL : c; return !g->stop; }
static void going_without(const conn_t *c)
{
    for (going_t *g = going; g; g = g->next)
        if (g->c == c)
            g->c = NULL;
}

void cz_http_cancel(cz_thread_t *t)
{
    for (going_t *g = going; g; g = g->next)
        if (g->thread == t) {
            g->stop = true;
            if (g->c)
                cz_sock_cancel(g->c->t ? tls_sock(g->c->t) : g->c->s);
        }
}
#else
typedef struct { bool stop; } going_t;
static void going_on(going_t *g) { g->stop = false; }
static void going_off(going_t *g) { (void)g; }
static bool going_with(going_t *g, conn_t *c) { (void)g; (void)c; return true; }
static void going_without(const conn_t *c) { (void)c; }
#endif

static int c_fill(conn_t *c)
{
    if (c->eof)
        return 0;
    c->pos = c->len = 0;
    ssize_t r;
    if (c->t) {
        r = cz_tls_read(c->t, c->buf, sizeof(c->buf), c->timeout);
        if (r == -CZ_ETIMEDOUT)
            return fail(-CZ_ETIMEDOUT, "timed out");
    } else {
        r = cz_sock_read(c->s, c->buf, sizeof(c->buf), c->timeout);
        if (r == 0)
            return fail(-CZ_ETIMEDOUT, "timed out");
        if (r == -CZ_ECLOSED)
            r = 0;
    }
    if (r < 0)
        return fail((int)r, "%s (%d)", c->t && cz_tls_last_error()[0] ? cz_tls_last_error() : "receive failed",
                    (int)r);
    if (r == 0)
        c->eof = true;
    else
        c->answered = true;
    c->len = (size_t)r;
    return (int)r;
}

static ssize_t c_read(conn_t *c, void *buf, size_t n)
{
    if (c->pos == c->len) {
        int r = c_fill(c);
        if (r <= 0)
            return r;
    }
    size_t k = CZ_MIN(n, c->len - c->pos);
    memcpy(buf, c->buf + c->pos, k);
    c->pos += k;
    return (ssize_t)k;
}

/* One line without CRLF, cut at max.  Its full length, -CZ_ECLOSED at EOF, or an error. */
static int c_line(conn_t *c, char *line, size_t max)
{
    size_t o = 0, full = 0;
    for (;;) {
        if (c->pos == c->len) {
            int r = c_fill(c);
            if (r < 0)
                return r;
            if (r == 0)
                return -CZ_ECLOSED;
        }
        char ch = (char)c->buf[c->pos++];
        if (ch == '\n')
            break;
        if (++full > HEAD_MAX)
            return fail(-CZ_EPROTO, "response headers too large");
        if (o + 1 < max)
            line[o++] = ch;
    }
    if (o && line[o - 1] == '\r') {
        o--;
        full--;
    }
    line[o] = 0;
    return (int)full;
}

static int c_write(conn_t *c, const void *p, size_t n)
{
    if (!n)
        return 0;
    ssize_t r = c->t ? cz_tls_write(c->t, p, n) : cz_sock_write(c->s, p, n);
    return r < 0 ? (int)r : r == 0 ? -CZ_EIO : 0;
}

static void c_free(conn_t *c)
{
    if (!c)
        return;
    going_without(c);
    if (c->t)
        cz_tls_close(c->t);
    else if (c->s)
        cz_sock_close(c->s);
    cz_secure_zero(c->buf, sizeof(c->buf));
    free(c);
}

static int c_open(conn_t **out, const url_t *u, int flags, int timeout)
{
    conn_t *c = calloc(1, sizeof(*c));
    int r;
    if (!c)
        return fail(-CZ_ENOMEM, "out of memory");
    if (u->tls) {
        r = cz_tls_connect(u->host, u->port, flags, CONNECT_MS, &c->t);
        if (r < 0)
            fail(r, "%s: %s", u->host, cz_tls_last_error());
    } else {
        r = cz_tcp_connect(u->host, u->port, CONNECT_MS, &c->s);
        if (r < 0)
            fail(r, "cannot connect to %s:%u (%d)", u->host, u->port, r);
    }
    if (r < 0) {
        free(c);
        return r;
    }
    c->tls = u->tls;
    memcpy(c->host, u->host, sizeof(c->host));
    c->port = u->port;
    c->flags = flags;
    c->timeout = timeout;
    *out = c;
    return 0;
}

/* ---- kept connections ----------------------------------------------------------------- */
#ifndef CZ_USER_LIB
static conn_t *pool[POOL_MAX];
static cz_sem_t pool_sem;                 /* something happened on an idle socket, or the pool shrank */
static bool pool_thread;

static cz_sock_t *c_sock(conn_t *c) { return c->t ? tls_sock(c->t) : c->s; }

static u32 our_ip(void)
{
    cz_netinfo_t ni;
    return cz_net_info(&ni) == 0 && ni.has_ip ? ni.ip : 0;
}

/* Nothing arrived and nobody closed it.  Any byte means the end: servers have nothing to say
 * between two requests but "timeout" and "goodbye". */
static bool c_quiet(conn_t *c)
{
    u8 b;
    return (!c->t || tls_idle(c->t)) && cz_sock_read(c_sock(c), &b, 1, 0) == 0;
}

static conn_t *pool_remove(int i)
{
    conn_t *c = pool[i];
    pool[i] = NULL;
    cz_sock_set_notify(c_sock(c), NULL);
    cz_sem_post(&pool_sem);                /* the thread ends with the last one */
    return c;
}

static void pool_main(void *arg)
{
    (void)arg;
    for (;;) {
        bool any = false;
        for (int i = 0; i < POOL_MAX; i++) {
            if (pool[i] && !c_quiet(pool[i]))
                c_free(pool_remove(i));
            any |= pool[i] != NULL;
        }
        if (!any) {
            /* closing blocks, so a slot may have been filled behind us */
            for (int i = 0; i < POOL_MAX; i++)
                any |= pool[i] != NULL;
            if (!any)
                break;
        }
        cz_sem_wait(&pool_sem, -1);
    }
    pool_thread = false;
}

static conn_t *pool_take(const url_t *u, int flags)
{
    u32 ip = our_ip();
    for (int i = 0; i < POOL_MAX; i++) {
        conn_t *c = pool[i];
        if (!c)
            continue;
        if (cz_time_ms() - c->idle_since > IDLE_MAX_MS || c->net_ip != ip) {
            c_free(pool_remove(i));
            continue;
        }
        if (c->tls != u->tls || c->port != u->port || c->flags != flags || strcmp(c->host, u->host))
            continue;
        pool_remove(i);
        if (c_quiet(c)) {
            c->reused = true;
            c->answered = false;
            return c;
        }
        c_free(c);
    }
    return NULL;
}

static void pool_put(conn_t *c)
{
    going_without(c);
    if (c->eof || c->pos != c->len || !c_quiet(c)) {
        c_free(c);
        return;
    }
    c->idle_since = cz_time_ms();
    c->net_ip = our_ip();
    int slot = 0;
    for (int i = 0; i < POOL_MAX; i++) {
        if (!pool[i]) {
            slot = i;
            break;
        }
        if (pool[i]->idle_since < pool[slot]->idle_since)
            slot = i;
    }
    conn_t *old = pool[slot] ? pool_remove(slot) : NULL;
    pool[slot] = c;
    cz_sock_set_notify(c_sock(c), &pool_sem);
    if (!pool_thread) {
        pool_thread = cz_thread_create("http-idle", pool_main, NULL, 0, CZ_PRIO_LOW) != NULL;
        if (!pool_thread)
            c_free(pool_remove(slot));
    }
    c_free(old);
}

void http_pool_flush(void)
{
    for (int i = 0; i < POOL_MAX; i++)
        if (pool[i])
            c_free(pool_remove(i));
}
#else   /* in an ELF app (lib/libcz): a connection per request, no pool thread */
static conn_t *pool_take(const url_t *u, int flags) { return NULL; }
static void pool_put(conn_t *c) { c_free(c); }
void http_pool_flush(void) {}
#endif
void cz_http_close_idle(void) { http_pool_flush(); }

/* ---- response head --------------------------------------------------------------------- */
typedef struct {
    int status;
    i64 length;                /* -1 = not given */
    bool chunked, keep;
    enum { CODE_NONE, CODE_GZIP, CODE_DEFLATE, CODE_OTHER } coding;
    char location[URL_MAX];
    bool location_cut;
    char ctype[64];
    char *raw;                 /* the lines, if wanted */
    size_t rawlen;
} resp_t;

/* Is tok in the comma separated list?  *others: is anything else in it. */
static bool list_has(const char *v, const char *tok, bool *others)
{
    bool found = false;
    size_t tl = strlen(tok);
    while (*v) {
        v += strspn(v, " \t,");
        size_t n = strcspn(v, " \t,;");
        if (n == tl && !strncasecmp(v, tok, n))
            found = true;
        else if (n && others)
            *others = true;
        v += strcspn(v, ",");
    }
    return found;
}

static int parse_header(resp_t *rs, const char *name, const char *v, bool cut)
{
    if (!strcasecmp(name, "Content-Length")) {
        i64 n = 0;
        const char *p = v;
        for (; isdigit((u8)*p); p++)
            if ((n = n * 10 + (*p - '0')) > (i64)1 << 50)
                return fail(-CZ_EPROTO, "bad Content-Length");
        if (p == v || *p || (rs->length >= 0 && rs->length != n))
            return fail(-CZ_EPROTO, "bad Content-Length");
        rs->length = n;
    } else if (!strcasecmp(name, "Transfer-Encoding")) {
        bool others = false;
        if (rs->chunked || !list_has(v, "chunked", &others) || others)
            return fail(-CZ_EPROTO, "unsupported transfer encoding: %.40s", v);
        rs->chunked = true;
    } else if (!strcasecmp(name, "Connection")) {
        if (list_has(v, "close", NULL))
            rs->keep = false;
        else if (list_has(v, "keep-alive", NULL))
            rs->keep = true;
    } else if (!strcasecmp(name, "Content-Encoding")) {
        if (!*v || !strcasecmp(v, "identity"))
            return 0;
        rs->coding = rs->coding != CODE_NONE ? CODE_OTHER
                     : !strcasecmp(v, "gzip") || !strcasecmp(v, "x-gzip") ? CODE_GZIP
                     : !strcasecmp(v, "deflate") ? CODE_DEFLATE : CODE_OTHER;
    } else if (!strcasecmp(name, "Location")) {
        rs->location_cut = cut;
        snprintf(rs->location, sizeof(rs->location), "%s", v);
    } else if (!strcasecmp(name, "Content-Type")) {
        snprintf(rs->ctype, sizeof(rs->ctype), "%s", v);
    }
    return 0;
}

static int read_head(conn_t *c, resp_t *rs, bool want_raw, size_t line_max)
{
    char *line = malloc(line_max);
    int r = -CZ_ENOMEM;
    if (!line)
        goto out;
    for (int interim = 0;; interim++) {
        free(rs->raw);
        memset(rs, 0, sizeof(*rs));
        rs->length = -1;
        r = c_line(c, line, line_max);
        if (r < 0)
            goto out;
        if (strncmp(line, "HTTP/1.", 7) || !isdigit((u8)line[7]) || line[8] != ' ' || !isdigit((u8)line[9]) ||
            !isdigit((u8)line[10]) || !isdigit((u8)line[11]) || (line[12] && line[12] != ' ') || line[9] == '0') {
            r = fail(-CZ_EPROTO, "not an HTTP response");
            goto out;
        }
        rs->status = atoi(line + 9);
        rs->keep = line[7] != '0';
        size_t total = 0;
        for (;;) {
            r = c_line(c, line, line_max);
            if (r < 0)
                goto out;
            if (!r)
                break;
            total += (size_t)r + 2;
            if (total > HEAD_MAX) {
                r = fail(-CZ_EPROTO, "response headers too large");
                goto out;
            }
            size_t ll = strlen(line);
            if (want_raw) {
                char *q = realloc(rs->raw, rs->rawlen + ll + 3);
                if (!q) {
                    r = -CZ_ENOMEM;
                    goto out;
                }
                rs->raw = q;
                memcpy(q + rs->rawlen, line, ll);
                memcpy(q + rs->rawlen + ll, "\r\n", 3);
                rs->rawlen += ll + 2;
            }
            char *colon = strchr(line, ':');
            if (line[0] == ' ' || line[0] == '\t' || !colon || colon == line)
                continue;                /* folded lines and noise */
            char *v = colon + 1, *e = line + ll;
            *colon = 0;
            while (*v == ' ' || *v == '\t')
                v++;
            while (e > v && (e[-1] == ' ' || e[-1] == '\t'))
                *--e = 0;
            if ((r = parse_header(rs, line, v, (size_t)r != ll)) < 0)
                goto out;
        }
        if (rs->status >= 200)
            break;
        if (rs->status == 101 || interim >= 10) {      /* 100 Continue, 103 Early Hints: the real one follows */
            r = fail(-CZ_EPROTO, "unexpected HTTP %d", rs->status);
            goto out;
        }
    }
    if (rs->chunked && rs->length >= 0) {   /* RFC 9112 6.3: chunked counts, and do not trust the connection */
        rs->length = -1;
        rs->keep = false;
    }
    r = 0;
out:
    free(line);
    return r;
}

/* ---- response body ------------------------------------------------------------------------ */
typedef struct {
    conn_t *c;
    enum { BODY_NONE, BODY_LENGTH, BODY_CHUNKED, BODY_EOF } mode;
    u64 left;                  /* of the body, of the chunk */
    bool in_chunk, end;
    u64 got;
    i64 length;
} body_t;

static int chunk_error(body_t *b, int r)
{
    if (r == -CZ_ECLOSED || r == 0)
        return fail(-CZ_EPROTO, "chunked body ends early");
    (void)b;
    return r;
}

/* The transfer coding removed: > 0, 0 = complete, < 0 = error. */
static ssize_t body_read(body_t *b, void *buf, size_t n)
{
    char line[256];
    int r;
    if (b->end || !n)
        return 0;
    if (b->mode == BODY_CHUNKED && !b->left) {
        if (b->in_chunk) {                           /* the CRLF after the data */
            if ((r = c_line(b->c, line, sizeof(line))) != 0)
                return r < 0 ? chunk_error(b, r) : fail(-CZ_EPROTO, "bad chunked body");
            b->in_chunk = false;
        }
        if ((r = c_line(b->c, line, sizeof(line))) < 0)
            return chunk_error(b, r);
        int d = 0;
        for (; isxdigit((u8)line[d]); d++) {
            if (d >= 15)
                return fail(-CZ_EPROTO, "bad chunked body");
            char ch = line[d];
            b->left = b->left << 4 | (u64)(ch <= '9' ? ch - '0' : (ch | 0x20) - 'a' + 10);
        }
        if (!d || (line[d] && line[d] != ';' && line[d] != ' ' && line[d] != '\t'))
            return fail(-CZ_EPROTO, "bad chunked body");
        if (!b->left) {
            int total = 0;                           /* trailers */
            while ((r = c_line(b->c, line, sizeof(line))) > 0)
                if ((total += r) > HEAD_MAX)
                    return fail(-CZ_EPROTO, "bad chunked body");
            if (r < 0)
                return chunk_error(b, r);
            b->end = true;
            return 0;
        }
        b->in_chunk = true;
    }
    if (b->mode != BODY_EOF)
        n = (size_t)CZ_MIN((u64)n, b->left);
    ssize_t k = c_read(b->c, buf, n);
    if (k < 0)
        return k;
    if (!k) {
        if (b->mode == BODY_CHUNKED)
            return chunk_error(b, 0);
        if (b->mode == BODY_LENGTH)
            return fail(-CZ_EPROTO, "body ends after %llu of %lld bytes", (unsigned long long)b->got,
                        (long long)b->length);
        b->end = true;
        return 0;
    }
    b->got += (u64)k;
    if (b->mode != BODY_EOF) {
        b->left -= (u64)k;
        b->end = b->mode == BODY_LENGTH && !b->left;
    }
    return k;
}

static void body_init(body_t *b, conn_t *c, const resp_t *rs, bool head)
{
    memset(b, 0, sizeof(*b));
    b->c = c;
    b->length = rs->length;
    if (head || rs->status == 204 || rs->status == 304) {
        b->mode = BODY_NONE;
        b->end = true;
    } else if (rs->chunked) {
        b->mode = BODY_CHUNKED;
    } else if (rs->length >= 0) {
        b->mode = BODY_LENGTH;
        b->left = (u64)rs->length;
        b->end = !b->left;
    } else {
        b->mode = BODY_EOF;
    }
}

typedef struct {
    cz_http_req_t *req;
    body_t *b;
    u64 done, max;
    i64 total;
} sink_t;

static int deliver(void *arg, const u8 *p, size_t n)
{
    sink_t *s = arg;
    cz_http_req_t *req = s->req;
    if (s->max && s->done + n > s->max)
        return fail(-CZ_ENOSPC, "response larger than %llu bytes", (unsigned long long)s->max);
    if (req->on_data) {
        int r = req->on_data(req->arg, p, n);
        if (r < 0)
            return r;
    }
    s->done += n;
    if (req->on_progress) {
        int r = req->on_progress(req->arg, s->done, s->total);
        if (r < 0)
            return fail(r, "cancelled");
    }
    return 0;
}

static ssize_t inflate_rd(void *arg, u8 *buf, size_t n) { return body_read(((sink_t *)arg)->b, buf, n); }

static int inflate_wr(void *arg, const u8 *p, size_t n)
{
    cz_yield();
    return deliver(arg, p, n);
}

static i64 receive(body_t *b, const resp_t *rs, cz_http_req_t *req, const cz_http_opts_t *o, bool decode)
{
    sink_t s = { .req = req, .b = b, .max = o->max_body, .total = decode ? -1 : req->length };
    int r = 0;
    if (b->end)
        return 0;
    if (decode) {
        inflate_io_t io = { inflate_rd, inflate_wr, &s };
        const char *why;
        r = inflate_run(rs->coding == CODE_GZIP ? INFLATE_GZIP : INFLATE_DEFLATE, &io, &why);
        if (r < 0 && b->end && !b->got)
            r = 0;                       /* nothing at all, labelled as compressed */
        else if (why)
            fail(r, "%s", why);
        else if (r == -CZ_ENOMEM)
            fail(r, "out of memory");
        return r < 0 ? r : (i64)s.done;
    }
    u8 *buf = malloc(8192);
    if (!buf)
        return fail(-CZ_ENOMEM, "out of memory");
    ssize_t k;
    while ((k = body_read(b, buf, 8192)) > 0)
        if ((r = deliver(&s, buf, (size_t)k)) < 0)
            break;
    free(buf);
    return k < 0 ? k : r < 0 ? r : (i64)s.done;
}

/* The end of an exchange: keep the connection if it is at a clean point (or nearly). */
static void finish(conn_t *c, body_t *b, bool keep)
{
    if (keep && b->mode != BODY_EOF && !b->end && (b->mode == BODY_CHUNKED || b->left <= DRAIN_MAX)) {
        u8 tmp[512];
        size_t n = 0;
        ssize_t k;
        c->timeout = 1000;
        while (n < DRAIN_MAX && (k = body_read(b, tmp, sizeof(tmp))) > 0)
            n += (size_t)k;
    }
    if (keep && b->end && b->mode != BODY_EOF)
        pool_put(c);
    else
        c_free(c);
}

/* ---- request --------------------------------------------------------------------------------- */
typedef struct {
    char *p;
    size_t n, cap;
    bool bad;
} text_t;

static void put(text_t *t, const char *p, size_t n)
{
    if (t->bad)
        return;
    if (t->n + n + 1 > t->cap) {
        size_t cap = CZ_MAX(t->cap * 2, t->n + n + 1024);
        char *q = realloc(t->p, cap);
        if (!q) {
            t->bad = true;
            return;
        }
        t->p = q;
        t->cap = cap;
    }
    memcpy(t->p + t->n, p, n);
    t->n += n;
    t->p[t->n] = 0;
}

static void puts_(text_t *t, const char *s) { put(t, s, strlen(s)); }

/* The path and query, without the fragment; what may not be in a request line is escaped. */
static void put_target(text_t *t, const char *path)
{
    if (*path != '/')
        puts_(t, "/");
    for (; *path && *path != '#'; path++) {
        u8 ch = (u8)*path;
        if (ch > ' ' && ch < 0x7f && ch != '"' && ch != '<' && ch != '>') {
            put(t, path, 1);
        } else {
            char e[4];
            snprintf(e, sizeof(e), "%%%02X", ch);
            put(t, e, 3);
        }
    }
}

/* The next line "Name: value" of the caller's headers: false at the end. */
static bool next_header(const char **p, const char **line, size_t *len, size_t *namelen)
{
    while (**p) {
        *line = *p;
        size_t n = strcspn(*p, "\r\n");
        *p += n;
        *p += strspn(*p, "\r\n");
        *namelen = strcspn(*line, ":");
        if (*namelen && *namelen < n) {
            *len = n;
            return true;
        }
    }
    return false;
}

static bool name_in(const char *name, size_t n, const char *const *list)
{
    for (; *list; list++)
        if (strlen(*list) == n && !strncasecmp(name, *list, n))
            return true;
    return false;
}

static bool user_has(const cz_http_req_t *req, const char *name)
{
    const char *p = req->headers ? req->headers : "", *l;
    const char *const list[] = { name, NULL };
    size_t n, nl;
    while (next_header(&p, &l, &n, &nl))
        if (name_in(l, nl, list))
            return true;
    return false;
}

/* What is sent: changes along the redirects. */
typedef struct {
    char method[24];
    bool body;                 /* send the caller's body */
    bool foreign;              /* we left the origin the caller named */
} what_t;

static bool idempotent(const char *m)
{
    static const char *const list[] = { "GET", "HEAD", "PUT", "DELETE", "OPTIONS", "TRACE", NULL };
    for (int i = 0; list[i]; i++)
        if (!strcmp(m, list[i]))
            return true;
    return false;
}

static int build_head(text_t *h, const url_t *u, const cz_http_req_t *req, const cz_http_opts_t *o,
                      const what_t *w, i64 bodylen)
{
    static const char *const ours[] = { "Content-Length", "Transfer-Encoding", "Connection", "Expect", NULL };
    static const char *const secret[] = { "Authorization", "Proxy-Authorization", "Cookie", "Cookie2", "Host", NULL };
    static const char *const entity[] = { "Content-Type", "Content-Encoding", "Content-Language", "Content-Location",
                                          NULL };
    char line[352];
    h->n = 0;
    puts_(h, w->method);
    puts_(h, " ");
    put_target(h, u->path);
    puts_(h, " HTTP/1.1\r\n");
    if (w->foreign || !user_has(req, "Host")) {
        bool dflt = u->port == (u->tls ? 443 : 80);
        int hl = (int)strcspn(u->host, u->v6 ? "%" : "");      /* the zone means nothing to the server */
        snprintf(line, sizeof(line), dflt ? "Host: %s%.*s%s\r\n" : "Host: %s%.*s%s:%u\r\n", u->v6 ? "[" : "",
                 u->v6 ? hl : (int)strlen(u->host), u->host, u->v6 ? "]" : "", u->port);
        puts_(h, line);
    }
    if (!user_has(req, "User-Agent")) {
        snprintf(line, sizeof(line), "User-Agent: CardputerOS/%s\r\n", cz_os_version ? cz_os_version() : "0");
        puts_(h, line);
    }
    if (!user_has(req, "Accept"))
        puts_(h, "Accept: */*\r\n");
    if (!user_has(req, "Accept-Encoding"))
        puts_(h, o->opts & CZ_HTTP_COMPRESSED ? "Accept-Encoding: gzip, deflate\r\n" : "Accept-Encoding: identity\r\n");
    puts_(h, o->opts & CZ_HTTP_NO_KEEPALIVE ? "Connection: close\r\n" : "Connection: keep-alive\r\n");
    if (w->body) {
        if (!user_has(req, "Content-Type")) {
            const char *ty = o->body_type ? o->body_type : "application/octet-stream";
            puts_(h, *ty ? "Content-Type: " : "");
            put(h, ty, strcspn(ty, "\r\n"));
            puts_(h, *ty ? "\r\n" : "");
        }
        if (bodylen < 0) {
            puts_(h, "Transfer-Encoding: chunked\r\n");
        } else {
            snprintf(line, sizeof(line), "Content-Length: %lld\r\n", (long long)bodylen);
            puts_(h, line);
        }
    } else if (!strcmp(w->method, "POST") || !strcmp(w->method, "PUT") || !strcmp(w->method, "PATCH")) {
        puts_(h, "Content-Length: 0\r\n");
    }
    const char *p = req->headers ? req->headers : "", *l;
    size_t n, nl;
    while (next_header(&p, &l, &n, &nl)) {
        if (name_in(l, nl, ours) || (w->foreign && name_in(l, nl, secret)) || (!w->body && name_in(l, nl, entity)))
            continue;
        put(h, l, n);
        puts_(h, "\r\n");
    }
    puts_(h, "\r\n");
    return h->bad ? fail(-CZ_ENOMEM, "out of memory") : 0;
}

/* Send the caller's body.  *local: the error is the caller's (its file, its callback), not
 * the connection's. */
static int send_body(conn_t *c, const cz_http_opts_t *o, i64 total, cz_file_t *f, bool *local)
{
    enum { CHUNK = 8192 };
    u8 *buf = NULL;
    u64 done = 0;
    int r = 0;
    *local = true;
    if (!o->body && !(buf = malloc(CHUNK + 16)))
        return fail(-CZ_ENOMEM, "out of memory");
    while (total < 0 || done < (u64)total) {
        size_t n = total < 0 ? CHUNK : (size_t)CZ_MIN((u64)total - done, (u64)CHUNK);
        const u8 *p;
        if (o->body) {
            p = (const u8 *)o->body + done;
        } else {
            ssize_t k = f ? cz_read(f, buf + 8, n) : o->body_read(o->body_arg, buf + 8, n);
            if (k < 0 || (size_t)k > n || (k == 0 && total >= 0)) {
                r = fail(k < 0 ? (int)k : -CZ_EIO, k < 0 ? "cannot read the request body (%d)"
                                                         : "the request body is shorter than announced", (int)k);
                goto out;
            }
            n = (size_t)k;
            p = buf + 8;
        }
        if (total < 0) {                 /* "1f40\r\n" data "\r\n"; the last one is empty */
            char len[8];
            int hl = snprintf(len, sizeof(len), "%x\r\n", (unsigned)n);
            memcpy(buf + 8 - hl, len, (size_t)hl);
            memcpy(buf + 8 + n, "\r\n", 2);
            *local = false;
            r = c_write(c, buf + 8 - hl, (size_t)hl + n + 2);
        } else {
            *local = false;
            r = c_write(c, p, n);
        }
        if (r < 0)
            goto out;
        *local = true;
        done += n;
        if (n && o->on_sent && (r = o->on_sent(o->body_arg, done, total)) < 0) {
            fail(r, "cancelled");
            goto out;
        }
        if (!n)
            break;
        cz_yield();
    }
    r = 0;
out:
    free(buf);
    return r;
}

/* Send the request and read the head of the response.  *again: a kept connection was dead. */
static int exchange(conn_t *c, const text_t *h, const cz_http_opts_t *o, const what_t *w, i64 bodylen,
                    resp_t *rs, bool *again)
{
    bool local = false;
    *again = false;
    int r = c_write(c, h->p, h->n);
    if (r == 0 && w->body) {
        cz_file_t *f = NULL;
        if (o->body_file && (r = cz_open(o->body_file, CZ_O_RDONLY, &f)) < 0)
            return fail(r, "cannot open %s (%d)", o->body_file, r);
        r = send_body(c, o, bodylen, f, &local);
        if (f)
            cz_close(f);
        if (r < 0 && local)
            return r;
    }
    if (r == 0 && c->t)
        r = cz_tls_flush(c->t);
    int wr = r;
    if (wr < 0)                          /* a server that refuses a body answers and closes */
        c->timeout = 2000;
    if (wr == 0 || (w->body && !c->reused))
        r = read_head(c, rs, o->opts & CZ_HTTP_HEADERS, o->opts & CZ_HTTP_STEP ? LONG_LINE : LINE_MAX_);
    if (r == 0) {
        rs->keep &= wr == 0;
        return 0;
    }
    if (r == -CZ_ENOMEM)
        return fail(r, "out of memory");
    *again = c->reused && !c->answered;
    if (wr < 0)
        return fail(wr, "send failed (%d)", wr);
    if (r == -CZ_ECLOSED)
        return fail(-CZ_EPROTO, c->answered ? "the response ends early" : "the server closed the connection");
    if (!http_err[0])
        fail(r, "request failed (%d)", r);
    return r;
}

static int body_setup(const cz_http_opts_t *o, bool first, i64 *len)
{
    if (o->body) {
        *len = (i64)o->body_len;
    } else if (o->body_file) {
        cz_stat_t st;
        int r = cz_stat(o->body_file, &st);
        if (r < 0)
            return fail(r, "cannot open %s (%d)", o->body_file, r);
        *len = (i64)st.size;
    } else {
        *len = o->body_size < 0 ? -1 : o->body_size;
        if (!first) {
            int r = o->body_rewind ? o->body_rewind(o->body_arg) : -CZ_EPROTO;
            if (r < 0)
                return fail(r, "the request body cannot be sent twice");
        }
    }
    return 0;
}

static bool token_ok(const char *m)
{
    if (!*m)
        return false;
    for (; *m; m++)
        if (!isalnum((u8)*m) && !strchr("!#$%&'*+-.^_`|~", *m))
            return false;
    return true;
}

i64 cz_http_request(const char *url, cz_http_req_t *req, cz_http_opts_t *opt)
{
    cz_http_opts_t none = { 0 }, *o = opt ? opt : &none;
    http_err[0] = 0;
    req->status = 0;
    req->length = -1;
    req->content_type[0] = 0;
    o->resp_headers = NULL;
    o->reused = o->as_get = false;
    if (!req->timeout_ms)
        req->timeout_ms = 15000;
    what_t w = { .body = o->body || o->body_file || o->body_read };
    const char *m = o->method ? o->method : w.body ? "POST" : "GET";
    if (!token_ok(m) || strlen(m) >= sizeof(w.method) || !strcmp(m, "CONNECT"))
        return fail(-CZ_EINVAL, "bad method");
    strcpy(w.method, m);
    char *cur = malloc(URL_MAX), *next = malloc(URL_MAX);
    resp_t *rs = calloc(1, sizeof(*rs));
    url_t *u = calloc(1, sizeof(*u)), *nu = calloc(1, sizeof(*nu));
    text_t h = { 0 };
    conn_t *c = NULL;
    i64 r = -CZ_ENOMEM;
    going_t self;
    going_on(&self);
    if (!cur || !next || !rs || !u || !nu) {
        fail(0, "out of memory");
        goto out;
    }
    snprintf(cur, URL_MAX, "%s", url);
    if (strlen(url) >= URL_MAX || url_parse(cur, u) < 0) {
        r = fail(-CZ_EINVAL, "bad URL: %.80s", url);
        goto out;
    }
    bool body_sent = false;
    for (int hop = 0;; hop++) {
        i64 bodylen = 0;
        bool fresh = o->opts & CZ_HTTP_NO_KEEPALIVE, again;
        do {
            again = false;
            if (w.body && (r = body_setup(o, !body_sent, &bodylen)) < 0)
                goto out;
            if ((r = build_head(&h, u, req, o, &w, bodylen)) < 0)
                goto out;
            c = fresh ? NULL : pool_take(u, req->flags);
            if (!c && (r = c_open(&c, u, req->flags, req->timeout_ms)) < 0)
                goto out;
            c->timeout = req->timeout_ms;
            o->reused = c->reused;
            body_sent |= w.body;
            http_err[0] = 0;
            r = going_with(&self, c) ? exchange(c, &h, o, &w, bodylen, rs, &again) : fail(-CZ_ECANCELED, "cancelled");
            if (r < 0) {
                c_free(c);
                c = NULL;
                again = again && !fresh && !self.stop && idempotent(w.method);
                if (!again)
                    goto out;
                CZ_LOGD(TAG, "%s: the kept connection was dead", u->host);
                fresh = true;
            }
        } while (again);
        int st = req->status = rs->status;
        bool head = !strcmp(w.method, "HEAD");
        body_t b;
        body_init(&b, c, rs, head);
        bool keep = rs->keep && !(o->opts & CZ_HTTP_NO_KEEPALIVE);
        bool leads_on = (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) && rs->location[0];
        if (leads_on && !(o->opts & (CZ_HTTP_NO_REDIRECT | CZ_HTTP_STEP))) {
            finish(c, &b, keep);
            c = NULL;
            if (hop >= MAX_REDIRS) {
                r = fail(-CZ_EPROTO, "too many redirects");
                goto out;
            }
            if (rs->location_cut || url_resolve(cur, rs->location, next, URL_MAX) < 0 || url_parse(next, nu) < 0) {
                r = fail(-CZ_EPROTO, "bad redirect");
                goto out;
            }
            CZ_LOGD(TAG, "%d -> %.120s", st, next);
            if (!head && (st == 303 || (st <= 302 && !strcmp(w.method, "POST")))) {
                strcpy(w.method, "GET");
                o->as_get = true;
                w.body = false;
            }
            w.foreign |= !same_origin(u, nu);
            char *t = cur;
            cur = next;
            next = t;
            url_t *tu = u;
            u = nu;
            nu = tu;
            continue;
        }
        snprintf(req->final_url, sizeof(req->final_url), "%s", cur);
        snprintf(req->content_type, sizeof(req->content_type), "%s", rs->ctype);
        req->length = rs->length;
        if (o->opts & CZ_HTTP_HEADERS) {
            o->resp_headers = rs->raw ? rs->raw : calloc(1, 1);
            rs->raw = NULL;
        }
        if (leads_on && (o->opts & CZ_HTTP_STEP)) {
            finish(c, &b, keep);
            c = NULL;
            r = 0;
            goto out;
        }
        if ((st < 200 || st > 299) && !(o->opts & CZ_HTTP_ERROR_BODY)) {
            finish(c, &b, keep);
            c = NULL;
            r = fail(-CZ_EPROTO, "HTTP %d", st);
            goto out;
        }
        bool decode = (o->opts & CZ_HTTP_COMPRESSED) && !user_has(req, "Accept-Encoding") && rs->coding != CODE_NONE;
        if (decode && !b.end && rs->coding == CODE_OTHER) {
            r = fail(-CZ_EPROTO, "unsupported content encoding");
            goto out;
        }
        r = receive(&b, rs, req, o, decode);
        finish(c, &b, keep && r >= 0);
        c = NULL;
        goto out;
    }
out:
    c_free(c);
    going_off(&self);
    free(cur);
    free(next);
    if (h.p)
        cz_secure_zero(h.p, h.cap);      /* Authorization lines */
    free(h.p);
    if (rs)
        free(rs->raw);
    free(rs);
    free(u);
    free(nu);
    return r;
}

i64 cz_http_get(const char *url, cz_http_req_t *req) { return cz_http_request(url, req, NULL); }

/* ---- convenience ------------------------------------------------------------------ */
typedef struct {
    char *buf;
    size_t len, max;
} membuf_t;

static int mem_data(void *arg, const void *p, size_t n)
{
    membuf_t *m = arg;
    if (m->len + n > m->max) {
        snprintf(http_err, sizeof(http_err), "response larger than %u bytes", (unsigned)m->max);
        return -CZ_ENOSPC;
    }
    char *nb = realloc(m->buf, m->len + n + 1);
    if (!nb)
        return -CZ_ENOMEM;
    m->buf = nb;
    memcpy(m->buf + m->len, p, n);
    m->len += n;
    m->buf[m->len] = 0;
    return 0;
}

i64 cz_http_get_buf(const char *url, int flags, size_t max, char **out)
{
    membuf_t m = { .buf = calloc(1, 1), .max = max };
    if (!m.buf)
        return -CZ_ENOMEM;
    cz_http_req_t req = { .flags = flags, .on_data = mem_data, .arg = &m };
    i64 r = cz_http_get(url, &req);
    if (r < 0) {
        free(m.buf);
        *out = NULL;
        return r;
    }
    *out = m.buf;
    return (i64)m.len;
}

typedef struct {
    cz_file_t *f;
    cz_http_req_t *user;
} filectx_t;

static int file_data(void *arg, const void *p, size_t n)
{
    filectx_t *fc = arg;
    ssize_t w = cz_write(fc->f, p, n);
    if (w != (ssize_t)n) {
        snprintf(http_err, sizeof(http_err), "write failed (%d)", (int)w);
        return w < 0 ? (int)w : -CZ_ENOSPC;
    }
    if (fc->user && fc->user->on_data)
        return fc->user->on_data(fc->user->arg, p, n);
    return 0;
}

static int file_progress(void *arg, u64 done, i64 total)
{
    filectx_t *fc = arg;
    if (fc->user && fc->user->on_progress)
        return fc->user->on_progress(fc->user->arg, done, total);
    return 0;
}

i64 cz_http_request_file(const char *url, const char *path, cz_http_req_t *user, cz_http_opts_t *o)
{
    char part[CZ_PATH_MAX];
    snprintf(part, sizeof(part), "%s.part", path);
    filectx_t fc = { .user = user };
    int r = cz_open(part, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &fc.f);
    if (r < 0) {
        snprintf(http_err, sizeof(http_err), "cannot create %s (%d)", part, r);
        return r;
    }
    cz_http_req_t req = { 0 };
    if (user)
        req = *user;
    req.on_data = file_data;
    req.on_progress = file_progress;
    req.arg = &fc;
    i64 n = cz_http_request(url, &req, o);
    int cr = cz_close(fc.f);
    if (user) {
        user->status = req.status;
        user->length = req.length;
        memcpy(user->content_type, req.content_type, sizeof(user->content_type));
        memcpy(user->final_url, req.final_url, sizeof(user->final_url));
    }
    if (n >= 0 && cr < 0)
        n = cr;
    if (n < 0) {
        cz_unlink(part);
        return n;
    }
    cz_unlink(path);
    r = cz_rename(part, path);
    if (r < 0) {
        snprintf(http_err, sizeof(http_err), "cannot rename to %s (%d)", path, r);
        return r;
    }
    return n;
}

i64 cz_http_get_file(const char *url, const char *path, cz_http_req_t *user)
{
    return cz_http_request_file(url, path, user, NULL);
}
