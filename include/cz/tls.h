/* TLS client and HTTPS (owner: net/tls).  TLS 1.2 with BearSSL over the
 * cz_sock_t TCP sockets of cz/net.h: ECDHE with X25519 / P-256 / P-384,
 * AES-GCM, ChaCha20-Poly1305 and AES-CBC, certificate chains checked against
 * the trust anchors in /sd/system/certs (*.pem, *.crt: PEM certificates;
 * ca-bundle.pem comes with the SD card), the server name and the clock.
 * See docs/modules/tls.md.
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
};

/* Connect to host:port and do the handshake (SNI and the name check use host).
 * Returns 0 or -CZ_E*; on a handshake failure *out is NULL and
 * cz_tls_last_error() says why. */
int  cz_tls_connect(const char *host, u16 port, int flags, int timeout_ms, cz_tls_t **out);
/* The same over a connected socket (owned by the cz_tls_t from now on, also on failure). */
int  cz_tls_client(cz_sock_t *sock, const char *server_name, int flags, int timeout_ms, cz_tls_t **out);
/* Application data.  read: bytes, 0 = the peer closed the connection
 * (close_notify or a clean TCP close), -CZ_ETIMEDOUT, or an error.
 * write: buffered, all of it or an error; cz_tls_flush sends it. */
ssize_t cz_tls_read(cz_tls_t *t, void *buf, size_t n, int timeout_ms);
ssize_t cz_tls_write(cz_tls_t *t, const void *buf, size_t n);
int  cz_tls_flush(cz_tls_t *t);
int  cz_tls_close(cz_tls_t *t);            /* close_notify (best effort), then frees */

typedef struct {
    u16  version;                 /* 0x0303 = TLS 1.2 */
    u16  suite;                   /* IANA cipher suite number */
    char suite_name[48];          /* "ECDHE-ECDSA-CHACHA20-POLY1305" */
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
 * GET with redirects (up to 5), Content-Length or chunked bodies, http:// and
 * https://.  The body goes to on_data in pieces; on_data returning < 0 stops
 * the transfer with that error. */
typedef struct {
    int   flags;                  /* CZ_TLS_* for https */
    int   timeout_ms;             /* per network wait, default 15000 */
    const char *headers;          /* extra request header lines, each ending "\r\n" */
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
