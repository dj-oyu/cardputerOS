/* Shell commands of net/tls: tls, wget, curl. */
#include <cz/kernel.h>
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
        cz_tty_printf(tty, "usage: tls [-k] [-t] HOST[:PORT]   handshake and show the session\n"
                           "       tls ca [reload]            trust anchors\n"
                           "  -k accept any certificate   -t ignore certificate dates\n");
        return 1;
    }
    char host[256];
    snprintf(host, sizeof(host), "%s", target);
    u16 port = 443;
    char *colon = strrchr(host, ':');
    if (colon) {
        *colon = 0;
        port = (u16)atoi(colon + 1);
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
                  in.suite_name, in.curve[0] ? "  " : "", in.curve, (unsigned long long)(cz_time_ms() - t0));
    cz_tty_printf(tty, "server: %s  %s\n", in.peer[0] ? in.peer : "?",
                  in.verified ? "(certificate chain verified)" : "(NOT verified: -k)");
    cz_tls_close(t);
    return 0;
}
CZ_SHELL_CMD(tls, "tls [-k] HOST[:PORT] | tls ca [reload] - TLS handshake test, trust anchors", cmd_tls);

/* ---- wget / curl ---------------------------------------------------------------- */
typedef struct {
    cz_tty_t *tty;
    u64 shown_ms;
    bool show;                      /* progress line (only on a terminal) */
    bool to_tty;
    bool head_pending;              /* curl -i: print the head before the body */
    cz_http_req_t *req;
} dl_t;

static void print_head(dl_t *d)
{
    cz_http_req_t *q = d->req;
    d->head_pending = false;
    cz_tty_printf(d->tty, "HTTP %d\ncontent-type: %s\n", q->status, q->content_type);
    if (q->length >= 0)
        cz_tty_printf(d->tty, "content-length: %lld\n", (long long)q->length);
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

static int cmd_curl(cz_tty_t *tty, int argc, char **argv)
{
    const char *url = NULL, *out = NULL;
    int flags = 0;
    bool head = false, incl = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(argv[i], "-k"))
            flags |= CZ_TLS_INSECURE;
        else if (!strcmp(argv[i], "-I"))
            head = true;
        else if (!strcmp(argv[i], "-i"))
            incl = true;
        else if (!strcmp(argv[i], "-s") || !strcmp(argv[i], "-L") || !strcmp(argv[i], "-sL"))
            ;                               /* quiet and follow redirects are the default */
        else
            url = argv[i];
    }
    if (!url) {
        cz_tty_printf(tty, "usage: curl [-k] [-i|-I] URL [-o FILE]   print the body (redirects followed)\n"
                           "  -i  the status and headers first   -I  only them\n");
        return 1;
    }
    if (out) {
        char path[CZ_PATH_MAX];
        int r = cz_shell_path(tty, out, path, sizeof(path));
        if (r < 0)
            return cz_shell_error(tty, "curl", out, r);
        dl_t d = { .tty = tty };
        cz_http_req_t req = { .flags = flags, .on_progress = dl_progress, .arg = &d };
        i64 n = cz_http_get_file(url, path, &req);
        if (n < 0) {
            cz_tty_printf(tty, "curl: %s (%lld)\n", cz_http_last_error(), (long long)n);
            return n == -CZ_ECANCELED ? 130 : 1;
        }
        return 0;
    }
    cz_http_req_t req = { .flags = flags, .on_progress = dl_progress };
    dl_t d = { .tty = tty, .to_tty = true, .head_pending = head || incl, .req = &req };
    req.on_data = head ? NULL : tty_data;
    req.arg = &d;
    i64 n = cz_http_get(url, &req);
    if (d.head_pending && req.status)
        print_head(&d);
    if (n < 0) {
        cz_tty_printf(tty, "curl: %s (%lld)\n", cz_http_last_error(), (long long)n);
        return n == -CZ_ECANCELED ? 130 : 1;
    }
    return 0;
}
CZ_SHELL_CMD(curl, "curl [-k] [-i|-I] URL [-o FILE] - print a URL (HTTP or HTTPS)", cmd_curl);
