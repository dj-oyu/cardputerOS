/* TLS 1.2 client and server of node:tls, on BearSSL (as net/tls) and driven by the sockets'
 * readiness: no call here waits.  BearSSL does the handshake.  After it the records are read and
 * written here, with the engine's keys: its own loop cannot close one direction only, and Node
 * programs end() a connection and go on reading. */
#ifdef CZ_OXIDE_SHELL
#include "io.h"
#include "pki.h"
#include "../../net/tls/tls_priv.h"
#include <cz/proc.h>
#include <cz/crypto.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <stdlib.h>
#include <string.h>

#define DIR "/sd/tools/node/"
#define PEM_MAX (1u << 20)
#define WRITE_MAX 4096u
#define CERTS_MAX 8
enum { REC_ALERT = 21, REC_HANDSHAKE = 22, REC_DATA = 23 };
enum { TLS_SETUP = -301, TLS_VERIFY = -302, TLS_REVOKED = -303,
       TLS_DATE = -304, TLS_HOST = -305, TLS_PROTOCOL = -306, TLS_TRUST = -307 };

struct trust_store {
    br_x509_trust_anchor *tas;
    size_t count, room;
    u8 digest[32];
    unsigned refs;
    bool system;                       /* tas are those of net/tls (tls_ca_get) */
};

struct node_tls {
    union {
        br_ssl_engine_context eng;    /* the first member of both */
        br_ssl_client_context client;
        br_ssl_server_context srv;
    };
    /* client */
    br_x509_minimal_context minimal;
    tls_x509_ip_t by_ip;
    pki_chain_t chain;
    pki_crl_t *crl;
    /* server */
    br_x509_certificate certs[CERTS_MAX];
    size_t ncerts;
    br_skey_decoder_context key;
    /* records, after the handshake */
    cz_sock_t *sock;
    u8 *app;
    size_t applen, have, accepted;
    u8 *out;
    size_t outlen;
    bool up, eof, closing;
    struct trust_store *roots;
    node_tls_t *next;
    char *name, *pem;
    int setup;
    u32 ready_bit;
    unsigned refs;
    bool server, checking, has_crl, own_roots;
    u8 crl_digest[32];
    u8 rx[BR_SSL_BUFSIZE_INPUT], tx[BR_SSL_BUFSIZE_OUTPUT];
};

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
    if (store->system) {
        tls_ca_put();
    } else {
        tls_ca_free(store->tas, store->count);
        free(store->tas);
    }
    cz_free(store);
}

static bool add_root(void *arg, const u8 *der, size_t n)
{
    struct trust_store *store = arg;
    return tls_ca_parse(der, n, &store->tas, &store->count, &store->room) == 1;
}

static struct trust_store *new_store(const char *pem)
{
    struct trust_store *store = cz_calloc(1, sizeof(*store));
    if (!store) return NULL;
    store->refs = 1;
    if (pki_pem(pem, strlen(pem), "CERTIFICATE", add_root, store) > 0) return store;
    release_store(store);
    return NULL;
}

/* The certificates every TLS client of the system trusts (/sd/system/certs), shared with it. */
static struct trust_store *system_store(void)
{
    struct trust_store *store = cz_calloc(1, sizeof(*store));
    if (!store) return NULL;
    const br_x509_trust_anchor *tas;
    store->refs = 1;
    store->system = true;
    tls_ca_get(&tas, &store->count);
    store->tas = (br_x509_trust_anchor *)tas;          /* only read */
    if (store->count) return store;
    release_store(store);
    return NULL;
}

/* The roots of ca.pem.  Compare content, not FAT timestamps. */
static struct trust_store *file_store(node_io_t *io, const char *data)
{
    u8 hash[32];
    cz_sha256(data, strlen(data), hash);
    if (!io->roots || memcmp(io->roots->digest, hash, sizeof(hash))) {
        struct trust_store *fresh = new_store(data);
        if (!fresh) return NULL;
        memcpy(fresh->digest, hash, sizeof(hash));
        release_store(io->roots);
        io->roots = fresh;
    }
    io->roots->refs++;
    return io->roots;
}

/* The connection's own roots, else ca.pem, else the system's list.  Keep a snapshot for each handshake.
 * An invalid replacement never authorizes a connection with the old store. */
