/* HTTP/1.1 client (GET) over TCP or TLS: redirects, Content-Length,
 * chunked bodies, Connection: close (one request per connection). */
#include <cz/kernel.h>
#include <cz/tls.h>
#include <cz/vfs.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tls_priv.h"

#define TAG "http"
#define URL_MAX     2048
#define MAX_REDIRS  5
#define LINE_MAX_   2048

extern const char *cz_os_version(void) __attribute__((weak));

static char http_err[128];

const char *cz_http_last_error(void) { return http_err; }

/* ---- URLs --------------------------------------------------------------------------- */
typedef struct {
    bool tls;
    char host[256];
    u16 port;
    const char *path;          /* points into the URL: "/..." (or "" -> "/") */
} url_t;

static int url_parse(const char *u, url_t *o)
{
    memset(o, 0, sizeof(*o));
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
    size_t hl = strcspn(u, ":/?#");
    if (!hl || hl >= sizeof(o->host))
        return -CZ_EINVAL;
    memcpy(o->host, u, hl);
    o->host[hl] = 0;
    u += hl;
    if (*u == ':') {
        char *e;
        long p = strtol(u + 1, &e, 10);
        if (p <= 0 || p > 65535 || e == u + 1)
            return -CZ_EINVAL;
        o->port = (u16)p;
        u = e;
    }
    if (*u && *u != '/' && *u != '?')
        return -CZ_EINVAL;
    o->path = u;
    return 0;
}

