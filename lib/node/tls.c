#ifdef CZ_NODE
#include "io.h"
#include <cz/crypto.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <mbedtls/ssl.h>
#include <mbedtls/platform_util.h>
#include <string.h>

#define DIR "/sd/tools/node/"
#define PEM_MAX (1u << 20)
enum { TLS_SETUP = -301, TLS_VERIFY = -302, TLS_REVOKED = -303,
       TLS_DATE = -304, TLS_HOST = -305, TLS_PROTOCOL = -306, TLS_TRUST = -307 };

struct trust_store {
    mbedtls_x509_crt ca;
    u8 digest[32];
    unsigned refs;
};

struct node_tls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cert;
    mbedtls_x509_crl crl;
    mbedtls_pk_context key;
    struct trust_store *roots;
    node_tls_t *next;
    char *name, *pem;
    int setup;
    unsigned refs;
    bool server;
};

mbedtls_ms_time_t mbedtls_ms_time(void) { return cz_time_us() / 1000; }

static int random_bytes(void *unused, unsigned char *buf, size_t n)
{
    cz_random_bytes(buf, n);
    return 0;
}

static int send_bytes(void *sock, const unsigned char *buf, size_t n)
{
    int rc = cz_sock_try_write(sock, buf, n);
    if (rc == -CZ_EAGAIN) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return rc < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : rc;
}

