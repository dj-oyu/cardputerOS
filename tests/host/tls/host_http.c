/* net/tls on the host, for interop.py:
 *   host_http tls [flags] HOST:PORT           handshake, one line about the session
 *   host_http [options] URL [[options] URL ...]   requests one after the other in one process
 * One result line per request: "r=.. status=.. reused=.. conn=.. len=.. type=.. sha=.. err=..|",
 * conn = TCP connections opened so far. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/net.h>
#include "tls_priv.h"

extern int shim_verbose, shim_connects;
extern i64 shim_clock_offset;

typedef struct { cz_sha256_ctx sha; u64 n; i64 stop; bool print; } sink_t;
static int on_data(void *arg, const void *p, size_t n)
{
    sink_t *s = arg;
    cz_sha256_update(&s->sha, p, n);
    s->n += n;
    if (s->print)
        fwrite(p, 1, n, stdout);
    return s->stop && s->n >= (u64)s->stop ? -CZ_ECANCELED : 0;
}

typedef struct { size_t n, pos; } src_t;
static ssize_t src_read(void *a, void *buf, size_t n)
{
    src_t *s = a;
    n = CZ_MIN(CZ_MIN(n, s->n - s->pos), (size_t)5000);
    for (size_t i = 0; i < n; i++)
        ((u8 *)buf)[i] = (u8)('a' + (s->pos + i) % 26);
    s->pos += n;
    return (ssize_t)n;
}
static int src_rewind(void *a) { ((src_t *)a)->pos = 0; return 0; }

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 2 && !strcmp(argv[1], "tls")) {
        int flags = 0, timeout = 10000;
        size_t send = 0, recv = 0;
        char host[256] = "", *addr = NULL;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "-k")) flags |= CZ_TLS_INSECURE;
            else if (!strcmp(argv[i], "-2")) flags |= CZ_TLS_NO_13;
            else if (!strcmp(argv[i], "-3")) flags |= CZ_TLS_NO_12;
            else if (!strcmp(argv[i], "-v")) shim_verbose = 1;
            else if (!strcmp(argv[i], "-T")) timeout = atoi(argv[++i]);
            else if (!strcmp(argv[i], "-n")) send = (size_t)atoi(argv[++i]);      /* echo test: lines */
            else if (!strcmp(argv[i], "-r")) recv = (size_t)atoi(argv[++i]);      /* print that much, then say done */
            else if (!strcmp(argv[i], "-clock")) shim_clock_offset = atoll(argv[++i]);
            else addr = argv[i];
        }
        char *c = strrchr(addr, ':');
        snprintf(host, sizeof(host), "%.*s", (int)(c - addr), addr);
        cz_tls_t *t;
        int r = cz_tls_connect(host, (u16)atoi(c + 1), flags, timeout, &t);
        if (r < 0) {
            printf("r=%d err=%s|\n", r, cz_tls_last_error());
            return 1;
        }
        cz_tls_info_t in;
        cz_tls_info(t, &in);
        printf("r=0 ver=%04x suite=%s curve=%s verified=%d peer=%s| conn=%d\n", in.version, in.suite_name, in.curve,
               in.verified, in.peer, shim_connects);
        /* write lines, expect each one back reversed (openssl s_server -rev) or as it is */
        size_t ok = 0;
        for (size_t i = 0; i < send; i++) {
            char line[64], back[64];
            int n = snprintf(line, sizeof(line), "line %zu\n", i);
            size_t got = 0;
            ssize_t k = 0;
            if (cz_tls_write(t, line, (size_t)n) != n || cz_tls_flush(t) < 0)
                break;
            while (got < (size_t)n && (k = cz_tls_read(t, back + got, sizeof(back) - got, i % 7 ? 20 : 1)) != 0) {
                if (k == -CZ_ETIMEDOUT)
                    continue;                /* the connection must survive these */
                if (k < 0)
                    break;
                got += (size_t)k;
            }
            if (got != (size_t)n)
                break;
            ok++;
        }
        if (send)
            printf("lines=%zu %s\n", ok, ok == send ? "" : cz_tls_last_error());
        while (recv) {
            char b[100];
            ssize_t k = cz_tls_read(t, b, CZ_MIN(sizeof(b), recv), 5000);
            if (k <= 0) {
                printf("read: %zd %s\n", k, cz_tls_last_error());
                break;
            }
            recv -= (size_t)k;
            fwrite(b, 1, (size_t)k, stdout);
            if (!recv)
                cz_tls_write(t, "done\n", 5);
        }
        cz_tls_close(t);
        return 0;
    }
    int fails = 0;
    char headers[2048] = "";
    cz_http_req_t req = { 0 };
    cz_http_opts_t o = { 0 };
    sink_t s = { 0 };
    src_t src = { 0 };
    const char *file = NULL;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (!strcmp(a, "-k")) req.flags |= CZ_TLS_INSECURE;
        else if (!strcmp(a, "-2")) req.flags |= CZ_TLS_NO_13;
        else if (!strcmp(a, "-3")) req.flags |= CZ_TLS_NO_12;
        else if (!strcmp(a, "-v")) shim_verbose = 1;
        else if (!strcmp(a, "-X")) o.method = argv[++i];
        else if (!strcmp(a, "-d")) { o.body = argv[++i]; o.body_len = strlen(argv[i]); }
        else if (!strcmp(a, "-f")) o.body_file = argv[++i];
        else if (!strcmp(a, "-cb")) { src.n = (size_t)atoi(argv[++i]); o.body_read = src_read; o.body_rewind = src_rewind; o.body_size = -1; }
        else if (!strcmp(a, "-cbn")) { src.n = (size_t)atoi(argv[++i]); o.body_read = src_read; o.body_size = (i64)src.n; }
        else if (!strcmp(a, "-z")) o.opts |= CZ_HTTP_COMPRESSED;
        else if (!strcmp(a, "-e")) o.opts |= CZ_HTTP_ERROR_BODY;
        else if (!strcmp(a, "-1")) o.opts |= CZ_HTTP_NO_KEEPALIVE;
        else if (!strcmp(a, "-R")) o.opts |= CZ_HTTP_NO_REDIRECT;
        else if (!strcmp(a, "-i")) o.opts |= CZ_HTTP_HEADERS;
        else if (!strcmp(a, "-p")) s.print = true;
        else if (!strcmp(a, "-m")) o.max_body = (u64)atoll(argv[++i]);
        else if (!strcmp(a, "-stop")) s.stop = atoll(argv[++i]);
        else if (!strcmp(a, "-t")) req.timeout_ms = atoi(argv[++i]);
        else if (!strcmp(a, "-o")) file = argv[++i];
        else if (!strcmp(a, "-H")) { strcat(headers, argv[++i]); strcat(headers, "\r\n"); }
        else if (!strcmp(a, "-sleep")) { struct timespec ts = { 0, atoi(argv[++i]) * 1000000L }; nanosleep(&ts, NULL); }
        else if (!strcmp(a, "-reload")) cz_tls_ca_reload();
        else {
            u8 sha[32];
            cz_sha256_init(&s.sha);
            req.headers = headers;
            req.on_data = on_data;
            req.arg = &s;
            o.body_arg = &src;
            i64 r = file ? cz_http_request_file(a, file, &req, &o) : cz_http_request(a, &req, &o);
            cz_sha256_final(&s.sha, sha);
            printf("%sr=%lld status=%d reused=%d conn=%d len=%lld type=%s final=%s sha=", s.print ? "\n" : "", (long long)r,
                   req.status, o.reused, shim_connects, (long long)req.length, req.content_type, req.final_url);
            for (int k = 0; k < 8; k++)
                printf("%02x", sha[k]);
            printf(" err=%s|\n", r < 0 ? cz_http_last_error() : "");
            if (o.resp_headers) {
                for (char *p = o.resp_headers; *p; p++)
                    putchar(*p == '\n' ? ';' : *p == '\r' ? ' ' : *p);
                putchar('\n');
            }
            free(o.resp_headers);
            fails += r < 0;
            memset(&req, 0, sizeof(req));
            memset(&o, 0, sizeof(o));
            memset(&s, 0, sizeof(s));
            memset(&src, 0, sizeof(src));
            headers[0] = 0;
            file = NULL;
        }
    }
    http_pool_flush();
    return fails != 0;
}
