/* TLS client and HTTPS (owner: net/tls).  TLS 1.3 (net/tls/tls13.c) and TLS 1.2
 * (BearSSL) over the cz_sock_t TCP sockets of cz/net.h: ECDHE with X25519 /
 * P-256 / P-384 / P-521, ChaCha20-Poly1305 and AES-GCM (1.2: also AES-CBC and
 * RSA key exchange), certificate chains checked against the trust anchors in
 * /sd/system/certs (*.pem, *.crt: PEM certificates; ca-bundle.pem comes with
 * the SD card), the server name and the clock.  See docs/modules/tls.md.
 *
 * All calls block the calling thread (cooperatively: other threads run while
 * it waits for the network).  One cz_tls_t belongs to one thread at a time. */
#pragma once
#include <cz/types.h>
#include <cz/net.h>

typedef struct cz_tls cz_tls_t;

enum {
    CZ_TLS_INSECURE = 1 << 0,   /* accept any certificate (no chain, name or time check) */
    CZ_TLS_NO_TIME  = 1 << 1,   /* do not check the validity dates (no wall clock yet)   */
    CZ_TLS_NO_13    = 1 << 2,   /* TLS 1.2 only                                          */
    CZ_TLS_NO_12    = 1 << 3,   /* TLS 1.3 only                                          */
};

/* Connect to host:port and do the handshake (SNI and the name check use host).
 * Returns 0 or -CZ_E*; on a handshake failure *out is NULL and
 * cz_tls_last_error() says why. */
int  cz_tls_connect(const char *host, u16 port, int flags, int timeout_ms, cz_tls_t **out);
/* The same to one of the n addresses ip[] (tried in order) instead of what host resolves to;
 * host is still the name that is checked. */
int  cz_tls_connect_ips(const char *host, const cz_ipaddr_t *ip, int n, u16 port, int flags, int timeout_ms,
                        cz_tls_t **out);
/* The same over a connected socket (owned by the cz_tls_t from now on, also on failure).
 * Both offer TLS 1.3 and 1.2 in one hello and go on with what the server picks, on the
 * same connection.  Only cz_tls_connect can also reach a TLS 1.2 server that cannot live
 * with this hello (it answers with a "protocol version" alert, or insists on an RSA-PSS
 * signature): it connects again with a TLS 1.2 hello, and remembers the host. */
int  cz_tls_client(cz_sock_t *sock, const char *server_name, int flags, int timeout_ms, cz_tls_t **out);
/* Application data.  read: bytes, 0 = the peer closed the connection
 * (close_notify or a clean TCP close), -CZ_ETIMEDOUT, or an error.
 * write: buffered, all of it or an error; cz_tls_flush sends it. */
ssize_t cz_tls_read(cz_tls_t *t, void *buf, size_t n, int timeout_ms);
ssize_t cz_tls_write(cz_tls_t *t, const void *buf, size_t n);
int  cz_tls_flush(cz_tls_t *t);
int  cz_tls_close(cz_tls_t *t);            /* close_notify (best effort), then frees */

typedef struct {
    u16  version;                 /* 0x0304 = TLS 1.3, 0x0303 = TLS 1.2 */
    u16  suite;                   /* IANA cipher suite number */
    char suite_name[48];          /* "TLS_CHACHA20_POLY1305_SHA256", 1.2: "ECDHE-ECDSA-..." */
    char curve[12];               /* key exchange curve: "X25519", "P-256", "" for RSA */
    bool verified;                /* the chain ended at a trust anchor (not CZ_TLS_INSECURE) */
    char peer[96];                /* the server certificate's subject, "CN=..., O=..." */
} cz_tls_info_t;
int  cz_tls_info(cz_tls_t *t, cz_tls_info_t *info);

/* Why the last cz_tls_connect/client failed ("certificate expired", "server
 * name mismatch", ...); "" when nothing failed.  One record for the whole
 * system: read it right after the failing call, before the thread yields. */
const char *cz_tls_last_error(void);

/* Trust anchors: (re)load /sd/system/certs now (otherwise on first use).
 * Returns the number of anchors or -CZ_E*. */
int  cz_tls_ca_reload(void);
int  cz_tls_ca_count(void);

/* ---- HTTP(S) client (net/tls/http.c) ---------------------------------------
 * HTTP/1.1 with redirects (up to 5), Content-Length or chunked bodies, http://
 * and https://, IPv6 literals in brackets.  The body goes to on_data in pieces;
 * on_data returning < 0 stops the transfer with that error.  Connections are
 * kept for a while and used again for the same scheme, host and port. */