static int recv_bytes(void *sock, unsigned char *buf, size_t n)
{
    int rc = cz_sock_read(sock, buf, n, 0);
    if (rc == -CZ_ECLOSED) return 0;
    if (rc < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return rc ? rc : MBEDTLS_ERR_SSL_WANT_READ;
}

static int read_pem(const char *path, char **out)
{
    cz_stat_t st;
    int rc = cz_stat(path, &st);
    if (rc) return rc;
    if (!st.size || st.size > PEM_MAX || st.is_dir) return TLS_SETUP;
    size_t n;
    rc = cz_read_file(path, out, &n);
    if (rc) return rc;
    if (n != st.size || memchr(*out, 0, n)) {
        cz_free(*out);
        *out = NULL;
        return TLS_SETUP;
    }
    return 0;
}

static void release_store(struct trust_store *store)
{
    if (!store || --store->refs) return;
    mbedtls_x509_crt_free(&store->ca);
    cz_free(store);
}

/* Compare content, not FAT timestamps. Keep a snapshot for each handshake.
 * An invalid replacement never authorizes a connection with the old store. */
static int trust(node_io_t *io, node_tls_t *t)
{
    if (t->pem) {
        if (mbedtls_x509_crt_parse(&t->cert, (u8 *)t->pem, strlen(t->pem)+1)) return TLS_TRUST;
    } else {
        char *data = NULL;
        if (read_pem(DIR "ca.pem", &data)) return TLS_TRUST;
        u8 hash[32];
        size_t len = strlen(data);
        cz_sha256(data, len, hash);
        if (!io->roots || memcmp(io->roots->digest, hash, sizeof(hash))) {
            struct trust_store *fresh = cz_calloc(1, sizeof(*fresh));
            if (!fresh) { cz_free(data); return -CZ_ENOMEM; }
            fresh->refs = 1;
            mbedtls_x509_crt_init(&fresh->ca);
            if (mbedtls_x509_crt_parse(&fresh->ca, (u8 *)data, len+1)) {
                release_store(fresh);
                cz_free(data);
                return TLS_TRUST;
            }
            memcpy(fresh->digest, hash, sizeof(hash));
            release_store(io->roots);
            io->roots = fresh;
        }
        cz_free(data);
        t->roots = io->roots;
        t->roots->refs++;
    }
    char *list = NULL;
    int rc = read_pem(DIR "ca.crl", &list);
    if (!rc) {
        rc = mbedtls_x509_crl_parse(&t->crl, (u8 *)list, strlen(list)+1);
        cz_free(list);
        if (rc) return TLS_TRUST;
    } else if (rc != -CZ_ENOENT) return TLS_TRUST;
    mbedtls_ssl_conf_ca_chain(&t->conf, t->roots ? &t->roots->ca : &t->cert, &t->crl);
    mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    return 0;
}

static int configure(node_io_t *io, node_tls_t *t)
{
    static const int suites[] = {
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
        MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
        MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384, 0
    };
    if (mbedtls_ssl_config_defaults(&t->conf, t->server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) return TLS_SETUP;
    mbedtls_ssl_conf_ciphersuites(&t->conf, suites);
    mbedtls_ssl_conf_rng(&t->conf, random_bytes, NULL);
    if (t->server) {
        if (!*t->name && !t->pem) {
            cz_free(t->name);
            t->name = NULL;
            if (read_pem(DIR "server.pem", &t->name) || read_pem(DIR "server.key", &t->pem))
                return TLS_SETUP;
        }
        if (!t->pem || mbedtls_x509_crt_parse(&t->cert, (u8 *)t->name, strlen(t->name)+1) ||
            mbedtls_pk_parse_key(&t->key, (u8 *)t->pem, strlen(t->pem)+1, NULL, 0, random_bytes, NULL) ||
            mbedtls_pk_check_pair(&t->cert.pk, &t->key, random_bytes, NULL) ||
            mbedtls_ssl_conf_own_cert(&t->conf, &t->cert, &t->key)) return TLS_SETUP;
    } else {
        if (!*t->name) return TLS_HOST;
        int rc = trust(io, t);
        if (rc) return rc;
    }
    if (mbedtls_ssl_setup(&t->ssl, &t->conf)) return TLS_SETUP;
    if (!t->server && mbedtls_ssl_set_hostname(&t->ssl, t->name)) return TLS_HOST;
    return 0;
}

static void clear_input(node_tls_t *t)
{
    if (t->pem && t->server) mbedtls_platform_zeroize(t->pem, strlen(t->pem));
    cz_free(t->pem);
    cz_free(t->name);
    t->pem = t->name = NULL;
}

void node_tls_free(node_tls_t *t)
{
    if (--t->refs) return;
    clear_input(t);
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    mbedtls_pk_free(&t->key);
    mbedtls_x509_crt_free(&t->cert);
    mbedtls_x509_crl_free(&t->crl);
    release_store(t->roots);
    cz_free(t);
}

/* A single cooperative loader per VM handles SD I/O, never the socket or JS.
 * A cancelled endpoint releases its reference while the loader finishes. */
static void load_queue(void *arg)
{
    node_io_t *io = arg;
    while (io->first) {
        node_tls_t *t = io->first;
        int rc = t->refs > 1 ? configure(io, t) : TLS_SETUP;
        clear_input(t);
        io->first = t->next;
        if (!io->first) io->last = NULL;
        t->setup = rc;
        node_tls_free(t);
        cz_sem_post(&io->ready);
        cz_yield();
    }
    io->loading = false;
    cz_waitq_wake_all(&io->drained);
}

void node_tls_roots_free(node_io_t *io)
{
    if (io->loading) cz_wait_event(&io->drained, !io->loading, -1);
    release_store(io->roots);
}

int node_tls_start(node_io_t *io, endpoint_t *e, bool server, const char *name, const char *pem)
{
    if (e->tls || strlen(name) > (server ? PEM_MAX : 253) || (pem && strlen(pem) > PEM_MAX))
        return TLS_SETUP;
    node_tls_t *t = cz_calloc(1, sizeof(*t));
    if (!t) return -CZ_ENOMEM;
    t->refs = 1;
    t->server = server;
    t->name = strdup(name);
    t->pem = pem ? strdup(pem) : NULL;
    t->setup = 1;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    mbedtls_pk_init(&t->key);
    mbedtls_x509_crt_init(&t->cert);
    mbedtls_x509_crl_init(&t->crl);
    if (!t->name || (pem && !t->pem)) { node_tls_free(t); return -CZ_ENOMEM; }
    e->tls = t;
    t->refs++;
    if (io->last) io->last->next = t;
    else io->first = t;
    io->last = t;
    if (!io->loading) {
        io->loading = true;
        if (!cz_thread_create("node-pem", load_queue, io, 128u << 10, CZ_PRIO_NORMAL)) {
            io->first = io->last = NULL;
            io->loading = false;
            node_tls_free(t);
            return -CZ_ENOMEM;
        }
    }
    return 0;
}

static bool waiting(int rc)
{
    return rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE;
}

int node_tls_step(endpoint_t *e)
{
    node_tls_t *t = e->tls;
    if (t->setup) return t->setup > 0 ? 0 : t->setup;
    mbedtls_ssl_set_bio(&t->ssl, e->sock, send_bytes, recv_bytes, NULL);
    int rc = mbedtls_ssl_handshake_step(&t->ssl);
    if (waiting(rc)) return 0;
    if (!rc && !mbedtls_ssl_is_handshake_over(&t->ssl)) return 2;
    if (!t->server) {
        u32 flags = mbedtls_ssl_get_verify_result(&t->ssl);
        if (flags == UINT32_MAX) return TLS_PROTOCOL;
        if (flags & MBEDTLS_X509_BADCERT_REVOKED) return TLS_REVOKED;
        if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) return TLS_HOST;
        if (flags & (MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE)) return TLS_DATE;
        if (flags) return TLS_VERIFY;
    }
    return rc ? TLS_PROTOCOL : 1;
}

int node_tls_read(node_tls_t *t, u8 *buf, size_t n)
{
    int rc = mbedtls_ssl_read(&t->ssl, buf, n);
    if (waiting(rc)) return 0;
    if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return -CZ_ECLOSED;
    return rc > 0 ? rc : TLS_PROTOCOL;
}

int node_tls_write(node_tls_t *t, const u8 *buf, size_t n)
{
    int rc = mbedtls_ssl_write(&t->ssl, buf, CZ_MIN(n, 4096u));
    if (waiting(rc)) return 0;
    return rc > 0 ? rc : TLS_PROTOCOL;
}

int node_tls_end(node_tls_t *t)
{
    int rc = mbedtls_ssl_close_notify(&t->ssl);
    return waiting(rc) ? -CZ_EAGAIN : rc ? TLS_PROTOCOL : 0;
}
#endif