static int trust(node_io_t *io, node_tls_t *t)
{
    if (t->pem) {
        t->roots = new_store(t->pem);
        t->own_roots = true;
    } else {
        char *data = NULL;
        int rc = read_pem(DIR "ca.pem", &data);
        if (rc && rc != -CZ_ENOENT) return TLS_TRUST;
        t->roots = rc ? system_store() : file_store(io, data);
        cz_free(data);
    }
    if (!t->roots) return TLS_TRUST;
    char *list = NULL;
    int rc = read_pem(DIR "ca.crl", &list);
    if (!rc) {
        t->has_crl = true;
        cz_sha256(list, strlen(list), t->crl_digest);
        bool ok = pki_crl_load(list, strlen(list), &t->crl);
        cz_free(list);
        if (!ok) return TLS_TRUST;
    } else if (rc != -CZ_ENOENT) return TLS_TRUST;
    return 0;
}

static const br_hash_class *const hashes[] = {
    &br_md5_vtable, &br_sha1_vtable, &br_sha224_vtable,
    &br_sha256_vtable, &br_sha384_vtable, &br_sha512_vtable,
};

static void setup_engine(node_tls_t *t)
{
    static const u16 suites[] = {
        BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
        BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
        BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    };
    br_ssl_engine_context *eng = &t->eng;
    if (t->server) br_ssl_server_zero(&t->srv);
    else br_ssl_client_zero(&t->client);
    br_ssl_engine_set_versions(eng, BR_TLS12, BR_TLS12);
    br_ssl_engine_set_suites(eng, suites, CZ_ARRAY_SIZE(suites));
    for (int id = br_md5_ID; id <= br_sha512_ID; id++) br_ssl_engine_set_hash(eng, id, hashes[id - 1]);
    br_ssl_engine_set_ec(eng, tls_ec_impl());
    br_ssl_engine_set_default_rsavrfy(eng);
    br_ssl_engine_set_default_ecdsa(eng);
    br_ssl_engine_set_prf_sha256(eng, &br_tls12_sha256_prf);
    br_ssl_engine_set_prf_sha384(eng, &br_tls12_sha384_prf);
    br_ssl_engine_set_default_aes_gcm(eng);
    br_ssl_engine_set_default_chapol(eng);
    br_ssl_engine_set_buffers_bidi(eng, t->rx, sizeof(t->rx), t->tx, sizeof(t->tx));
    u8 seed[32];
    cz_random_bytes(seed, sizeof(seed));
    br_ssl_engine_inject_entropy(eng, seed, sizeof(seed));
    cz_secure_zero(seed, sizeof(seed));
}

static bool add_cert(void *arg, const u8 *der, size_t n)
{
    node_tls_t *t = arg;
    if (t->ncerts == CERTS_MAX || !(t->certs[t->ncerts].data = malloc(n))) return false;
    memcpy(t->certs[t->ncerts].data, der, n);
    t->certs[t->ncerts++].data_len = n;
    return true;
}

static bool add_key(void *arg, const u8 *der, size_t n)
{
    node_tls_t *t = arg;
    br_skey_decoder_init(&t->key);
    br_skey_decoder_push(&t->key, der, n);
    return !br_skey_decoder_last_error(&t->key);
}

/* Does the key belong to the first certificate? */
static bool key_matches(node_tls_t *t)
{
    br_x509_decoder_context dc;
    br_x509_decoder_init(&dc, NULL, NULL);
    br_x509_decoder_push(&dc, t->certs[0].data, t->certs[0].data_len);
    const br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
    if (!pk || pk->key_type != br_skey_decoder_key_type(&t->key)) return false;
    if (pk->key_type == BR_KEYTYPE_EC) {
        const br_ec_private_key *sk = br_skey_decoder_get_ec(&t->key);
        u8 pub[BR_EC_KBUF_PUB_MAX_SIZE];
        return sk->curve == pk->key.ec.curve &&
               br_ec_compute_pub(tls_ec_impl(), NULL, pub, sk) == pk->key.ec.qlen &&
               !memcmp(pub, pk->key.ec.q, pk->key.ec.qlen);
    }
    const br_rsa_private_key *sk = br_skey_decoder_get_rsa(&t->key);
    br_rsa_compute_modulus modulus = br_rsa_compute_modulus_get_default();
    u8 n[512];
    size_t len = modulus(NULL, sk);
    if (!len || len > sizeof(n) || modulus(n, sk) != len) return false;
    const u8 *a = n, *b = pk->key.rsa.n;
    size_t blen = pk->key.rsa.nlen;
    while (len && !*a) { a++; len--; }
    while (blen && !*b) { b++; blen--; }
    return len == blen && !memcmp(a, b, len);
}

