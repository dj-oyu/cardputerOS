/* Shell commands of net/tls: tls, wget, curl. */
#include <cz/kernel.h>
#include <cz/crypto.h>
#include <cz/tls.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- tls HOST[:PORT] | tls ca [reload] ------------------------------------------- */
static int cmd_tls(cz_tty_t *tty, int argc, char **argv)
{
    int flags = 0;
    const char *target = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-k"))
            flags |= CZ_TLS_INSECURE;
        else if (!strcmp(argv[i], "-t"))
            flags |= CZ_TLS_NO_TIME;
        else if (!strcmp(argv[i], "-2"))
            flags |= CZ_TLS_NO_13;
        else if (!strcmp(argv[i], "-3"))
            flags |= CZ_TLS_NO_12;
        else if (!strcmp(argv[i], "ca")) {
            int n = i + 1 < argc && !strcmp(argv[i + 1], "reload") ? cz_tls_ca_reload() : cz_tls_ca_count();
            if (n < 0)
                return cz_shell_error(tty, "tls", "trust anchors (/sd/system/certs)", n);
            cz_tty_printf(tty, "%d trust anchors (/sd/system/certs)\n", n);
            return 0;
        } else
            target = argv[i];
    }
    if (!target) {
        cz_tty_printf(tty, "usage: tls [-k] [-t] [-2|-3] HOST[:PORT]   handshake and show the session\n"
                           "       tls ca [reload]                    trust anchors\n"
                           "  -k accept any certificate   -t ignore certificate dates\n"
                           "  -2 TLS 1.2 only   -3 TLS 1.3 only\n");
        return 1;
    }
    char host[256];
    u16 port = 443;
    if (cz_split_hostport(target, host, sizeof(host), &port) < 0) {
        cz_tty_printf(tty, "tls: bad address: %s\n", target);
        return 1;
    }
    u64 t0 = cz_time_ms();
    cz_tls_t *t;
    int r = cz_tls_connect(host, port, flags, 20000, &t);
    if (r < 0) {
        cz_tty_printf(tty, "tls: %s:%u: %s (%d)\n", host, port, cz_tls_last_error(), r);
        return 1;
    }
    cz_tls_info_t in;
    cz_tls_info(t, &in);
    cz_tty_printf(tty, "TLS %u.%u  %s%s%s  %llu ms\n", (in.version >> 8) - 2, (in.version & 0xff) - 1,
                  in.suite_name, in.version >= 0x0304 ? "  ECDHE " : in.curve[0] ? "  " : "", in.curve, (unsigned long long)(cz_time_ms() - t0));
    cz_tty_printf(tty, "server: %s  %s\n", in.peer[0] ? in.peer : "?",
                  in.verified ? "(certificate chain verified)" : "(NOT verified: -k)");
    cz_tls_close(t);
    return 0;
}
CZ_SHELL_CMD(tls, "tls [-k] [-2|-3] HOST[:PORT] | tls ca [reload] - TLS handshake test, trust anchors", cmd_tls);

/* ---- wget / curl ---------------------------------------------------------------- */
typedef struct {
    cz_tty_t *tty;
    u64 shown_ms;
    bool show;                      /* progress line (only on a terminal) */
    bool to_tty;
    bool head_pending;              /* curl -i: print the head before the body */
    cz_http_req_t *req;
    cz_http_opts_t *opts;
} dl_t;

static void print_head(dl_t *d)
{
    cz_http_req_t *q = d->req;
    d->head_pending = false;
    cz_tty_printf(d->tty, "HTTP %d\n", q->status);
    for (const char *p = d->opts->resp_headers; p && *p;) {        /* untrusted: no control characters */
        size_t n = strcspn(p, "\r\n");
        for (size_t i = 0; i < n; i++)
            if ((u8)p[i] >= 0x20 && p[i] != 0x7f)
                cz_tty_write(d->tty, p + i, 1);
        cz_tty_puts(d->tty, "\n");
        p += n + strspn(p + n, "\r\n");
    }
    cz_tty_printf(d->tty, "url: %s\n\n", q->final_url);
}

static int dl_progress(void *arg, u64 done, i64 total)
{
    dl_t *d = arg;
    if (cz_shell_interrupted(d->tty))
        return -CZ_ECANCELED;
    u64 now = cz_time_ms();
    if (d->show && now - d->shown_ms >= 250) {
        d->shown_ms = now;
        if (total > 0)
            cz_tty_printf(d->tty, "\r%llu / %lld KiB (%d%%)  ", (unsigned long long)(done / 1024),
                          (long long)(total / 1024), (int)(done * 100 / (u64)total));
        else
            cz_tty_printf(d->tty, "\r%llu KiB  ", (unsigned long long)(done / 1024));
    }
    return 0;
}

