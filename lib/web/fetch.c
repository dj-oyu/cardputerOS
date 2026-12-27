/* Addresses and their contents: http(s) over net/tls, file:///sd/..., and the
 * start page web:start. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tls.h>
#include <cz/vfs.h>
#include <cz/vfont.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "web.h"

static const char start_page[] =
    "<!doctype html><title>Web</title><style>body{font:13px sans-serif;margin:10px;background:#f6f7fb;color:#223}"
    "h1{font-size:18px;margin:2px 0 6px}b{color:#36c}li{margin:2px 0}ul{padding-left:18px;margin:4px 0}</style>"
    "<h1>Web</h1>Press <b>G</b> and type an address."
    "<ul><li><b>Left / Right</b> choose a link, <b>Enter</b> opens it</ul>"
    "<ul><li><b>Up / Down</b>, <b>Space</b> scroll<li><b>Esc</b> goes back, <b>R</b> loads again"
    "<li><b>I</b> loads the pictures of a page</ul>"
    "Settings: <b>web.scripts</b>, <b>web.memory_mb</b>.";

static bool starts(const char *s, const char *with) { return !strncasecmp(s, with, strlen(with)); }

bool web_allowed(const char *from, const char *url)
{
    bool http = starts(url, "http://"), https = starts(url, "https://");
    if (!from || starts(from, "file:") || starts(from, "web:"))
        return http || https || starts(url, "file:///sd/") || starts(url, "web:");
    return http || https;                  /* a site does not get at the card */
}

void web_url_of_text(const char *text, char *url, size_t n)
{
    while (*text == ' ')
        text++;
    const char *scheme = "";
    if (*text == '/')
        scheme = "file://";
    else if (!strstr(text, "://") && !starts(text, "web:")) {
        size_t host = strcspn(text, "/:?#");
        /* an address by number is at home and has no certificate */
        scheme = strspn(text, "0123456789.") == host || *text == '[' || starts(text, "localhost") ? "http://" : "https://";
    }
    snprintf(url, n, "%s%s", scheme, text);
    for (size_t l = strlen(url); l && url[l - 1] == ' ';)
        url[--l] = 0;
}

typedef struct {
    web_res_t *r;
    size_t cap, max;
    const volatile bool *cancel;
} sink_t;

static int on_progress(void *arg, u64 done, i64 total)
{
    (void)done; (void)total;
    return *((sink_t *)arg)->cancel ? -CZ_ECANCELED : 0;
}

static int on_data(void *arg, const void *data, size_t len)
{
    sink_t *s = arg;
    if (*s->cancel)
        return -CZ_ECANCELED;
    if (len > s->max - s->r->len)
        return -CZ_ENOSPC;
    if (s->r->len + len > s->cap) {
        size_t cap = CZ_MIN(s->max, CZ_MAX(s->cap * 2, s->r->len + len + 16384));
        u8 *p = cz_realloc(s->r->data, cap);
        if (!p)
            return -CZ_ENOMEM;
        s->r->data = p;
        s->cap = cap;
    }
    memcpy(s->r->data + s->r->len, data, len);
    s->r->len += len;
    return 0;
}