static int configure_server(node_tls_t *t)
{
    if (!*t->name && !t->pem) {
        cz_free(t->name);
        t->name = NULL;
        if (read_pem(DIR "server.pem", &t->name) || read_pem(DIR "server.key", &t->pem))
            return TLS_SETUP;
    }
    if (!t->pem || pki_pem(t->name, strlen(t->name), "CERTIFICATE", add_cert, t) < 1 ||
        pki_pem(t->pem, strlen(t->pem), "PRIVATE KEY", add_key, t) != 1 || !key_matches(t)) return TLS_SETUP;
    setup_engine(t);
    if (br_skey_decoder_key_type(&t->key) == BR_KEYTYPE_EC)
        br_ssl_server_set_single_ec(&t->srv, t->certs, t->ncerts, br_skey_decoder_get_ec(&t->key),
                                    BR_KEYTYPE_SIGN, 0, tls_ec_impl(), br_ecdsa_sign_asn1_get_default());
    else
        br_ssl_server_set_single_rsa(&t->srv, t->certs, t->ncerts, br_skey_decoder_get_rsa(&t->key),
                                     BR_KEYTYPE_SIGN, br_rsa_private_get_default(),
                                     br_rsa_pkcs1_sign_get_default());
    return br_ssl_server_reset(&t->srv) ? 0 : TLS_SETUP;
}

static int configure(node_io_t *io, node_tls_t *t)
{
    if (t->server) return configure_server(t);
    if (!*t->name) return TLS_HOST;
    int rc = trust(io, t);
    if (rc) return rc;
    i64 now = cz_wallclock();
    br_x509_minimal_context *xc = &t->minimal;
    br_x509_minimal_init(xc, &br_sha256_vtable, t->roots->tas, t->roots->count);
    br_x509_minimal_set_rsa(xc, br_rsa_pkcs1_vrfy_get_default());
    br_x509_minimal_set_ecdsa(xc, tls_ec_impl(), br_ecdsa_vrfy_asn1_get_default());
    for (int id = br_sha256_ID; id <= br_sha512_ID; id++) br_x509_minimal_set_hash(xc, id, hashes[id - 1]);
    br_x509_minimal_set_time(xc, (u32)(now / 86400 + 719528), (u32)(now % 86400));
    const br_x509_class **check = &xc->vtable;
    cz_ipaddr_t ip = {0};
    bool numeric = !cz_ipaddr_from_str(t->name, &ip);
    if (numeric) {                        /* no SNI, and the address must be in the certificate */
        tls_x509_ip_init(&t->by_ip, check, ip.family == 6 ? ip.v6 : (const u8 *)&ip.v4, ip.family == 6 ? 16 : 4);
        check = &t->by_ip.vtable;
    }
    pki_chain_init(&t->chain, check, t->roots->tas, t->roots->count, t->crl, now);
    setup_engine(t);
    br_ssl_engine_set_x509(&t->eng, &t->chain.vtable);
    return br_ssl_client_reset(&t->client, numeric ? NULL : t->name, 0) ? 0 : TLS_HOST;
}

static void clear_input(node_tls_t *t)
{
    if (t->pem && t->server) cz_secure_zero(t->pem, strlen(t->pem));
    cz_free(t->pem);
    cz_free(t->name);
    t->pem = t->name = NULL;
}

void node_tls_free(node_tls_t *t)
{
    if (--t->refs) return;
    clear_input(t);
    tls_x509_ip_free(&t->by_ip);
    pki_chain_free(&t->chain);
    pki_crl_free(t->crl);
    for (size_t i = 0; i < t->ncerts; i++) free(t->certs[i].data);
    release_store(t->roots);
    cz_secure_zero(t, sizeof(*t));
    cz_free(t);
}

/* Compare against the snapshot that authenticated this particular socket.
 * A new or unreadable input forces a new handshake before any HTTP bytes. */
static bool unchanged(const char *path, const u8 *digest)
{
    cz_file_t *file;
    int rc = cz_open(path, CZ_O_RDONLY, &file);
    if (rc) return !digest && rc == -CZ_ENOENT;
    cz_sha256_ctx hash;
    cz_sha256_init(&hash);
    u8 block[4096], sum[32];
    size_t total = 0;
    ssize_t n = 0;
    while (digest && (n = cz_read(file, block, sizeof(block))) > 0) {
        total += n;
        if (total > PEM_MAX) break;
        cz_sha256_update(&hash, block, n);
    }
    cz_sha256_final(&hash, sum);
    return !cz_close(file) && digest && !n && !memcmp(sum, digest, sizeof(sum));
}