static int tty_data(void *arg, const void *p, size_t n)
{
    dl_t *d = arg;
    if (d->head_pending)
        print_head(d);
    return cz_tty_write(d->tty, p, n) < 0 ? -CZ_ECLOSED : 0;
}

static const char *url_basename(const char *url, char *out, size_t n)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    const char *path = strchr(p, '/');
    size_t len = path ? strcspn(path, "?#") : 0;
    const char *end = path ? path + len : NULL;
    const char *b = end;
    while (b && b > path && b[-1] != '/')
        b--;
    if (!b || b == end)
        snprintf(out, n, "index.html");
    else
        snprintf(out, n, "%.*s", (int)(end - b), b);
    return out;
}

static int cmd_wget(cz_tty_t *tty, int argc, char **argv)
{
    const char *url = NULL, *out = NULL;
    int flags = 0;
    bool quiet = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-O") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(argv[i], "-k"))
            flags |= CZ_TLS_INSECURE;
        else if (!strcmp(argv[i], "-q"))
            quiet = true;
        else
            url = argv[i];
    }
    if (!url) {
        cz_tty_printf(tty, "usage: wget [-k] [-q] URL [-O FILE]   download to a file (- = the terminal)\n");
        return 1;
    }
    if (out && !strcmp(out, "-")) {
        dl_t d = { .tty = tty, .to_tty = true };
        cz_http_req_t req = { .flags = flags, .on_data = tty_data, .on_progress = dl_progress, .arg = &d };
        i64 n = cz_http_get(url, &req);
        if (n < 0) {
            cz_tty_printf(tty, "wget: %s (%lld)\n", cz_http_last_error(), (long long)n);
            return n == -CZ_ECANCELED ? 130 : 1;
        }
        return 0;
    }
    char name[128], path[CZ_PATH_MAX];
    if (!out)
        out = url_basename(url, name, sizeof(name));
    int r = cz_shell_path(tty, out, path, sizeof(path));
    if (r < 0)
        return cz_shell_error(tty, "wget", out, r);
    dl_t d = { .tty = tty, .show = !quiet && cz_shell_is_terminal(tty) };
    cz_http_req_t req = { .flags = flags, .on_progress = dl_progress, .arg = &d };
    u64 t0 = cz_time_ms();
    i64 n = cz_http_get_file(url, path, &req);
    if (d.shown_ms)
        cz_tty_puts(tty, "\r\x1b[K");
    if (n < 0) {
        cz_tty_printf(tty, "wget: %s (%lld)\n", cz_http_last_error(), (long long)n);
        return n == -CZ_ECANCELED ? 130 : 1;
    }
    u64 ms = cz_time_ms() - t0;
    if (!quiet) {
        cz_tty_printf(tty, "%s: %lld bytes in %llu.%01llu s", path, (long long)n,
                      (unsigned long long)(ms / 1000), (unsigned long long)(ms % 1000 / 100));
        if (n >= 64 * 1024 && ms)   /* a rate of a few packets says nothing */
            cz_tty_printf(tty, " (%llu KiB/s)", (unsigned long long)((u64)n * 1000 / 1024 / ms));
        cz_tty_puts(tty, "\n");
    }
    return 0;
}
CZ_SHELL_CMD(wget, "wget [-k] URL [-O FILE] - download over HTTP or HTTPS", cmd_wget);

/* Append to a malloc'd string. */
static bool append(char **s, size_t *len, const char *p, size_t n)
{
    char *q = realloc(*s, *len + n + 1);
    if (!q)
        return false;
    *s = q;
    memcpy(q + *len, p, n);
    *len += n;
    q[*len] = 0;
    return true;
}

/* -d: "name=value", or @FILE without its line breaks; several are joined with & */
static int add_data(cz_tty_t *tty, char **body, size_t *len, const char *arg)
{
    bool ok = !*body || append(body, len, "&", 1);
    if (arg[0] != '@')
        return ok && append(body, len, arg, strlen(arg)) ? 0 : -CZ_ENOMEM;
    char path[CZ_PATH_MAX], *data;
    size_t n, o = 0;
    int r = cz_shell_path(tty, arg + 1, path, sizeof(path));
    if (r < 0 || (r = cz_read_file(path, &data, &n)) < 0)
        return r;
    for (size_t i = 0; i < n; i++)
        if (data[i] != '\n' && data[i] != '\r')
            data[o++] = data[i];
    ok = ok && append(body, len, data, o);
    free(data);
    return ok ? 0 : -CZ_ENOMEM;
}