/* Location: absolute, scheme-relative, absolute path or relative path. */
static int url_resolve(const char *base, const char *loc, char *out, size_t n)
{
    if (!strncasecmp(loc, "http://", 7) || !strncasecmp(loc, "https://", 8)) {
        snprintf(out, n, "%s", loc);
    } else if (loc[0] == '/' && loc[1] == '/') {
        const char *c = strchr(base, ':');
        snprintf(out, n, "%.*s:%s", c ? (int)(c - base) : 5, c ? base : "https", loc);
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

/* ---- connection -------------------------------------------------------------------- */
typedef struct {
    cz_tls_t *t;
    cz_sock_t *s;
    int timeout;
    u8 buf[4096];
    size_t pos, len;
    bool eof;
} conn_t;

static int c_fill(conn_t *c)
{
    if (c->eof)
        return 0;
    c->pos = c->len = 0;
    ssize_t r;
    if (c->t) {
        r = cz_tls_read(c->t, c->buf, sizeof(c->buf), c->timeout);
        if (r == -CZ_ETIMEDOUT) {
            snprintf(http_err, sizeof(http_err), "timed out");
            return -CZ_ETIMEDOUT;
        }
    } else {
        r = cz_sock_read(c->s, c->buf, sizeof(c->buf), c->timeout);
        if (r == 0) {
            snprintf(http_err, sizeof(http_err), "timed out");
            return -CZ_ETIMEDOUT;
        }
        if (r == -CZ_ECLOSED)
            r = 0;
    }
    if (r < 0) {
        snprintf(http_err, sizeof(http_err), "%s (%d)", c->t && cz_tls_last_error()[0] ? cz_tls_last_error()
                                                                                      : "receive failed", (int)r);
        return (int)r;
    }
    if (r == 0)
        c->eof = true;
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

/* One header line without CRLF.  0, -CZ_ECLOSED at EOF, or an error. */
static int c_line(conn_t *c, char *line, size_t max)
{
    size_t o = 0;
    for (;;) {
        if (c->pos == c->len) {
            int r = c_fill(c);
            if (r < 0)
                return r;
            if (r == 0)
                return o ? 0 : -CZ_ECLOSED;
        }
        char ch = (char)c->buf[c->pos++];
        if (ch == '\n')
            break;
        if (ch != '\r' && o + 1 < max)
            line[o++] = ch;
    }
    line[o] = 0;
    return 0;
}

static int c_write(conn_t *c, const void *p, size_t n)
{
    ssize_t r = c->t ? cz_tls_write(c->t, p, n) : cz_sock_write(c->s, p, n);
    if (r >= 0 && c->t)
        r = cz_tls_flush(c->t) < 0 ? -CZ_EIO : (ssize_t)n;
    return r < 0 ? (int)r : 0;
}

static void c_close(conn_t *c)
{
    if (c->t)
        cz_tls_close(c->t);
    else if (c->s)
        cz_sock_close(c->s);
    c->t = NULL;
    c->s = NULL;
}

static int c_open(conn_t *c, const url_t *u, int flags)
{
    memset(c, 0, sizeof(*c));
    int r;
    if (u->tls) {
        r = cz_tls_connect(u->host, u->port, flags, 30000, &c->t);
        if (r < 0)
            snprintf(http_err, sizeof(http_err), "%s: %s", u->host, cz_tls_last_error());
    } else {
        r = cz_tcp_connect(u->host, u->port, 30000, &c->s);
        if (r < 0)
            snprintf(http_err, sizeof(http_err), "cannot connect to %s:%u (%d)", u->host, u->port, r);
    }
    return r;
}

/* ---- one request ------------------------------------------------------------------- */
typedef struct {
    int status;
    i64 length;
    bool chunked;
    char location[URL_MAX];
    char ctype[64];
} resp_t;

static int read_head(conn_t *c, resp_t *rs)
{
    char *line = malloc(LINE_MAX_);
    if (!line)
        return -CZ_ENOMEM;
    memset(rs, 0, sizeof(*rs));
    rs->length = -1;
    int r = c_line(c, line, LINE_MAX_);
    if (r < 0)
        goto out;
    if (strncmp(line, "HTTP/1.", 7) || strlen(line) < 12) {
        snprintf(http_err, sizeof(http_err), "not an HTTP response");
        r = -CZ_EPROTO;
        goto out;
    }
    rs->status = atoi(line + 9);
    for (;;) {
        r = c_line(c, line, LINE_MAX_);
        if (r < 0)
            goto out;
        if (!line[0])
            break;
        char *colon = strchr(line, ':');
        if (!colon)
            continue;
        *colon = 0;
        char *v = colon + 1;
        while (*v == ' ' || *v == '\t')
            v++;
        if (!strcasecmp(line, "Content-Length"))
            rs->length = strtoll(v, NULL, 10);
        else if (!strcasecmp(line, "Transfer-Encoding") && strstr(v, "chunked"))
            rs->chunked = true;
        else if (!strcasecmp(line, "Location"))
            snprintf(rs->location, sizeof(rs->location), "%s", v);
        else if (!strcasecmp(line, "Content-Type"))
            snprintf(rs->ctype, sizeof(rs->ctype), "%s", v);
    }
    r = 0;
out:
    free(line);
    return r;
}

static int deliver(cz_http_req_t *req, const void *p, size_t n, u64 *done, i64 total)
{
    if (req->on_data) {
        int r = req->on_data(req->arg, p, n);
        if (r < 0)
            return r;
    }
    *done += n;
    if (req->on_progress) {
        int r = req->on_progress(req->arg, *done, total);
        if (r < 0) {
            snprintf(http_err, sizeof(http_err), "cancelled");
            return r;
        }
    }
    return 0;
}

static i64 read_body(conn_t *c, const resp_t *rs, cz_http_req_t *req)
{
    u64 done = 0;
    u8 *buf = malloc(8192);
    if (!buf)
        return -CZ_ENOMEM;
    i64 r = 0;
    if (rs->chunked) {
        char line[64];
        for (;;) {
            int lr = c_line(c, line, sizeof(line));
            if (lr < 0) {
                r = lr == -CZ_ECLOSED ? -CZ_EPROTO : lr;
                snprintf(http_err, sizeof(http_err), "chunked body ends early");
                goto out;
            }
            u64 left = strtoull(line, NULL, 16);
            if (!left) {
                while (c_line(c, line, sizeof(line)) == 0 && line[0])
                    ;                    /* trailers */
                break;
            }
            while (left) {
                ssize_t k = c_read(c, buf, (size_t)CZ_MIN(left, (u64)8192));
                if (k <= 0) {
                    r = k < 0 ? k : -CZ_EPROTO;
                    if (!k)
                        snprintf(http_err, sizeof(http_err), "chunked body ends early");
                    goto out;
                }
                left -= (u64)k;
                if ((r = deliver(req, buf, (size_t)k, &done, -1)) < 0)
                    goto out;
            }
            if (c_line(c, line, sizeof(line)) < 0) {        /* CRLF after the data */
                r = -CZ_EPROTO;
                goto out;
            }
        }
    } else {
        u64 left = rs->length >= 0 ? (u64)rs->length : ~0ull;
        while (left) {
            ssize_t k = c_read(c, buf, (size_t)CZ_MIN(left, (u64)8192));
            if (k < 0) {
                r = k;
                goto out;
            }
            if (k == 0) {
                if (rs->length >= 0) {
                    snprintf(http_err, sizeof(http_err), "body ends after %llu of %lld bytes",
                             (unsigned long long)done, (long long)rs->length);
                    r = -CZ_EPROTO;
                    goto out;
                }
                break;
            }
            left -= (u64)k;
            if ((r = deliver(req, buf, (size_t)k, &done, rs->length)) < 0)
                goto out;
        }
    }
    r = (i64)done;
out:
    free(buf);
    return r;
}

i64 cz_http_get(const char *url, cz_http_req_t *req)
{
    http_err[0] = 0;
    req->status = 0;
    req->length = -1;
    req->content_type[0] = 0;
    if (!req->timeout_ms)
        req->timeout_ms = 15000;
    char *cur = malloc(URL_MAX), *next = malloc(URL_MAX), *head = malloc(URL_MAX + 512);
    resp_t *rs = malloc(sizeof(*rs));
    conn_t *c = malloc(sizeof(*c));
    i64 r = -CZ_ENOMEM;
    if (!cur || !next || !head || !rs || !c)
        goto out;
    snprintf(cur, URL_MAX, "%s", url);
    for (int hop = 0;; hop++) {
        url_t u;
        if (url_parse(cur, &u) < 0) {
            snprintf(http_err, sizeof(http_err), "bad URL: %.80s", cur);
            r = -CZ_EINVAL;
            goto out;
        }
        r = c_open(c, &u, req->flags);
        if (r < 0)
            goto out;
        c->timeout = req->timeout_ms;
        bool dflt = (u.tls && u.port == 443) || (!u.tls && u.port == 80);
        char hostport[272];
        snprintf(hostport, sizeof(hostport), dflt ? "%s" : "%s:%u", u.host, u.port);
        int hl = snprintf(head, URL_MAX + 512,
                          "GET %s%s HTTP/1.1\r\nHost: %s\r\nUser-Agent: CardputerOS/%s\r\nAccept: */*\r\n"
                          "Accept-Encoding: identity\r\nConnection: close\r\n%s\r\n",
                          u.path[0] == '/' ? "" : "/", u.path, hostport, cz_os_version ? cz_os_version() : "0",
                          req->headers ? req->headers : "");
        if (hl >= URL_MAX + 512) {
            snprintf(http_err, sizeof(http_err), "URL too long");
            r = -CZ_EINVAL;
            c_close(c);
            goto out;
        }
        r = c_write(c, head, (size_t)hl);
        if (r == 0)
            r = read_head(c, rs);
        if (r < 0) {
            if (!http_err[0])
                snprintf(http_err, sizeof(http_err), "request failed (%d)", (int)r);
            c_close(c);
            goto out;
        }
        req->status = rs->status;
        int st = rs->status;
        if ((st == 301 || st == 302 || st == 303 || st == 307 || st == 308) && rs->location[0]) {
            c_close(c);
            if (hop >= MAX_REDIRS) {
                snprintf(http_err, sizeof(http_err), "too many redirects");
                r = -CZ_EPROTO;
                goto out;
            }
            if (url_resolve(cur, rs->location, next, URL_MAX) < 0) {
                snprintf(http_err, sizeof(http_err), "bad redirect");
                r = -CZ_EPROTO;
                goto out;
            }
            CZ_LOGD(TAG, "%d -> %.120s", st, next);
            char *t = cur;
            cur = next;
            next = t;
            continue;
        }
        snprintf(req->final_url, sizeof(req->final_url), "%s", cur);
        snprintf(req->content_type, sizeof(req->content_type), "%s", rs->ctype);
        req->length = rs->chunked ? -1 : rs->length;
        if (st < 200 || st > 299) {
            snprintf(http_err, sizeof(http_err), "HTTP %d", st);
            c_close(c);
            r = -CZ_EPROTO;
            goto out;
        }
        r = read_body(c, rs, req);
        c_close(c);
        goto out;
    }
out:
    free(cur);
    free(next);
    free(head);
    free(rs);
    free(c);
    return r;
}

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

i64 cz_http_get_file(const char *url, const char *path, cz_http_req_t *user)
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
    i64 n = cz_http_get(url, &req);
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