static int hex(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* file:///sd/a%20b?q#f -> /sd/a b; false for a path that leaves the card */
static bool file_path(const char *url, char *path, size_t n)
{
    size_t o = 0;
    for (const char *p = url + strlen("file://"); *p && *p != '?' && *p != '#'; p++) {
        int c = (u8)*p, a, b;
        if (c == '%' && (a = hex(p[1])) >= 0 && (b = hex(p[2])) >= 0) {
            c = a * 16 + b;
            p += 2;
        }
        if (!c || o + 1 >= n)
            return false;
        path[o++] = (char)c;
    }
    path[o] = 0;
    /* settings.ini holds passwords; a page has no business there */
    return !strncmp(path, "/sd/", 4) && !strstr(path, "/.") && !strstr(path, "//") && !starts(path, "/sd/system/");
}

static int read_file(const char *path, size_t max, web_res_t *r)
{
    cz_stat_t st;
    int rc = cz_stat(path, &st);
    if (rc < 0)
        return rc;
    if (st.is_dir)
        return -CZ_EISDIR;
    if (st.size > max)
        return -CZ_ENOSPC;
    char *data = NULL;
    rc = cz_read_file(path, &data, &r->len);
    r->data = (u8 *)data;
    return rc < 0 ? rc : 0;
}

static const char *ext_type(const char *path)
{
    static const char *const t[][2] = {
        { ".html", "text/html" }, { ".htm", "text/html" }, { ".xhtml", "text/html" }, { ".png", "image/png" },
        { ".jpg", "image/jpeg" }, { ".jpeg", "image/jpeg" }, { ".gif", "image/gif" }, { ".webp", "image/webp" },
        { ".bmp", "image/bmp" }, { ".ico", "image/x-icon" } };
    const char *dot = strrchr(path, '.');
    for (size_t i = 0; dot && i < CZ_ARRAY_SIZE(t); i++)
        if (!strcasecmp(dot, t[i][0]))
            return t[i][1];
    return "text/plain";
}

/* len bytes of text for HTML into a new buffer between two strings */
static int wrap(web_res_t *r, const char *head, const void *text, size_t len, const char *tail)
{
    const u8 *s = text;
    size_t n = strlen(head) + strlen(tail), o = strlen(head);
    for (size_t i = 0; i < len; i++)
        n += s[i] == '<' || s[i] == '&' || s[i] == '"' ? 5 : 1;
    u8 *out = cz_malloc(n + 1);
    if (!out)
        return -CZ_ENOMEM;
    memcpy(out, head, o);
    for (size_t i = 0; i < len; i++) {
        const char *e = s[i] == '<' ? "&#60;" : s[i] == '&' ? "&#38;" : s[i] == '"' ? "&#34;" : NULL;
        if (e) {
            memcpy(out + o, e, 5);
            o += 5;
        } else {
            out[o++] = s[i];
        }
    }
    memcpy(out + o, tail, strlen(tail));
    r->len = o + strlen(tail);
    cz_free(r->data);
    r->data = out;
    return 0;
}

/* Everything that is no HTML gets some around it. */
static int as_page(web_res_t *r, const char *type, char *err, size_t errn)
{
    if (!type[0] || starts(type, "text/html") || starts(type, "application/xhtml"))
        return 0;
    if (starts(type, "image/") && !starts(type, "image/svg")) {
        r->picture = true;
        return wrap(r, "<body style='margin:0;background:#222'><img style='display:block;max-width:100%' src=\"",
                    r->url, strlen(r->url), "\">");
    }
    if (starts(type, "text/") || strstr(type, "json") || strstr(type, "xml") || strstr(type, "javascript"))
        return wrap(r, "<!doctype html><body style='margin:6px'><pre style='margin:0;font-size:11px;white-space:pre-wrap;"
                    "overflow-wrap:anywhere'>\n", r->data, r->len, "</pre>");
    snprintf(err, errn, "Cannot show %.40s.", type);
    return -CZ_ENOSYS;
}

/* scheme://host:port */
static size_t origin(const char *url)
{
    const char *h = strstr(url, "://");
    return h ? (size_t)(h - url) + 3 + strcspn(h + 3, "/?#") : 0;
}

static bool same_origin(const char *a, const char *b)
{
    size_t n = origin(a);
    return n && n == origin(b) && !strncasecmp(a, b, n);
}

bool web_same_site(const char *a, const char *b) { return starts(a, "http") && same_origin(a, b); }

/* Does the site let pages of `from` read this answer?  No cookies are ever sent, so "*" is enough. */
static bool shared_with(const char *from, const char *headers)
{
    static const char name[] = "Access-Control-Allow-Origin:";
    for (const char *l = headers; l && *l; l = strchr(l, '\n'), l += l != NULL) {
        if (strncasecmp(l, name, sizeof name - 1))
            continue;
        l += sizeof name - 1;
        l += strspn(l, " \t");
        size_t n = strcspn(l, " \t\r\n");
        return (n == 1 && *l == '*') || (n == origin(from) && starts(from, "http") && !strncasecmp(l, from, n));
    }
    return false;
}

int web_fetch(const char *url, int kind, const char *from, const volatile bool *cancel, web_res_t *r,
              char *err, size_t errn)
{
    static const size_t max_of[] = { 2u << 20, 1u << 20, 4u << 20, 24u << 20, 2u << 20, 2u << 20, 2u << 20 };
    memset(r, 0, sizeof *r);
    err[0] = 0;
    char type[64] = "";
    int rc;
    if (kind == WEB_LOAD_FONT) {
        char path[96];
        if (!url[0] && cz_vfont_cjk_path(path, sizeof path) && read_file(path, max_of[kind], r) == 0)
            return 0;            /* the one on the card, for Japanese */
        r->data = web_font(!url[0] ? WEB_FONT_JAPANESE : !strcmp(url, "bold") ? WEB_FONT_LATIN_BOLD : WEB_FONT_LATIN, &r->len);
        return r->data ? 0 : -CZ_ENOMEM;
    }
    if (!web_allowed(from, url) || (kind != WEB_LOAD_PAGE && from && starts(from, "https:") && !starts(url, "https:"))) {
        snprintf(err, errn, "This address cannot be opened here.");
        return -CZ_EPERM;
    }
    snprintf(r->url, sizeof r->url, "%s", url);
    r->url[strcspn(r->url, "#")] = 0;
    if (starts(url, "web:")) {
        r->data = (u8 *)strdup(start_page);
        r->len = strlen(start_page);
        return r->data ? 0 : -CZ_ENOMEM;
    }
    if (starts(url, "file:")) {
        char path[256];
        rc = file_path(url, path, sizeof path) ? read_file(path, max_of[kind], r) : -CZ_EPERM;
        if (rc < 0)
            snprintf(err, errn, "%s", rc == -CZ_ENOENT ? "No such file." : rc == -CZ_ENOSPC ? "The file is too large." : strerror(-rc));
        else
            snprintf(type, sizeof type, "%s", ext_type(path));
    } else {
        /* what a script can look into: the other site has to agree, and it has to be what it is taken for */
        bool cors = from && (kind == WEB_LOAD_MODULE || kind == WEB_LOAD_JSON);
        char ask[300];
        snprintf(ask, sizeof ask, "Accept: */*\r\n");
        if (cors && !same_origin(from, url))
            snprintf(ask, sizeof ask, "Accept: */*\r\nOrigin: %.*s\r\n", starts(from, "http") ? (int)CZ_MIN(origin(from), 260) : 4,
                     starts(from, "http") ? from : "null");
        sink_t s = { .r = r, .max = max_of[kind], .cancel = cancel };
        cz_http_req_t q = { .timeout_ms = 12000, .on_data = on_data, .on_progress = on_progress, .arg = &s,
                            .headers = kind == WEB_LOAD_PAGE ? "Accept: text/html,application/xhtml+xml,text/plain;q=0.8,image/*;q=0.5\r\n"
                                     : kind == WEB_LOAD_SHEET ? "Accept: text/css\r\n"
                                     : kind >= WEB_LOAD_SCRIPT ? ask
                                     : "Accept: image/png,image/jpeg,image/webp,image/gif\r\n" };
        cz_http_opts_t o = { .opts = CZ_HTTP_COMPRESSED | (cors ? CZ_HTTP_HEADERS : 0) | (kind == WEB_LOAD_PAGE ? CZ_HTTP_ERROR_BODY : 0), .max_body = max_of[kind] };
        i64 n = *cancel ? -CZ_ECANCELED : cz_http_request(r->url, &q, &o);
        rc = n < 0 ? (int)n : 0;
        r->status = q.status;
        if (cors && !rc) {
            bool json = kind == WEB_LOAD_JSON;
            if ((!same_origin(from, url) || !same_origin(from, q.final_url)) && !shared_with(from, o.resp_headers)) {
                snprintf(err, errn, "The other site does not share it (CORS).");
                rc = -CZ_EPERM;
            } else if (!strcasestr(q.content_type, json ? "json" : "javascript") && (json || !strcasestr(q.content_type, "ecmascript"))) {
                snprintf(err, errn, "It is sent as %.40s.", q.content_type[0] ? q.content_type : "nothing known");
                rc = -CZ_EPROTO;
            }
        }
        cz_free(o.resp_headers);
        if (rc == -CZ_ECANCELED || *cancel)
            snprintf(err, errn, "Stopped.");
        else if (rc == -CZ_ENOSPC)
            snprintf(err, errn, "The page is too large.");
        else if (rc < 0 && !err[0])
            snprintf(err, errn, "%s", cz_http_last_error());
        if (*cancel && !rc)
            rc = -CZ_ECANCELED;
        /* final_url is cut at 255 characters: then relative links go by what was asked for */
        if (q.final_url[0] && strlen(q.final_url) < sizeof q.final_url - 1)
            snprintf(r->url, sizeof r->url, "%s", q.final_url);
        r->url[strcspn(r->url, "#")] = 0;
        snprintf(type, sizeof type, "%s", q.content_type);
        const char *cs = strcasestr(type, "charset=");
        if (cs) {
            cs += 8 + (cs[8] == '"');
            snprintf(r->charset, sizeof r->charset, "%.*s", (int)strcspn(cs, "\"; "), cs);
        }
        if (!rc && kind == WEB_LOAD_PAGE && !r->len && r->status >= 400) {
            snprintf(err, errn, "HTTP %d", r->status);
            rc = -CZ_EPROTO;
        }
    }
    if (!rc && kind == WEB_LOAD_PAGE)
        rc = as_page(r, type, err, errn);
    if (rc < 0) {
        cz_free(r->data);
        r->data = NULL;
        r->len = 0;
        if (!err[0])
            snprintf(err, errn, "%s", strerror(-rc));
    }
    return rc;
}

/* ---- fetch() ---- */
static bool listed(const char *const *list, const char *name, size_t n)
{
    for (; *list; list++)
        if (strlen(*list) == n && !strncasecmp(*list, name, n))
            return true;
    return false;
}

/* May a page send these?  *own: some that only its own site gets (another one had to be asked first). */
static bool may_send(const char *h, bool *own)
{
    static const char *const free_ones[] = { "accept", "accept-language", "content-language", NULL };
    static const char *const never[] = {
        "accept-charset", "accept-encoding", "access-control-request-headers", "access-control-request-method", "connection",
        "content-length", "cookie", "cookie2", "date", "dnt", "expect", "host", "keep-alive", "origin", "referer", "set-cookie",
        "te", "trailer", "transfer-encoding", "upgrade", "via", "user-agent", NULL };
    while (*h) {
        size_t n = strcspn(h, ":\r\n"), l = strcspn(h, "\r\n");
        if (!n || h[n] != ':' || strncmp(h + l, "\r\n", 2) || listed(never, h, n) || starts(h, "proxy-") || starts(h, "sec-"))
            return false;
        for (size_t i = 0; i < l; i++)
            if ((u8)h[i] < 0x20 || (u8)h[i] == 0x7f || (i < n && !strchr("!#$%&'*+-.^_`|~", h[i]) && !((h[i] | 32) >= 'a' && (h[i] | 32) <= 'z') &&
                                                        !(h[i] >= '0' && h[i] <= '9')))
                return false;
        *own |= !listed(free_ones, h, n) || l - n > 130;
        h += l + 2;
    }
    return true;
}

/* Is `name` one of the comma-separated names in a header line of the answer? */
static bool exposed(const char *headers, const char *name, size_t n)
{
    static const char expose[] = "Access-Control-Expose-Headers:";
    for (const char *l = headers; l && *l; l = strchr(l, '\n'), l += l != NULL) {
        if (strncasecmp(l, expose, sizeof expose - 1))
            continue;
        for (l += sizeof expose - 1; *l && *l != '\r' && *l != '\n';) {
            l += strspn(l, " \t,");
            size_t w = strcspn(l, " \t,\r\n");
            if ((w == n && !strncasecmp(l, name, n)) || (w == 1 && *l == '*'))
                return true;
            l += w;
        }
    }
    return false;
}

int web_fetch_data(const char *url, const char *headers, int flags, const char *from, const volatile bool *cancel,
                   web_res_t *r, char **answer, char *err, size_t errn)
{
    static const char *const shown[] = { "cache-control", "content-language", "content-length", "content-type", "expires",
                                         "last-modified", "pragma", NULL };
    static const char *const hidden[] = { "set-cookie", "set-cookie2", "content-encoding", "transfer-encoding", NULL };
    enum { MAX = 4 << 20 };
    memset(r, 0, sizeof *r);
    *answer = NULL;
    bool http = starts(url, "http://") || starts(url, "https://"), same = same_origin(from, url), own = false;
    if (!http || (starts(from, "https:") && !starts(url, "https:"))) {
        snprintf(err, errn, "This address cannot be opened here.");
        return -CZ_EPERM;
    }
    if (!may_send(headers, &own) || (own && !same)) {
        snprintf(err, errn, "These headers cannot be sent there.");
        return -CZ_EPERM;
    }
    if (!same && (flags & WEB_DATA_SAME_ORIGIN)) {
        snprintf(err, errn, "It is of another site.");
        return -CZ_EPERM;
    }
    snprintf(r->url, sizeof r->url, "%s", url);
    r->url[strcspn(r->url, "#")] = 0;
    size_t n = strlen(headers) + 320;
    char *ask = cz_malloc(n);
    if (!ask)
        return -CZ_ENOMEM;
    bool site = starts(from, "http"), accept = !strncasecmp(headers, "accept:", 7) || strcasestr(headers, "\naccept:");
    snprintf(ask, n, "%s%s", accept ? "" : "Accept: */*\r\n", headers);
    if (!same)
        snprintf(ask + strlen(ask), n - strlen(ask), "Origin: %.*s\r\n", site ? (int)CZ_MIN(origin(from), 260) : 4, site ? from : "null");
    sink_t s = { .r = r, .max = MAX, .cancel = cancel };
    cz_http_req_t q = { .timeout_ms = 12000, .on_data = on_data, .on_progress = on_progress, .arg = &s, .headers = ask };
    /* headers of the page's own do not follow to wherever the site leads */
    bool stay = own || (flags & WEB_DATA_NO_REDIRECT);
    cz_http_opts_t o = { .opts = CZ_HTTP_COMPRESSED | CZ_HTTP_HEADERS | CZ_HTTP_ERROR_BODY | (stay ? CZ_HTTP_NO_REDIRECT : 0),
                         .method = flags & WEB_DATA_HEAD ? "HEAD" : NULL, .max_body = MAX };
    err[0] = 0;
    i64 got = *cancel ? -CZ_ECANCELED : cz_http_request(r->url, &q, &o);
    int rc = got < 0 ? (int)got : *cancel ? -CZ_ECANCELED : 0;
    r->status = q.status;
    bool there = same && (!q.final_url[0] || same_origin(from, q.final_url));
    if (rc) {
        snprintf(err, errn, "%s", rc == -CZ_ECANCELED ? "Stopped." : rc == -CZ_ENOSPC ? "The answer is too large." : cz_http_last_error());
    } else if (stay && q.status >= 300 && q.status < 400 && q.status != 304) {
        snprintf(err, errn, "It leads elsewhere.");
        rc = -CZ_EPERM;
    } else if (!there && ((flags & WEB_DATA_SAME_ORIGIN) || !shared_with(from, o.resp_headers))) {
        snprintf(err, errn, "The other site does not share it (CORS).");
        rc = -CZ_EPERM;
    }
    if (q.final_url[0] && strlen(q.final_url) < sizeof q.final_url - 1)
        snprintf(r->url, sizeof r->url, "%s", q.final_url);
    r->url[strcspn(r->url, "#")] = 0;
    const char *h = o.resp_headers ? o.resp_headers : "";
    size_t cap = strlen(h) + strlen(r->url) + 40;
    char *out = rc ? NULL : cz_malloc(cap);
    if (out) {
        size_t at = (size_t)snprintf(out, cap, "%d\n%s\n%s\n", r->status, r->url, there ? "basic" : "cors");
        for (size_t l; *h; h += l + (h[l] == '\n')) {
            l = strcspn(h, "\n");
            size_t name = strcspn(h, ":\n");
            if (h[name] != ':' || listed(hidden, h, name) || (!there && !listed(shown, h, name) && !exposed(o.resp_headers, h, name)))
                continue;
            size_t w = l && h[l - 1] == '\r' ? l - 1 : l;
            memcpy(out + at, h, w);
            at += w;
            out[at++] = '\n';
        }
        out[at] = 0;
    } else if (!rc) {
        rc = -CZ_ENOMEM;
    }
    *answer = out;
    cz_free(o.resp_headers);
    cz_free(ask);
    if (rc) {
        cz_free(r->data);
        r->data = NULL;
        r->len = 0;
        if (!err[0])
            snprintf(err, errn, "%s", strerror(-rc));
    }
    return rc;
}
#endif
