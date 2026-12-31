/* Addresses and their contents: http(s) over net/tls, file:///sd/..., and the
 * start page web:start. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tls.h>
#include <cz/services.h>
#include <cz/vfs.h>
#include <cz/vfont.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cookies.h"
#include "csp.h"
#include "load.h"

static const char start_page[] =          /* a format: %s is the line of key A */
    "<!doctype html><title>Web</title><style>body{font:13px sans-serif;margin:10px;background:#f6f7fb;color:#223}"
    "h1{font-size:18px;margin:2px 0 6px}b{color:#36c}li{margin:2px 0}ul{padding-left:18px;margin:4px 0}</style>"
    "<h1>Web</h1>Press <b>G</b> and type an address."
    "<ul><li><b>Left / Right</b> choose a link, <b>Enter</b> opens it</ul>"
    "<ul><li><b>Up / Down</b>, <b>Space</b> scroll<li><b>Esc</b> goes back, <b>R</b> loads again%s</ul>"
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
    size_t *room;                /* of the page, for all that it loads */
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
    if (len > s->max - s->r->len || (s->room && len > *s->room))
        return -CZ_ENOSPC;
    if (s->room)
        *s->room -= len;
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
        { ".bmp", "image/bmp" }, { ".ico", "image/x-icon" },
        { ".svg", "image/svg+xml" } };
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
    if (starts(type, "image/")) {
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

bool web_same_site(const char *a, const char *b) { return starts(a, "http") && web_same_origin(a, b); }

/* ---- one request, with its redirects ---- */
#define HOPS 10
enum { ASK_PAGE = 0, ASK_ANY /* what every page may use: pictures, sheets, scripts */, ASK_CORS };
typedef struct {
    int mode, flags;             /* WEB_DATA_* */
    const char *from;            /* the page that asks, NULL: a person */
    const char *method, *headers;
    const void *body;
    size_t len;
    char policy;
    int opts;                    /* CZ_HTTP_* */
    size_t max;
    const web_go_t *go;
    const volatile bool *cancel; /* that of go */
    /* out */
    char type[64];
    char *head;                  /* the header lines of the answer; cz_free it */
    bool cors;                   /* another origin had a part in it */
    bool stopped;                /* at a redirect, for WEB_DATA_MANUAL */
    bool as_get;                 /* a redirect made it a GET */
} ask_t;

typedef struct { char *p; size_t n, cap; bool bad; } text_t;
static void CZ_PRINTF(2, 3) add(text_t *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (t->bad || n < 0)
        return;
    if (t->n + (size_t)n + 1 > t->cap) {
        size_t cap = t->cap * 2 + (size_t)n + 512;
        char *p = cz_realloc(t->p, cap);
        if (!p) {
            t->bad = true;
            return;
        }
        t->p = p;
        t->cap = cap;
    }
    va_start(ap, fmt);
    vsnprintf(t->p + t->n, t->cap - t->n, fmt, ap);
    va_end(ap);
    t->n += (size_t)n;
}

static bool listed(const char *const *list, const char *name, size_t n)
{
    for (; *list; list++)
        if (strlen(*list) == n && !strncasecmp(*list, name, n))
            return true;
    return false;
}

/* The next line "Name: value": at *h its beginning, the lengths of the name and the line, and the value without spaces around it. */
typedef struct { const char *name, *value; size_t n, nvalue, line; } header_t;
static bool next_header(const char **h, header_t *o)
{
    while (*h && **h) {
        const char *l = *h;
        size_t all = strcspn(l, "\n");
        *h = l + all + (l[all] == '\n');
        o->name = l;
        o->line = all && l[all - 1] == '\r' ? all - 1 : all;
        o->n = strcspn(l, ":\r\n");
        if (!o->n || o->n >= o->line || *l == ' ' || *l == '\t')
            continue;
        o->value = l + o->n + 1;
        o->nvalue = o->line - o->n - 1;
        while (o->nvalue && (*o->value == ' ' || *o->value == '\t'))
            o->value++, o->nvalue--;
        while (o->nvalue && (o->value[o->nvalue - 1] == ' ' || o->value[o->nvalue - 1] == '\t'))
            o->nvalue--;
        return true;
    }
    return false;
}

static bool named(const header_t *h, const char *name) { return strlen(name) == h->n && !strncasecmp(h->name, name, h->n); }

/* Is `word` one of the comma-separated words of these header lines?  *all: is "*". */
static bool has_word(const char *headers, const char *name, const char *word, size_t n, bool *all)
{
    header_t h;
    bool found = false;
    while (next_header(&headers, &h)) {
        if (!named(&h, name))
            continue;
        for (const char *p = h.value, *end = p + h.nvalue; p < end;) {
            size_t w = 0;
            while (p < end && strchr(" \t,", *p))
                p++;
            while (p + w < end && !strchr(" \t,", p[w]))
                w++;
            found |= w == n && !strncasecmp(p, word, n);
            *all |= w == 1 && *p == '*';
            p += w;
        }
    }
    return found;
}

static const char *origin_text(const ask_t *a, bool lost, int *n)
{
    bool site = a->from && starts(a->from, "http") && !lost;
    *n = site ? (int)web_origin(a->from) : 4;
    return site ? a->from : "null";
}

/* The CORS check: does the site let the page read this answer? */
static bool shared(const ask_t *a, const char *headers, bool lost)
{
    int n, lines = 0;
    const char *who = origin_text(a, lost, &n);
    bool ok = false, with = false;
    header_t h;
    while (next_header(&headers, &h)) {
        if (named(&h, "Access-Control-Allow-Origin")) {
            lines++;
            ok = (h.nvalue == 1 && *h.value == '*' && !(a->flags & WEB_DATA_INCLUDE)) || (h.nvalue == (size_t)n && !strncasecmp(h.value, who, h.nvalue));
        } else if (named(&h, "Access-Control-Allow-Credentials")) {
            with = h.nvalue == 4 && !strncmp(h.value, "true", 4);
        }
    }
    return ok && lines == 1 && (with || !(a->flags & WEB_DATA_INCLUDE));
}

/* May any page send this to any site without asking it first? */
static bool plain_header(const header_t *h)
{
    static const char *const types[] = { "application/x-www-form-urlencoded", "multipart/form-data", "text/plain", NULL };
    bool type = named(h, "content-type"), language = named(h, "accept-language") || named(h, "content-language");
    if ((!type && !language && !named(h, "accept")) || h->nvalue > 128)
        return false;
    for (size_t i = 0; i < h->nvalue; i++) {
        u8 c = (u8)h->value[i];
        bool word = (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z');
        if ((c < 0x20 && c != '\t') || c == 0x7f || strchr("\"():<>?@[\\]{}", c) || (language && !word && !strchr(" *,-.;=", c)))
            return false;
    }
    size_t n = 0;
    while (n < h->nvalue && !strchr("; \t", h->value[n]))
        n++;
    return !type || listed(types, h->value, n);
}

/* The names of the others, in small letters and in order: "content-type,x-mine".  false: out of memory. */
static bool special_headers(const char *headers, bool no_auth, text_t *out)
{
    header_t h;
    const char *last = "";
    size_t nlast = 0;
    for (;;) {                           /* the next one after `last`; there are few */
        header_t best = { 0 };
        const char *p = headers;
        while (next_header(&p, &h)) {
            if (plain_header(&h) || (no_auth && named(&h, "authorization")))
                continue;
            int c = strncasecmp(h.name, last, CZ_MIN(h.n, nlast));
            if (nlast && (c < 0 || (!c && h.n <= nlast)))
                continue;
            c = best.n ? strncasecmp(h.name, best.name, CZ_MIN(h.n, best.n)) : -1;
            if (c < 0 || (!c && h.n < best.n))
                best = h;
        }
        if (!best.n)
            break;
        add(out, "%s%.*s", out->n ? "," : "", (int)best.n, best.name);
        last = best.name;
        nlast = best.n;
    }
    for (size_t i = 0; i < out->n; i++)
        out->p[i] |= out->p[i] >= 'A' && out->p[i] <= 'Z' ? 32 : 0;
    return !out->bad;
}

static int no_data(void *arg, const void *data, size_t len)
{
    (void)data; (void)len;
    return **(const volatile bool *const *)arg ? -CZ_ECANCELED : 0;
}

/* Asks the other site whether the request may come (OPTIONS).  Without cookies, always. */
static int preflight(const ask_t *a, const char *url, const char *method, const char *names, bool lost, char *err, size_t errn)
{
    int n;
    const char *who = origin_text(a, lost, &n);
    text_t t = { 0 };
    char ref[WEB_URL_MAX];
    web_referrer(a->from, url, a->policy, ref, sizeof ref);
    add(&t, "Accept: */*\r\nOrigin: %.*s\r\nAccess-Control-Request-Method: %s\r\n", n, who, method);
    if (*names)
        add(&t, "Access-Control-Request-Headers: %s\r\n", names);
    if (*ref)
        add(&t, "Referer: %s\r\n", ref);
    cz_http_req_t q = { .timeout_ms = 12000, .headers = t.p, .on_data = no_data, .arg = (void *)&a->cancel };
    cz_http_opts_t o = { .opts = CZ_HTTP_HEADERS | CZ_HTTP_STEP | CZ_HTTP_ERROR_BODY, .method = "OPTIONS", .max_body = 64 << 10 };
    i64 got = t.bad ? -CZ_ENOMEM : cz_http_request(url, &q, &o);
    int rc = got < 0 ? (int)got : 0;
    bool all = false, with = a->flags & WEB_DATA_INCLUDE;
    const char *why = NULL;
    if (rc) {
        why = rc == -CZ_ECANCELED ? "Stopped." : cz_http_last_error();
    } else if (q.status < 200 || q.status > 299 || !shared(a, o.resp_headers, lost)) {
        why = "The other site does not let it ask (CORS).";
    } else if (strcmp(method, "GET") && strcmp(method, "HEAD") && strcmp(method, "POST") &&
               !has_word(o.resp_headers, "Access-Control-Allow-Methods", method, strlen(method), &all) && (!all || with)) {
        why = "The other site does not allow this method (CORS).";
    }
    for (const char *p = names; !why && *p; p += p[strcspn(p, ",")] ? strcspn(p, ",") + 1 : strlen(p)) {
        size_t w = strcspn(p, ",");
        all = false;
        if (!has_word(o.resp_headers, "Access-Control-Allow-Headers", p, w, &all) && (!all || with || (w == 13 && !strncmp(p, "authorization", 13))))
            why = "The other site does not allow these headers (CORS).";
    }
    if (why) {
        snprintf(err, errn, "%s", why);
        rc = rc ? rc : -CZ_EPERM;
    }
    cz_free(o.resp_headers);
    cz_free(t.p);
    return rc;
}

/* Does a request to `url` have to do with cookies at all?  Of what a page loads, the site of the page shown decides: no
 * other site gets or sets any, whatever SameSite says.  For pages, web_cookie_rights() does. */
static bool with_cookies(const ask_t *a, const char *url, bool cors)
{
    return a->mode == ASK_PAGE ||
           (a->from && !(a->flags & WEB_DATA_OMIT) && (!cors || (a->flags & WEB_DATA_INCLUDE)) && web_same_owner(a->from, url));
}

/* The header lines for one hop. */
static char *lines_for(const ask_t *a, const char *url, const char *method, bool body, bool cors, bool lost, bool no_auth, bool cookies)
{
    static const char *const of_body[] = { "content-type", "content-encoding", "content-language", "content-location", NULL };
    text_t t = { 0 };
    header_t h;
    for (const char *p = a->headers; next_header(&p, &h);)
        if ((body || !a->body || !listed(of_body, h.name, h.n)) && !(no_auth && named(&h, "authorization")))
            add(&t, "%.*s\r\n", (int)h.line, h.name);
    if (cors || (strcmp(method, "GET") && strcmp(method, "HEAD"))) {
        /* a site behind https is not told to one without */
        bool down = a->mode != ASK_CORS && a->from && starts(a->from, "https:") && !starts(url, "https:");
        int n;
        const char *who = origin_text(a, lost || down || (a->mode != ASK_CORS && a->policy == 'n'), &n);
        add(&t, "Origin: %.*s\r\n", n, who);
    }
    char ref[WEB_URL_MAX];
    web_referrer(a->from, url, a->policy, ref, sizeof ref);
    if (*ref)
        add(&t, "Referer: %s\r\n", ref);
    if (a->go->cache != WEB_CACHE_DEFAULT && a->go->cache < WEB_CACHE_FORCE && !(strcmp(method, "GET") && strcmp(method, "HEAD"))) {
        bool said = false;               /* caches on the way are to do it too */
        for (const char *p = a->headers; next_header(&p, &h);)
            said |= named(&h, "cache-control");
        if (!said)
            add(&t, "Cache-Control: %s\r\n", a->go->cache == WEB_CACHE_NO_CACHE ? "max-age=0" : "no-cache");
    }
    char *line = cookies ? web_cookies_for(url, a->from, method) : NULL;
    if (line)
        add(&t, "Cookie: %s\r\n", line);
    cz_free(line);
    if (t.bad)
        cz_free(t.p);
    return t.bad ? NULL : t.p ? t.p : cz_calloc(1, 1);
}

/* What the cache has under another name for each: a page, a file or what scripts read; whether an answer that says "not
 * found" is one; with cookies; and who asked, where the answer is for one origin only. */
static void cache_how(const ask_t *a, bool cookies, bool lost, char *how, size_t n)
{
    int l = 0;
    const char *who = a->cors ? origin_text(a, lost, &l) : "";
    snprintf(how, n, "%d%d%d%.*s", a->mode == ASK_CORS && a->cors ? ASK_CORS : a->mode == ASK_PAGE ? ASK_PAGE : ASK_ANY,
             !!(a->opts & CZ_HTTP_ERROR_BODY), cookies, l, who);
}

/* An answer of the cache as the one of the server. */
static int from_cache(ask_t *a, const web_kept_t *k, sink_t *s, cz_http_req_t *q, char *err, size_t errn)
{
    header_t h;
    cz_free(a->head);
    a->head = strdup(k->head);
    q->status = k->status;
    q->content_type[0] = 0;
    for (const char *p = k->head; next_header(&p, &h);)
        if (named(&h, "Content-Type"))
            snprintf(q->content_type, sizeof q->content_type, "%.*s", (int)h.nvalue, h.value);
    if (!a->head)
        return -CZ_ENOMEM;
    if (k->status >= 400 && !(a->opts & CZ_HTTP_ERROR_BODY)) {
        snprintf(err, errn, "HTTP %d", k->status);
        return -CZ_EPROTO;
    }
    s->r->len = 0;
    return k->len ? on_data(s, k->body, k->len) : 0;
}

/* Fills r and the end of *a.  r->url: where it begins, and in the end where it came from.  Every hop gets the cookies, Referer and
 * Origin of its own address, and is checked like the first one. */
static int request(ask_t *a, web_res_t *r, char *err, size_t errn)
{
    char method[8], *next = cz_malloc(WEB_URL_MAX), *lines = NULL;
    bool body = a->body != NULL, lost = false, no_auth = false;
    a->cancel = &a->go->cancel;
    sink_t s = { .r = r, .max = a->max, .cancel = a->cancel, .room = a->go->room };
    int rc = next ? 0 : -CZ_ENOMEM;
    snprintf(method, sizeof method, "%s", a->method ? a->method : "GET");
    err[0] = 0;
    for (int hop = 0; !rc; hop++) {
        if (!web_read_may(r->url)) {
            snprintf(err, errn, "It leads into a private network.");
            rc = -CZ_EPERM;
            break;
        }
        if (a->mode != ASK_PAGE && a->from && starts(a->from, "https:") && !starts(r->url, "https:")) {
            snprintf(err, errn, "This address cannot be opened here.");
            rc = -CZ_EPERM;
            break;
        }
        if (a->mode == ASK_CORS && !web_same_origin(a->from, r->url)) {
            a->cors = true;
            if (a->flags & WEB_DATA_SAME_ORIGIN) {
                snprintf(err, errn, "It is of another site.");
                rc = -CZ_EPERM;
                break;
            }
        }
        if (a->cors) {
            text_t names = { 0 };
            if (!special_headers(a->headers, no_auth, &names))
                rc = -CZ_ENOMEM;
            else if (names.n || (strcmp(method, "GET") && strcmp(method, "HEAD") && strcmp(method, "POST")))
                rc = preflight(a, r->url, method, names.n ? names.p : "", lost, err, errn);
            cz_free(names.p);
            if (rc)
                break;
        }
        bool cookies = with_cookies(a, r->url, a->cors);
        cz_free(lines);
        lines = lines_for(a, r->url, method, body, a->cors, lost, no_auth, cookies);
        if (!lines) {
            rc = -CZ_ENOMEM;
            break;
        }
        cz_http_req_t q = { .timeout_ms = 12000, .on_data = on_data, .on_progress = on_progress, .arg = &s, .headers = lines };
        cz_http_opts_t o = { .opts = a->opts | CZ_HTTP_COMPRESSED | CZ_HTTP_HEADERS | CZ_HTTP_STEP, .method = method, .max_body = a->max,
                             .body = body ? a->body : NULL, .body_len = body ? a->len : 0, .body_type = "" };
        web_try_t t = { 0 };
        bool get = !strcmp(method, "GET") && !body;
        char how[320];
        if (get) {
            cache_how(a, cookies, lost, how, sizeof how);
            web_cached_look(&t, r->url, a->mode == ASK_PAGE ? NULL : a->from, how, &lines, a->go->cache);
            q.headers = lines;
        }
        if (t.found == WEB_KEPT_FRESH) {
            rc = *a->cancel ? -CZ_ECANCELED : from_cache(a, t.kept, &s, &q, err, errn);
            goto answered;
        }
        if (get && a->go->cache == WEB_CACHE_ONLY) {
            snprintf(err, errn, "It is not in the cache.");
            rc = -CZ_EPERM;
            goto answered;
        }
        size_t before = r->len;
        i64 got = *a->cancel ? -CZ_ECANCELED : cz_http_request(r->url, &q, &o);
        rc = *a->cancel ? -CZ_ECANCELED : got < 0 ? (int)got : 0;
        if (o.resp_headers && !*a->cancel && (t.found == WEB_KEPT_ASK && q.status == 304)) {
            web_cached_answer(&t, lines, a->go->cache, 304, o.resp_headers, NULL, 0);
            if (cookies)
                web_cookies_from(r->url, o.resp_headers, a->from, method);
            cz_free(o.resp_headers);
            r->len = before;
            rc = from_cache(a, t.kept, &s, &q, err, errn);
            goto answered;
        }
        if (get && !*a->cancel && o.resp_headers && (!rc || q.status >= 400) && q.status != 206)
            web_cached_answer(&t, lines, a->go->cache, q.status, o.resp_headers, rc ? NULL : r->data, rc ? 0 : r->len);
        if (!get && !rc && strcmp(method, "HEAD") && strcmp(method, "OPTIONS") && q.status < 400)
            web_cached_changed(r->url);
        if (rc && rc != -CZ_ECANCELED && rc != -CZ_ENOSPC)
            snprintf(err, errn, "%s", cz_http_last_error());
        r->status = q.status;
        cz_free(a->head);
        a->head = o.resp_headers;
        if (cookies && a->head)
            web_cookies_from(r->url, a->head, a->from, method);
    answered:
        web_cached_done(&t);
        r->status = q.status;
        if (rc)
            break;
        if (a->cors && !shared(a, a->head, lost)) {
            snprintf(err, errn, "The other site does not share it (CORS).");
            rc = -CZ_EPERM;
            break;
        }
        header_t h, to = { 0 };
        for (const char *p = a->head; next_header(&p, &h);)
            if (named(&h, "Location"))
                to = h;
        int st = q.status;
        if (!to.nvalue || !(st == 301 || st == 302 || st == 303 || st == 307 || st == 308)) {
            snprintf(a->type, sizeof a->type, "%s", q.content_type);
            break;
        }
        if (a->flags & WEB_DATA_MANUAL) {
            a->stopped = true;
            break;
        }
        if (a->flags & WEB_DATA_NO_REDIRECT) {
            snprintf(err, errn, "It leads elsewhere.");
            rc = -CZ_EPERM;
            break;
        }
        char *where = strndup(to.value, to.nvalue);
        if (hop == HOPS) {
            snprintf(err, errn, "too many redirects");
            rc = -CZ_EPROTO;
        } else if (!where) {
            rc = -CZ_ENOMEM;
        } else if (*where == '?') {      /* cz_http_resolve would take the file's name away */
            size_t l = strcspn(r->url, "?");
            rc = l + to.nvalue < WEB_URL_MAX ? 0 : -CZ_EPROTO;
            if (!rc)
                snprintf(next, WEB_URL_MAX, "%.*s%s", (int)l, r->url, where);
        } else {
            rc = cz_http_resolve(r->url, where, next, WEB_URL_MAX);
        }
        cz_free(where);
        if (rc) {
            if (!err[0])
                snprintf(err, errn, "bad redirect");
            break;
        }
        web_url_tidy(next);
        if (strcmp(method, "GET") && strcmp(method, "HEAD") && web_same_origin(r->url, next))
            web_cached_changed(next);
        bool away = !web_same_origin(r->url, next);
        lost |= away && a->from && !web_same_origin(a->from, r->url);
        no_auth |= away;
        if ((st == 303 && strcmp(method, "GET") && strcmp(method, "HEAD")) || (st <= 302 && !strcmp(method, "POST"))) {
            snprintf(method, sizeof method, "GET");
            body = false;
            a->as_get = true;
        }
        snprintf(r->url, sizeof r->url, "%s", next);
    }
    if (*a->cancel) {
        rc = -CZ_ECANCELED;
        err[0] = 0;
    }
    if (rc && !err[0])
        snprintf(err, errn, "%s", rc == -CZ_ECANCELED ? "Stopped." : rc == -CZ_ENOSPC ? "The answer is too large." : strerror(-rc));
    cz_free(lines);
    cz_free(next);
    return rc;
}

web_nav_t web_nav;

int web_fetch(const char *url, int kind, const char *from, const web_go_t *go, web_res_t *r, char *err, size_t errn)
{
    const web_nav_t none = { 0 }, *nav = go->nav ? go->nav : &none;
    static const size_t max_of[] = { 2u << 20, 1u << 20, 4u << 20, 24u << 20, 6u << 20, 6u << 20, 2u << 20, 2u << 20 };
    memset(r, 0, sizeof *r);
    err[0] = 0;
    char type[64] = "";
    int rc;
    if (kind == WEB_LOAD_FONT) {
        char path[96];
        if (!strcmp(url, "card")) {
            if (!cz_setting_get_int("web.card_font", 1) || !cz_vfont_cjk_path(path, sizeof path))
                return -CZ_ENOENT;
            /* at most a third of what the renderer may use */
            const size_t third = ((size_t)CZ_MAX(8, cz_setting_get_int("web.memory_mb", 256)) << 20) / 3;
            rc = read_file(path, CZ_MIN(max_of[kind], third), r);
            if (rc < 0)
                CZ_LOGW("web", "the font %s is not used: %s", path, rc == -CZ_ENOSPC ? "too large" : strerror(-rc));
            return rc;
        }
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
        size_t n = sizeof start_page + 80;
        if (!(r->data = malloc(n)))
            return -CZ_ENOMEM;
        r->len = (size_t)snprintf((char *)r->data, n, start_page, web_ask_ready() ? "<li><b>A</b> asks ZClaw about the page" : "");
        return 0;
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
        bool cors = from && (kind == WEB_LOAD_MODULE || kind == WEB_LOAD_JSON || kind == WEB_LOAD_WEBFONT), page = kind == WEB_LOAD_PAGE;
        char *asks = strdup(page ? nav->from ? nav->from : "" : from ? from : "");       /* the page's address may change meanwhile */
        text_t t = { 0 };
        add(&t, "%s", page ? "Accept: text/html,application/xhtml+xml,text/plain;q=0.8,image/*;q=0.5\r\n"
                    : kind == WEB_LOAD_SHEET ? "Accept: text/css\r\n"
                    : kind >= WEB_LOAD_SCRIPT ? "Accept: */*\r\n"
                    : "Accept: image/png,image/jpeg,image/webp,image/gif,image/svg+xml\r\n");
        ask_t a = { .mode = page ? ASK_PAGE : cors ? ASK_CORS : ASK_ANY, .from = asks && *asks ? asks : NULL,
                    .opts = page ? CZ_HTTP_ERROR_BODY : 0, .max = max_of[kind], .go = go };
        if (page && nav->method) {
            a.method = nav->method;
            a.body = nav->body;
            a.len = nav->len;
            if (nav->type)
                add(&t, "Content-Type: %.*s\r\n", (int)strcspn(nav->type, "\r\n"), nav->type);
        }
        a.headers = t.p;
        web_url_tidy(r->url);
        rc = !asks || t.bad ? -CZ_ENOMEM : request(&a, r, err, errn);
        r->posted = page && nav->method && !a.as_get;
        header_t h;
        for (const char *p = page && !rc ? a.head : NULL; next_header(&p, &h);)
            r->no_eval |= named(&h, "Content-Security-Policy") && !web_csp_eval(h.value, h.nvalue);
        if (cors && !rc && kind != WEB_LOAD_WEBFONT) {
            bool json = kind == WEB_LOAD_JSON;
            if (!strcasestr(a.type, json ? "json" : "javascript") && (json || !strcasestr(a.type, "ecmascript"))) {
                snprintf(err, errn, "It is sent as %.40s.", a.type[0] ? a.type : "nothing known");
                rc = -CZ_EPROTO;
            }
        }
        if (rc == -CZ_ENOSPC)
            snprintf(err, errn, "The page is too large.");
        cz_free(a.head);
        cz_free(asks);
        cz_free(t.p);
        snprintf(type, sizeof type, "%s", a.type);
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
/* May a page send these?  *special: some that not every site gets from every page. */
static bool may_send(const char *h, bool *special)
{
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
        header_t one;
        const char *p = h;
        *special |= !next_header(&p, &one) || !plain_header(&one);
        h += l + 2;
    }
    return true;
}

int web_fetch_data(const web_ask_t *w, const char *from, const web_go_t *go, web_res_t *r, char **answer, char *err, size_t errn)
{
    static const char *const methods[] = { "GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS", NULL };
    static const char *const shown[] = { "cache-control", "content-language", "content-length", "content-type", "expires",
                                         "last-modified", "pragma", NULL };
    static const char *const hidden[] = { "set-cookie", "set-cookie2", "content-encoding", "transfer-encoding", NULL };
    memset(r, 0, sizeof *r);
    *answer = NULL;
    bool special = false, opaque = w->flags & WEB_DATA_OPAQUE, known = false;
    for (int i = 0; methods[i]; i++)
        known |= !strcmp(methods[i], w->method) && (!opaque || i < 3);
    if (!starts(w->url, "http://") && !starts(w->url, "https://")) {
        snprintf(err, errn, "This address cannot be opened here.");
        return -CZ_EPERM;
    }
    if (!known || w->len > WEB_BODY_MAX || (w->body && (!strcmp(w->method, "GET") || !strcmp(w->method, "HEAD")))) {
        snprintf(err, errn, "This method or body cannot be sent.");
        return -CZ_EPERM;
    }
    if (!may_send(w->headers, &special) || (opaque && special)) {
        snprintf(err, errn, "These headers cannot be sent there.");
        return -CZ_EPERM;
    }
    snprintf(r->url, sizeof r->url, "%s", w->url);
    web_url_tidy(r->url);
    bool accept = !strncasecmp(w->headers, "accept:", 7) || strcasestr(w->headers, "\naccept:");
    char *page = strdup(from);
    text_t t = { 0 };
    add(&t, "%s%s", accept ? "" : "Accept: */*\r\n", w->headers);
    ask_t a = { .mode = opaque ? ASK_ANY : ASK_CORS, .flags = w->flags, .from = page, .method = w->method, .headers = t.p, .body = w->body, .len = w->len,
                .policy = w->policy, .opts = CZ_HTTP_ERROR_BODY, .max = 4 << 20, .go = go };
    int rc = !page || t.bad ? -CZ_ENOMEM : request(&a, r, err, errn);
    const char *h = a.head ? a.head : "";
    size_t cap = strlen(h) + strlen(r->url) + 40, at;
    char *out = rc ? NULL : cz_malloc(cap);
    if (out && (opaque || a.stopped)) {          /* only that there was an answer */
        snprintf(out, cap, "0\n\n%s\n", a.stopped ? "opaqueredirect" : "opaque");
        cz_free(r->data);
        r->data = NULL;
        r->len = 0;
    } else if (out) {
        at = (size_t)snprintf(out, cap, "%d\n%s\n%s\n", r->status, r->url, a.cors ? "cors" : "basic");
        for (header_t one; next_header(&h, &one);) {
            bool all = false;
            if (listed(hidden, one.name, one.n) ||
                (a.cors && !listed(shown, one.name, one.n) && !has_word(a.head, "Access-Control-Expose-Headers", one.name, one.n, &all) &&
                 (!all || (w->flags & WEB_DATA_INCLUDE))))
                continue;
            memcpy(out + at, one.name, one.line);
            at += one.line;
            out[at++] = '\n';
        }
        out[at] = 0;
    } else if (!rc) {
        rc = -CZ_ENOMEM;
        snprintf(err, errn, "%s", strerror(CZ_ENOMEM));
    }
    *answer = out;
    cz_free(a.head);
    cz_free(t.p);
    cz_free(page);
    if (rc) {
        cz_free(r->data);
        r->data = NULL;
        r->len = 0;
    }
    return rc;
}
#endif