typedef struct {
    int   flags;                  /* CZ_TLS_* for https */
    int   timeout_ms;             /* per network wait, default 15000 */
    const char *headers;          /* extra request header lines, each ending "\r\n"; they replace
                                   * our User-Agent, Accept, Host, Content-Type, Accept-Encoding */
    int  (*on_data)(void *arg, const void *data, size_t len);
    /* progress: done bytes, total (-1 unknown); return < 0 to cancel */
    int  (*on_progress)(void *arg, u64 done, i64 total);
    void *arg;
    /* out */
    int   status;                 /* final HTTP status code */
    i64   length;                 /* Content-Length, -1 if none */
    char  content_type[64];
    char  final_url[256];         /* after redirects */
} cz_http_req_t;
/* Returns the number of body bytes, or -CZ_E* (status != 2xx: -CZ_EPROTO
 * with req->status set, the body is not delivered). */
i64  cz_http_get(const char *url, cz_http_req_t *req);
/* Convenience: the whole body into a malloc'd, NUL-terminated buffer (max bytes). */
i64  cz_http_get_buf(const char *url, int flags, size_t max, char **out);
/* Convenience: the body into a file (written to PATH.part, renamed when complete). */
i64  cz_http_get_file(const char *url, const char *path, cz_http_req_t *req);
/* Last error text of cz_http_get ("HTTP 404", "redirect loop", TLS errors).  One
 * record for the whole system, like cz_tls_last_error. */
const char *cz_http_last_error(void);

/* ---- any method, request bodies, compression (additions) ---- */
enum {
    CZ_HTTP_COMPRESSED   = 1 << 0,  /* ask for gzip / deflate and decompress.  on_data gets the decompressed
                                     * bytes; the total given to on_progress is unknown (-1) then */
    CZ_HTTP_NO_REDIRECT  = 1 << 1,  /* do not follow redirects */
    CZ_HTTP_NO_KEEPALIVE = 1 << 2,  /* a connection of its own, closed afterwards */
    CZ_HTTP_ERROR_BODY   = 1 << 3,  /* deliver the body whatever the status is, and return its length:
                                     * the caller looks at req->status */
    CZ_HTTP_HEADERS      = 1 << 4,  /* fill resp_headers */
    CZ_HTTP_STEP         = 1 << 5,  /* a redirect with a Location ends the request: the result is 0, req->status the
                                     * redirect's, and its body is dropped.  With CZ_HTTP_HEADERS the caller follows it
                                     * itself (cz_http_resolve); header lines may then have 8 KiB (else 2) */
};

/* All zero is a plain GET.  One source of the body at most:
 *   body, body_len    memory
 *   body_file         a file
 *   body_read         called until it returns 0 (or < 0 = stop with that error)
 *                     or body_size bytes; body_size -1: unknown, sent chunked */
typedef struct {
    int   opts;                     /* CZ_HTTP_* */
    const char *method;             /* NULL = GET, with a body POST */
    const char *body_type;          /* Content-Type of the body (default application/octet-stream; "": none is sent) */
    const void *body;
    size_t body_len;
    const char *body_file;
    ssize_t (*body_read)(void *body_arg, void *buf, size_t n);
    /* start over (a redirect that keeps the method, a repeated request); without it such a request fails */
    int  (*body_rewind)(void *body_arg);
    i64   body_size;
    void *body_arg;
    int  (*on_sent)(void *body_arg, u64 done, i64 total);   /* upload progress; < 0 cancels */
    u64   max_body;                 /* largest response body, decompressed; 0 = no limit (-CZ_ENOSPC) */
    /* out */
    char *resp_headers;             /* malloc'd "Name: value\r\n" lines of the final response, set before
                                     * the first on_data; the caller frees it */
    bool  reused;                   /* the (last) request went over a kept connection */
    bool  as_get;                   /* a redirect turned the request into a GET without the body */
} cz_http_opts_t;

/* As cz_http_get; o may be NULL.  Redirects: 303, and 301 / 302 after a POST, become a GET
 * without the body (HEAD stays HEAD); all others repeat the method and the body.  On the way
 * to another scheme, host or port the caller's Authorization, Proxy-Authorization, Cookie and
 * Host lines are dropped.  A kept connection that turns out to be dead is replaced once, for
 * idempotent methods only (GET, HEAD, PUT, DELETE, OPTIONS, TRACE). */
i64  cz_http_request(const char *url, cz_http_req_t *req, cz_http_opts_t *o);
/* Ends the request that thread t is in, if any: its connection is reset and it returns an error.  A connection that is
 * still being made ends when it is there or fails.  (Not in ELF apps.) */
struct cz_thread;
void cz_http_cancel(struct cz_thread *t);
/* Close the connections kept for a next request.  For who is done with many: each holds some 45 KB, wherever there was room. */
void cz_http_close_idle(void);
/* Where a Location header leads from base: an http(s) address in out, or -CZ_EINVAL. */
int  cz_http_resolve(const char *base, const char *location, char *out, size_t n);
/* As cz_http_get_file, with options. */
i64  cz_http_request_file(const char *url, const char *path, cz_http_req_t *req, cz_http_opts_t *o);