static int up_progress(void *arg, u64 done, i64 total)
{
    (void)done;
    (void)total;
    return cz_shell_interrupted(((dl_t *)arg)->tty) ? -CZ_ECANCELED : 0;
}

static int curl_usage(cz_tty_t *tty)
{
    cz_tty_printf(tty, "usage: curl [options] URL        print the body (redirects followed)\n"
                       "  -o FILE  save it    -i  the status and headers first    -I  only them (HEAD)\n"
                       "  -X METHOD    -H 'Name: value'    -d DATA|@FILE  a form (POST)\n"
                       "  --data-binary DATA|@FILE  the bytes as they are    --compressed  gzip, deflate\n"
                       "  -k  accept any certificate\n");
    return 1;
}

static int cmd_curl(cz_tty_t *tty, int argc, char **argv)
{
    const char *url = NULL, *out = NULL;
    char path[CZ_PATH_MAX], upath[CZ_PATH_MAX];
    char *headers = NULL, *body = NULL;
    size_t hlen = 0, blen = 0;
    bool head = false, incl = false, usage = false;
    int r = 0, status = 1;
    cz_http_req_t req = { 0 };
    dl_t d = { .tty = tty };
    cz_http_opts_t o = { .opts = CZ_HTTP_ERROR_BODY | CZ_HTTP_HEADERS, .body_arg = &d, .on_sent = up_progress };
    for (int i = 1; i < argc && r >= 0; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "-k"))
            req.flags |= CZ_TLS_INSECURE;
        else if (!strcmp(a, "-I"))
            head = true;
        else if (!strcmp(a, "-i"))
            incl = true;
        else if (!strcmp(a, "--compressed"))
            o.opts |= CZ_HTTP_COMPRESSED;
        else if (!strcmp(a, "-s") || !strcmp(a, "-L") || !strcmp(a, "-sL"))
            ;                               /* quiet and follow redirects are the default */
        else if (a[0] != '-' || !a[1])
            url = a;
        else if (!v)
            usage = true;
        else if (i++, !strcmp(a, "-o"))
            out = v;
        else if (!strcmp(a, "-X"))
            o.method = v;
        else if (!strcmp(a, "-H"))
            r = append(&headers, &hlen, v, strlen(v)) && append(&headers, &hlen, "\r\n", 2) ? 0 : -CZ_ENOMEM;
        else if (!strcmp(a, "-d")) {
            r = add_data(tty, &body, &blen, v);
        } else if (!strcmp(a, "--data-binary") && v[0] == '@') {
            r = cz_shell_path(tty, v + 1, upath, sizeof(upath));
            o.body_file = upath;
        } else if (!strcmp(a, "--data-binary")) {
            r = (!body || append(&body, &blen, "&", 1)) && append(&body, &blen, v, strlen(v)) ? 0 : -CZ_ENOMEM;
        } else
            usage = true;
    }
    if (r < 0) {
        cz_shell_error(tty, "curl", "request", r);
        goto done;
    }
    if (!url || usage || (body && o.body_file) || (head && (body || o.body_file || o.method))) {
        curl_usage(tty);
        goto done;
    }
    if (body || o.body_file) {
        o.body = body;
        o.body_len = blen;
        o.body_type = "application/x-www-form-urlencoded";
    }
    if (head)
        o.method = "HEAD";
    req.headers = headers;
    req.on_progress = dl_progress;
    req.arg = &d;
    d.req = &req;
    d.opts = &o;
    d.head_pending = head || incl;
    i64 n;
    if (out) {
        if ((r = cz_shell_path(tty, out, path, sizeof(path))) < 0) {
            cz_shell_error(tty, "curl", out, r);
            goto done;
        }
        o.opts &= ~CZ_HTTP_ERROR_BODY;      /* an error page is not the file */
        n = cz_http_request_file(url, path, &req, &o);
    } else {
        d.to_tty = true;
        req.on_data = tty_data;
        n = cz_http_request(url, &req, &o);
    }
    if (d.head_pending && req.status)
        print_head(&d);
    if (n < 0)
        cz_tty_printf(tty, "curl: %s (%lld)\n", cz_http_last_error(), (long long)n);
    else if (req.status > 299)
        cz_tty_printf(tty, "\ncurl: HTTP %d\n", req.status);
    status = n == -CZ_ECANCELED ? 130 : n < 0 || req.status > 299;
done:
    free(o.resp_headers);
    if (headers)
        cz_secure_zero(headers, hlen);
    free(headers);
    free(body);
    return status;
}
CZ_SHELL_CMD(curl, "curl [-k] [-i|-I] [-X METHOD] [-H HEADER] [-d DATA] URL [-o FILE] - HTTP(S) request", cmd_curl);