static bool same_trust(node_tls_t *t)
{
    /* no roots left: they were the system's, so there still must be no ca.pem */
    return (t->own_roots || unchanged(DIR "ca.pem", t->roots ? t->roots->digest : NULL)) &&
           unchanged(DIR "ca.crl", t->has_crl ? t->crl_digest : NULL);
}

/* A single cooperative loader per VM handles SD I/O, never the socket or JS.
 * A cancelled endpoint releases its reference while the loader finishes. */
static void load_queue(void *arg)
{
    node_io_t *io = arg;
    while (io->first) {
        node_tls_t *t = io->first;
        int rc = TLS_SETUP;
        if (t->refs > 1)
            rc = t->checking ? (same_trust(t) ? 0 : TLS_TRUST) : configure(io, t);
        clear_input(t);
        io->first = t->next;
        t->next = NULL;
        if (!io->first) io->last = NULL;
        t->setup = rc;
        /* A cancelled loader holds the last reference. Its slot can already
         * belong to another socket. */
        if (t->refs > 1) io->pending |= t->ready_bit;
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

static int enqueue(node_io_t *io, node_tls_t *t)
{
    t->setup = 1;
    t->refs++;
    if (io->last) io->last->next = t;
    else io->first = t;
    io->last = t;
    if (!io->loading) {
        io->loading = true;
        if (!cz_proc_thread_create("node-pem", load_queue, io, 128u << 10, CZ_PRIO_NORMAL)) {
            io->first = io->last = NULL;
            io->loading = false;
            node_tls_free(t);
            return -CZ_ENOMEM;
        }
    }
    return 0;
}

bool node_tls_idle(node_tls_t *t)
{
    return !t->server && !t->setup && t->up && !t->eof && !t->closing && !t->applen && !t->have && !t->outlen;
}

bool node_tls_checkout(node_io_t *io, node_tls_t *t)
{
    if (t->checking || !node_tls_idle(t)) return false;
    t->checking = true;
    return !enqueue(io, t);
}

int node_tls_checked(endpoint_t *e)
{
    node_tls_t *t = e->tls;
    if (!t->checking) return TLS_SETUP;
    if (t->setup > 0) return 0;
    t->checking = false;
    if (!node_tls_idle(t) || !cz_sock_idle(e->sock)) return TLS_TRUST;
    i64 now = cz_wallclock();
    if (now < t->chain.from || now > t->chain.until) return TLS_DATE;
    return 1;
}

int node_tls_start(node_io_t *io, endpoint_t *e, bool server, const char *name, const char *pem)
{
    if (e->tls || strlen(name) > (server ? PEM_MAX : 253) || (pem && strlen(pem) > PEM_MAX))
        return TLS_SETUP;
    node_tls_t *t = cz_calloc(1, sizeof(*t));
    if (!t) return -CZ_ENOMEM;
    t->refs = 1;
    t->ready_bit = 1u << (e - io->slots);
    t->server = server;
    t->name = strdup(name);
    t->pem = pem ? strdup(pem) : NULL;
    t->setup = 1;
    if (!t->name || (pem && !t->pem)) { node_tls_free(t); return -CZ_ENOMEM; }
    e->tls = t;
    return enqueue(io, t);
}

/* One read, write or computation of the handshake: 0 = waiting, 2 = go on, 1 = connected. */
int node_tls_step(endpoint_t *e)
{
    node_tls_t *t = e->tls;
    if (t->setup) return t->setup > 0 ? 0 : t->setup;
    if (t->up) return 1;
    t->sock = e->sock;
    unsigned state = br_ssl_engine_current_state(&t->eng);
    size_t n;
    if (state & BR_SSL_CLOSED) {
        int err = br_ssl_engine_last_error(&t->eng);
        if (err == PKI_REVOKED) return TLS_REVOKED;
        if (err == BR_ERR_X509_BAD_SERVER_NAME) return TLS_HOST;
        if (err == BR_ERR_X509_EXPIRED) return TLS_DATE;
        return !t->server && err > BR_ERR_X509_OK && err <= BR_ERR_X509_NOT_TRUSTED ? TLS_VERIFY : TLS_PROTOCOL;
    }
    if (state & BR_SSL_SENDREC) {
        u8 *p = br_ssl_engine_sendrec_buf(&t->eng, &n);
        ssize_t rc = cz_sock_try_write(t->sock, p, n);
        if (rc == -CZ_EAGAIN || !rc) return 0;
        if (rc < 0) return TLS_PROTOCOL;
        br_ssl_engine_sendrec_ack(&t->eng, rc);
        return 2;
    }
    if (state & BR_SSL_SENDAPP) {         /* both Finished are through, and no record has begun */
        t->up = true;
        if (t->roots && t->roots->system) {       /* only for the handshake, as in net/tls: it blocks a reload */
            release_store(t->roots);
            t->roots = NULL;
        }
        return 1;
    }
    if (!(state & BR_SSL_RECVREC)) return TLS_PROTOCOL;
    u8 *p = br_ssl_engine_recvrec_buf(&t->eng, &n);
    ssize_t rc = cz_sock_read(t->sock, p, n, 0);
    if (rc <= 0) return rc ? TLS_PROTOCOL : 0;
    br_ssl_engine_recvrec_ack(&t->eng, rc);
    return 2;
}

int node_tls_read(node_tls_t *t, u8 *buf, size_t n)
{
    while (!t->applen) {
        if (t->eof) return -CZ_ECLOSED;
        if (!t->up) return TLS_PROTOCOL;
        size_t len = t->have < 5 ? 0 : t->rx[3] << 8 | t->rx[4], want = 5 + len;
        if (t->have < want) {
            ssize_t rc = cz_sock_read(t->sock, t->rx + t->have, want - t->have, 0);
            if (!rc) return 0;
            if (rc < 0) return TLS_PROTOCOL;   /* also an end without close_notify */
            t->have += rc;
            if (t->have == 5) {
                len = t->rx[3] << 8 | t->rx[4];
                if (t->rx[1] != 3 || t->rx[2] != 3 || !len || 5 + len > sizeof(t->rx) ||
                    !t->eng.in.vtable->check_length(&t->eng.in.vtable, len)) return TLS_PROTOCOL;
            }
            continue;
        }
        t->have = 0;
        u8 type = t->rx[0];
        u8 *p = t->eng.in.vtable->decrypt(&t->eng.in.vtable, type, BR_TLS12, t->rx + 5, &len);
        if (!p) { t->up = false; return TLS_PROTOCOL; }
        if (type == REC_DATA) {
            t->app = p;
            t->applen = len;
        } else if (type == REC_ALERT && len == 2) {
            if (p[1] == 0) t->eof = true;
            else if (p[0] != 1) { t->up = false; return TLS_PROTOCOL; }
        } else if (t->server || type != REC_HANDSHAKE) {
            t->up = false;                /* a client may pass over a HelloRequest */
            return TLS_PROTOCOL;
        }
    }
    n = CZ_MIN(n, t->applen);
    memcpy(buf, t->app, n);
    t->app += n;
    t->applen -= n;
    return n;
}

/* The rest of the last record: 1 = all of it is with the socket, 0 = waiting. */
static int flush(node_tls_t *t)
{
    while (t->outlen) {
        ssize_t rc = cz_sock_try_write(t->sock, t->out, t->outlen);
        if (rc == -CZ_EAGAIN || !rc) return 0;
        if (rc < 0) return TLS_PROTOCOL;
        t->out += rc;
        t->outlen -= rc;
    }
    return 1;
}

static void seal(node_tls_t *t, int type, const u8 *data, size_t n)
{
    size_t a = 5, b = sizeof(t->tx);
    t->eng.out.vtable->max_plaintext(&t->eng.out.vtable, &a, &b);
    memcpy(t->tx + a, data, n);
    t->out = t->eng.out.vtable->encrypt(&t->eng.out.vtable, type, BR_TLS12, t->tx + a, &n);
    t->outlen = n;
}

/* 0 = waiting: the caller comes back with the same bytes, which are already in the record. */
int node_tls_write(node_tls_t *t, const u8 *buf, size_t n)
{
    if (!t->up || t->closing) return TLS_PROTOCOL;
    if (!t->accepted) {
        t->accepted = CZ_MIN(n, WRITE_MAX);
        seal(t, REC_DATA, buf, t->accepted);
    }
    int rc = flush(t);
    if (rc < 1) return rc;
    rc = t->accepted;
    t->accepted = 0;
    return rc;
}

int node_tls_end(node_tls_t *t)
{
    if (!t->up) return 0;                 /* nothing to say good-bye to */
    int rc = flush(t);
    if (rc == 1 && !t->closing) {
        t->closing = true;
        seal(t, REC_ALERT, (const u8[]){1, 0}, 2);
        rc = flush(t);
    }
    return rc < 0 ? rc : rc ? 0 : -CZ_EAGAIN;
}
#endif
