/* TLS 1.3 and 1.2 client over cz sockets.
 *
 * TLS 1.3 is ours (tls13.c); TLS 1.2 is BearSSL's engine (third_party/bearssl).
 * The ClientHello comes from tls13.c and offers both versions.  When the
 * server picks 1.2, BearSSL takes the connection over (take_over): it writes
 * its own hello, which is thrown away, and gets the random and the transcript
 * of the one the server saw; then it reads the ServerHello as if it had asked.
 * So there is one connection and one round trip either way, and the TLS 1.2
 * Finished messages cover the hello that offered 1.3.
 *
 * The TLS 1.2 engine is driven by run_until(): records to send go out with
 * cz_sock_write, records to receive come from cz_sock_read with the caller's
 * timeout (a timeout leaves the connection usable).  Either version has one
 * record buffer per direction (~33 KiB per connection with the contexts).
 *
 * TLS 1.2 profile: ECDHE (X25519, P-256, P-384, P-521) or RSA key exchange;
 * ChaCha20-Poly1305, AES-GCM, AES-CCM and AES-CBC (the CBC suites for old
 * servers).  No 3DES, no static ECDH, no TLS 1.0/1.1.  Certificates (both
 * versions): BearSSL's "minimal" X.509 engine (path to a trust anchor,
 * validity dates against the wall clock, server name incl. wildcards, key
 * usage), RSA up to 4096 bits and ECDSA.  Trust anchors: ca.c.
 *
 * Randomness: cz_random_bytes(), for the TLS 1.2 engine 32 bytes of it per
 * connection, injected into its HMAC-DRBG before the handshake.
 */
#include <cz/kernel.h>
#include <cz/crypto.h>
#include <cz/tls.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tls_priv.h"
#include "tls13.h"

#define TAG "tls"

/* The TLS 1.2 engine, only allocated when the server speaks 1.2 */
typedef struct {
    br_ssl_client_context sc;
    unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
} tls12_t;

struct cz_tls {
    tls13_t *t13;                      /* exactly one of the two after the handshake */
    tls12_t *t12;
    br_x509_minimal_context xc;
    tls_x509_any_t xany;               /* CZ_TLS_INSECURE */
    tls_x509_ip_t xip;                 /* a server addressed by its IP address */
    const br_x509_class **x509;        /* the one of the three in use */
    br_name_element names[2];          /* CN, O of the server certificate */
    char cn[64], org[64];
    cz_sock_t *sock;
    int flags;
    int io_err;                        /* TLS 1.2: the socket failed, the connection is over */
    u8 *early;                         /* TLS 1.2: received before the engine took over */
    size_t earlylen, earlypos;
};

static char last_err[96];

static void tls_free(cz_tls_t *t)
{
    if (t->t13) {
        tls13_free(t->t13);
        free(t->t13);
    }
    if (t->t12) {
        cz_secure_zero(t->t12, sizeof(*t->t12));
        free(t->t12);
    }
    tls_x509_ip_free(&t->xip);
    free(t->early);
    free(t);
}

const char *cz_tls_last_error(void) { return last_err; }

/* ---- error texts ---------------------------------------------------------------- */
static const struct { int code; const char *text; } errs[] = {
    { BR_ERR_BAD_PARAM, "bad parameter" },
    { BR_ERR_UNSUPPORTED_VERSION, "the server wants a TLS version we do not speak" },
    { BR_ERR_BAD_VERSION, "bad protocol version" },
    { BR_ERR_BAD_LENGTH, "bad record length" },
    { BR_ERR_TOO_LARGE, "record too large" },
    { BR_ERR_BAD_MAC, "bad record MAC" },
    { BR_ERR_NO_RANDOM, "no random seed" },
    { BR_ERR_UNEXPECTED, "unexpected message" },
    { BR_ERR_BAD_HANDSHAKE, "bad handshake message" },
    { BR_ERR_BAD_CIPHER_SUITE, "the server chose a cipher suite we did not offer" },
    { BR_ERR_BAD_SNI, "bad server name" },
    { BR_ERR_LIMIT_EXCEEDED, "a handshake message is too large" },
    { BR_ERR_BAD_FINISHED, "bad Finished message" },
    { BR_ERR_INVALID_ALGORITHM, "the server used an unsupported algorithm" },
    { BR_ERR_BAD_SIGNATURE, "bad signature in the handshake" },
    { BR_ERR_WRONG_KEY_USAGE, "the certificate key may not be used for this" },
    { BR_ERR_IO, "connection lost" },
    { BR_ERR_X509_TRUNCATED, "truncated certificate" },
    { BR_ERR_X509_EMPTY_CHAIN, "the server sent no certificate" },
    { BR_ERR_X509_BAD_DN, "bad certificate name" },
    { BR_ERR_X509_BAD_TIME, "bad certificate date" },
    { BR_ERR_X509_UNSUPPORTED, "unsupported certificate feature" },
    { BR_ERR_X509_LIMIT_EXCEEDED, "certificate too large" },
    { BR_ERR_X509_WRONG_KEY_TYPE, "wrong key type in the certificate" },
    { BR_ERR_X509_BAD_SIGNATURE, "bad certificate signature" },
    { BR_ERR_X509_TIME_UNKNOWN, "the clock is not set (no NTP yet?)" },
    { BR_ERR_X509_EXPIRED, "certificate expired or not yet valid (check the clock)" },
    { BR_ERR_X509_DN_MISMATCH, "certificate chain names do not match" },
    { BR_ERR_X509_BAD_SERVER_NAME, "the certificate is for another server name" },
    { BR_ERR_X509_CRITICAL_EXTENSION, "unsupported critical certificate extension" },
    { BR_ERR_X509_NOT_CA, "an intermediate certificate is not a CA" },
    { BR_ERR_X509_FORBIDDEN_KEY_USAGE, "certificate key usage forbids this" },
    { BR_ERR_X509_WEAK_PUBLIC_KEY, "certificate key too weak" },
    { BR_ERR_X509_NOT_TRUSTED, "certificate not trusted (unknown CA)" },
};

static const char *alert_text(int a)
{
    switch (a) {
    case 10: return "unexpected message";
    case 20: return "bad record MAC";
    case 22: return "record overflow";
    case 40: return "handshake failure";
    case 42: return "bad certificate";
    case 43: return "unsupported certificate";
    case 45: return "certificate expired";
    case 46: return "certificate unknown";
    case 47: return "illegal parameter";
    case 48: return "unknown CA";
    case 50: return "decode error";
    case 51: return "decrypt error";
    case 70: return "protocol version";
    case 71: return "insufficient security";
    case 80: return "internal error";
    case 86: return "inappropriate fallback";
    case 109: return "missing extension";
    case 110: return "unsupported extension";
    case 112: return "unrecognized name";
    case 116: return "certificate required";
    default: return "alert";
    }
}

const char *tls_errstr(int err, char *buf, size_t n)
{
    if (err >= BR_ERR_SEND_FATAL_ALERT) {
        snprintf(buf, n, "we sent the alert '%s' (%d)", alert_text(err - BR_ERR_SEND_FATAL_ALERT),
                 err - BR_ERR_SEND_FATAL_ALERT);
        return buf;
    }
    if (err >= BR_ERR_RECV_FATAL_ALERT) {
        snprintf(buf, n, "the server sent the alert '%s' (%d)", alert_text(err - BR_ERR_RECV_FATAL_ALERT),
                 err - BR_ERR_RECV_FATAL_ALERT);
        return buf;
    }
    for (size_t i = 0; i < CZ_ARRAY_SIZE(errs); i++)
        if (errs[i].code == err) {
            snprintf(buf, n, "%s", errs[i].text);
            return buf;
        }
    snprintf(buf, n, "TLS error %d", err);
    return buf;
}

static int fail_br(int err)
{
    tls_errstr(err, last_err, sizeof(last_err));
    if (err == BR_ERR_IO)
        return -CZ_ECONNRESET;
    if (err >= BR_ERR_X509_OK && err < BR_ERR_X509_OK + 64)
        return -CZ_EAUTH;
    return -CZ_EPROTO;
}

/* ---- TLS 1.2 engine I/O ----------------------------------------------------------- */
/* Run the engine until one of the states in `target` is reached.
 * 0, -CZ_ETIMEDOUT (connection still usable), -CZ_ECLOSED (closed
 * cleanly), other errors. */
static int run_until(cz_tls_t *t, unsigned target, int timeout_ms)
{
    br_ssl_engine_context *eng = &t->t12->sc.eng;
    u64 deadline = timeout_ms < 0 ? ~0ull : cz_time_ms() + (u64)timeout_ms;
    for (;;) {
        if (t->io_err)
            return t->io_err;
        unsigned st = br_ssl_engine_current_state(eng);
        if (st & BR_SSL_CLOSED) {
            int err = br_ssl_engine_last_error(eng);
            if (err == BR_ERR_OK)
                return -CZ_ECLOSED;
            return fail_br(err);
        }
        if (st & BR_SSL_SENDREC) {
            size_t len;
            unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
            ssize_t w = cz_sock_write(t->sock, buf, len);
            if (w <= 0) {
                snprintf(last_err, sizeof(last_err), "send failed (%d)", (int)w);
                t->io_err = w < 0 ? (int)w : -CZ_EIO;
                return t->io_err;
            }
            br_ssl_engine_sendrec_ack(eng, (size_t)w);
            continue;
        }
        if (st & target)
            return 0;
        if (st & BR_SSL_RECVAPP) {
            /* we want to send, but unread application data blocks the buffer */
            snprintf(last_err, sizeof(last_err), "unread data blocks the write");
            return -CZ_EBUSY;
        }
        if (st & BR_SSL_RECVREC) {
            size_t len;
            unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
            int wait;
            if (t->earlypos < t->earlylen) {
                size_t k = CZ_MIN(len, t->earlylen - t->earlypos);
                memcpy(buf, t->early + t->earlypos, k);
                t->earlypos += k;
                br_ssl_engine_recvrec_ack(eng, k);
                continue;
            }
            if (timeout_ms < 0) {
                wait = -1;
            } else {
                u64 now = cz_time_ms();
                if (now >= deadline)
                    return -CZ_ETIMEDOUT;
                wait = (int)CZ_MIN(deadline - now, (u64)0x7fffffff);
            }
            ssize_t r = cz_sock_read(t->sock, buf, len, wait);
            if (r == 0)
                continue;                /* timeout of this wait: the deadline decides */
            if (r < 0) {
                if (r == -CZ_ECLOSED) {
                    /* TCP closed without close_notify: an end for the application
                     * data, a failure during the handshake */
                    t->io_err = -CZ_ECLOSED;
                    return -CZ_ECLOSED;
                }
                snprintf(last_err, sizeof(last_err), "receive failed (%d)", (int)r);
                t->io_err = (int)r;
                return (int)r;
            }
            br_ssl_engine_recvrec_ack(eng, (size_t)r);
            continue;
        }
        /* nothing to send or receive and not the target: push out buffered data */
        br_ssl_engine_flush(eng, 0);
        if (!(br_ssl_engine_current_state(eng) & (BR_SSL_SENDREC | BR_SSL_RECVREC | target))) {
            snprintf(last_err, sizeof(last_err), "TLS engine stalled (state %x)", st);
            return -CZ_EIO;
        }
    }
}

/* ---- setup ------------------------------------------------------------------------ */
static const uint16_t suites[] = {
    BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_CCM,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_CCM,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256,
    BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384,
    BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA,
    BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA,
    BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA,
    BR_TLS_RSA_WITH_AES_128_GCM_SHA256,
    BR_TLS_RSA_WITH_AES_256_GCM_SHA384,
    BR_TLS_RSA_WITH_AES_128_CBC_SHA256,
    BR_TLS_RSA_WITH_AES_256_CBC_SHA256,
    BR_TLS_RSA_WITH_AES_128_CBC_SHA,
    BR_TLS_RSA_WITH_AES_256_CBC_SHA,
};

static const unsigned char OID_CN[] = { 3, 0x55, 0x04, 0x03 };
static const unsigned char OID_O[] = { 3, 0x55, 0x04, 0x0A };

static const br_hash_class *const hashes[] = {
    &br_md5_vtable, &br_sha1_vtable, &br_sha224_vtable,
    &br_sha256_vtable, &br_sha384_vtable, &br_sha512_vtable,
};

/* The certificate check, the same for both versions. */
static void setup_x509(cz_tls_t *t, const br_x509_trust_anchor *tas, size_t ntas)
{
    br_x509_minimal_context *xc = &t->xc;
    br_x509_minimal_init(xc, &br_sha256_vtable, tas, ntas);
    br_x509_minimal_set_rsa(xc, br_rsa_pkcs1_vrfy_get_default());
    br_x509_minimal_set_ecdsa(xc, tls_ec_impl(), br_ecdsa_vrfy_asn1_get_default());
    for (int id = br_md5_ID; id <= br_sha512_ID; id++)
        br_x509_minimal_set_hash(xc, id, hashes[id - 1]);
    /* the server certificate's CN and O, for cz_tls_info */
    t->names[0] = (br_name_element){ .oid = OID_CN, .buf = t->cn, .len = sizeof(t->cn) };
    t->names[1] = (br_name_element){ .oid = OID_O, .buf = t->org, .len = sizeof(t->org) };
    br_x509_minimal_set_name_elements(xc, t->names, 2);
    t->x509 = &xc->vtable;
    if (t->flags & CZ_TLS_INSECURE) {
        tls_x509_any_init(&t->xany);
        t->x509 = &t->xany.vtable;
    }
}

static void setup12(cz_tls_t *t)
{
    br_ssl_client_context *cc = &t->t12->sc;
    br_ssl_client_zero(cc);
    br_ssl_engine_set_versions(&cc->eng, BR_TLS12, BR_TLS12);
    br_ssl_engine_set_suites(&cc->eng, suites, CZ_ARRAY_SIZE(suites));
    br_ssl_client_set_default_rsapub(cc);
    br_ssl_engine_set_default_rsavrfy(&cc->eng);
    br_ssl_engine_set_default_ecdsa(&cc->eng);
    br_ssl_engine_set_ec(&cc->eng, tls_ec_impl());
    for (int id = br_md5_ID; id <= br_sha512_ID; id++)
        br_ssl_engine_set_hash(&cc->eng, id, hashes[id - 1]);
    br_ssl_engine_set_prf10(&cc->eng, &br_tls10_prf);
    br_ssl_engine_set_prf_sha256(&cc->eng, &br_tls12_sha256_prf);
    br_ssl_engine_set_prf_sha384(&cc->eng, &br_tls12_sha384_prf);
    br_ssl_engine_set_default_aes_cbc(&cc->eng);
    br_ssl_engine_set_default_aes_ccm(&cc->eng);
    br_ssl_engine_set_default_aes_gcm(&cc->eng);
    br_ssl_engine_set_default_chapol(&cc->eng);
    br_ssl_engine_set_x509(&cc->eng, t->x509);
    br_ssl_engine_set_buffer(&cc->eng, t->t12->iobuf, sizeof(t->t12->iobuf), 1);
    u8 seed[32];
    cz_random_bytes(seed, sizeof(seed));
    br_ssl_engine_inject_entropy(&cc->eng, seed, sizeof(seed));
    cz_secure_zero(seed, sizeof(seed));
}

/* Unix time -> BearSSL's (days since 0000-01-01, seconds in the day). */
static bool set_time(cz_tls_t *t)
{
    i64 now = cz_wallclock();
    if (now < TLS_MIN_SANE_TIME) {
        if (!(t->flags & CZ_TLS_NO_TIME))
            return false;
        now = TLS_MIN_SANE_TIME;          /* checked against something; dates are ignored below */
    }
    br_x509_minimal_set_time(&t->xc, (uint32_t)(now / 86400 + 719528), (uint32_t)(now % 86400));
    if (t->flags & CZ_TLS_NO_TIME)
        br_x509_minimal_set_time_callback(&t->xc, NULL, tls_time_any);
    return true;
}

static int handshake(cz_sock_t *sock, const char *server_name, int flags, int timeout_ms,
                     const br_x509_trust_anchor *tas, size_t ntas, cz_tls_t **out, bool *wants12);

/* wants12: worth another connection with a pure TLS 1.2 hello: the server refused this one with a
 * "protocol version" alert, or chose TLS 1.2 with a signature that BearSSL cannot check. */
static int client(cz_sock_t *sock, const char *server_name, int flags, int timeout_ms, cz_tls_t **out,
                  bool *wants12)
{
    *out = NULL;
    last_err[0] = 0;
    const br_x509_trust_anchor *tas = NULL;
    size_t ntas = 0;
    if (!(flags & CZ_TLS_INSECURE)) {
        int r = tls_ca_get(&tas, &ntas);
        if (r < 0 || !ntas) {
            tls_ca_put();
            snprintf(last_err, sizeof(last_err), "no trust anchors in %s (%d)", TLS_CA_DIR, r);
            cz_sock_close(sock);
            return r < 0 ? r : -CZ_ENOENT;
        }
    }
    int r = handshake(sock, server_name, flags, timeout_ms, tas, ntas, out, wants12);
    if (!(flags & CZ_TLS_INSECURE))
        tls_ca_put();                    /* the anchors are only needed for the handshake */
    return r;
}

/* ---- the handshake ---------------------------------------------------------------- */
static ssize_t io_send(void *arg, const u8 *p, size_t n)
{
    ssize_t r = cz_sock_write(arg, p, n);
    return r == 0 ? -CZ_EIO : r;
}
static ssize_t io_recv(void *arg, u8 *p, size_t n, int timeout_ms) { return cz_sock_read(arg, p, n, timeout_ms); }
static u64 io_now(void *arg) { (void)arg; return cz_time_ms(); }
static void io_yield(void *arg) { (void)arg; cz_yield(); }

/* The error of the TLS 1.3 side as text. */
static void err13(const tls13_t *h)
{
    if (h->alert_in >= 0)
        tls_errstr(BR_ERR_RECV_FATAL_ALERT + h->alert_in, last_err, sizeof(last_err));
    else if (h->why)
        snprintf(last_err, sizeof(last_err), "%s", h->why);
    else if (h->br_err)
        tls_errstr(h->br_err, last_err, sizeof(last_err));
}

/* The server answered our hello (msg, random) with a TLS 1.2 ServerHello, which is in
 * t->early: BearSSL goes on from there. */
static int take_over(cz_tls_t *t, const char *sni, const u8 *msg, size_t len, const u8 random[32])
{
    br_ssl_engine_context *eng = &t->t12->sc.eng;
    if (!br_ssl_client_reset(&t->t12->sc, sni, 0))
        return fail_br(br_ssl_engine_last_error(eng));
    if (!msg)
        return 0;                        /* TLS 1.2 only: BearSSL's own hello goes out */
    while (br_ssl_engine_current_state(eng) & BR_SSL_SENDREC) {
        size_t n;
        br_ssl_engine_sendrec_buf(eng, &n);
        br_ssl_engine_sendrec_ack(eng, n);
    }
    if (!(br_ssl_engine_current_state(eng) & BR_SSL_RECVREC))
        return -CZ_EIO;
    memcpy(eng->client_random, random, 32);
    br_multihash_init(&eng->mhash);
    br_multihash_update(&eng->mhash, msg, len);
    return 0;
}

static int start12(cz_tls_t *t, const char *sni, u64 deadline)
{
    t->t12 = malloc(sizeof(*t->t12));
    if (!t->t12)
        return -CZ_ENOMEM;
    setup12(t);
    tls13_t *h = t->t13;
    int r;
    if (h) {
        t->early = h->early;
        t->earlylen = h->earlylen;
        h->early = NULL;
        r = take_over(t, sni, h->ch, h->chlen, h->random);
        tls13_free(h);
        free(h);
        t->t13 = NULL;
    } else {
        r = take_over(t, sni, NULL, 0, NULL);
    }
    if (r < 0)
        return r;
    u64 now = cz_time_ms();
    int left = deadline == ~0ull ? -1 : now >= deadline ? 0 : (int)CZ_MIN(deadline - now, (u64)0x7fffffff);
    r = run_until(t, BR_SSL_SENDAPP | BR_SSL_RECVAPP, left);
    free(t->early);
    t->early = NULL;
    t->earlylen = t->earlypos = 0;
    return r;
}

static int start(cz_tls_t *t, const char *sni, int timeout_ms, bool *wants12)
{
    u64 deadline = timeout_ms < 0 ? ~0ull : cz_time_ms() + (u64)timeout_ms;
    if (t->flags & CZ_TLS_NO_13)
        return start12(t, sni, deadline);
    tls13_t *h = malloc(sizeof(*h));
    if (!h)
        return -CZ_ENOMEM;
    tls13_io_t io = { io_send, io_recv, io_now, io_yield, t->sock };
    tls13_cfg_t cfg = { .sni = sni, .x509 = t->x509 };
    if (!(t->flags & CZ_TLS_NO_12)) {
        cfg.suites12 = suites;
        cfg.nsuites12 = CZ_ARRAY_SIZE(suites);
    }
    int r = tls13_init(h, &io, &cfg);
    if (r < 0) {
        free(h);
        return r;
    }
    t->t13 = h;
    r = tls13_handshake(h, timeout_ms);
    if (r == TLS13_USE_12) {
        r = start12(t, sni, deadline);
        /* It signed its TLS 1.2 key exchange with RSA-PSS, which the hello had to offer */
        *wants12 = r < 0 && t->t12 && br_ssl_engine_last_error(&t->t12->sc.eng) == BR_ERR_INVALID_ALGORITHM;
        return r;
    }
    if (r < 0) {
        err13(h);
        *wants12 = h->alert_in == T13_AL_PROTOCOL_VERSION && !h->suite && !(t->flags & CZ_TLS_NO_12);
    }
    return r;
}

static int handshake(cz_sock_t *sock, const char *server_name, int flags, int timeout_ms,
                     const br_x509_trust_anchor *tas, size_t ntas, cz_tls_t **out, bool *wants12)
{
    cz_tls_t *t = calloc(1, sizeof(*t));
    int r = -CZ_ENOMEM;
    if (!t) {
        snprintf(last_err, sizeof(last_err), "out of memory");
        goto fail;
    }
    t->sock = sock;
    t->flags = flags;
    setup_x509(t, tas, ntas);
    if (!(flags & CZ_TLS_INSECURE) && !set_time(t)) {
        snprintf(last_err, sizeof(last_err), "the clock is not set: certificates cannot be checked");
        r = -CZ_EAUTH;
        goto fail;
    }
    /* An IP address is not sent as SNI (RFC 6066), and BearSSL matches DNS
     * names only: its chain check runs without a name and the IP wrapper
     * requires the address in the certificate's subjectAltName. */
    cz_ipaddr_t ip = { 0 };
    bool named = server_name && *server_name;
    bool by_ip = named && cz_ipaddr_from_str(server_name, &ip) == 0;
    const char *sni = named && !by_ip ? server_name : NULL;
    if (by_ip && !(flags & CZ_TLS_INSECURE)) {
        tls_x509_ip_init(&t->xip, &t->xc.vtable, ip.family == 6 ? ip.v6 : (const u8 *)&ip.v4,
                         ip.family == 6 ? 16 : 4);
        t->x509 = &t->xip.vtable;
    } else if (!sni && !(flags & CZ_TLS_INSECURE)) {
        snprintf(last_err, sizeof(last_err), "no server name to check the certificate against");
        r = -CZ_EINVAL;
        goto fail;
    }
    u64 t0 = cz_time_ms();
    r = start(t, sni, timeout_ms, wants12);
    if (r < 0) {
        if (r == -CZ_ETIMEDOUT)
            snprintf(last_err, sizeof(last_err), "handshake timed out");
        else if (r == -CZ_ENOMEM)
            snprintf(last_err, sizeof(last_err), "out of memory");
        else if (r == -CZ_ECLOSED && !last_err[0])
            snprintf(last_err, sizeof(last_err), "the server closed the connection during the handshake");
        else if (!last_err[0])
            snprintf(last_err, sizeof(last_err), "handshake failed (%d)", r);
        CZ_LOGD(TAG, "handshake with %s failed: %s", named ? server_name : "?", last_err);
        if (r == -CZ_ECLOSED)
            r = -CZ_EPROTO;
        /* a graceful close lets our alert out; without one (timeout) there is nothing to say */
        if (t->t13 && t->t13->alert_out >= 0) {
            cz_sock_close(sock);
            sock = NULL;
        }
        goto fail;
    }
    cz_tls_info_t in;
    cz_tls_info(t, &in);
    CZ_LOGD(TAG, "%s: %s in %llu ms", named ? server_name : "?", in.suite_name,
            (unsigned long long)(cz_time_ms() - t0));
    *out = t;
    return 0;
fail:
    if (sock)
        cz_sock_abort(sock);
    if (t)
        tls_free(t);
    return r;
}

int cz_tls_client(cz_sock_t *sock, const char *server_name, int flags, int timeout_ms, cz_tls_t **out)
{
    bool wants12 = false;
    return client(sock, server_name, flags, timeout_ms, out, &wants12);
}

/* Servers that need the pure TLS 1.2 hello, until the next boot: saves the first of the two
 * connections.  Only a hint: the downgrade mark is checked every time. */
static struct { char host[64]; u16 port; } only12[8];
static unsigned only12_next;

static int only12_find(const char *host, u16 port)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(only12); i++)
        if (only12[i].port == port && !strcasecmp(only12[i].host, host))
            return (int)i;
    return -1;
}

int cz_tls_connect(const char *host, u16 port, int flags, int timeout_ms, cz_tls_t **out)
{
    return cz_tls_connect_ips(host, NULL, 0, port, flags, timeout_ms, out);
}

static int tcp_open(const char *host, const cz_ipaddr_t *ip, int n, u16 port, int timeout_ms, cz_sock_t **s)
{
    if (!ip)
        return cz_tcp_connect(host, port, timeout_ms, s);
    int r = -CZ_ENOENT;
    for (int i = 0; i < n; i++)
        if ((r = cz_tcp_connect_ip(&ip[i], port, timeout_ms, s)) == 0)
            break;
    return r;
}

int cz_tls_connect_ips(const char *host, const cz_ipaddr_t *ip, int n, u16 port, int flags, int timeout_ms,
                       cz_tls_t **out)
{
    *out = NULL;
    last_err[0] = 0;
    int known = flags & (CZ_TLS_NO_13 | CZ_TLS_NO_12) ? -1 : only12_find(host, port);
    bool hello12 = known >= 0, refused = false;
    for (;;) {
        cz_sock_t *s;
        int r = tcp_open(host, ip, n, port, timeout_ms, &s);
        if (r < 0) {
            snprintf(last_err, sizeof(last_err), "cannot connect to %s:%u (%d)", host, port, r);
            return r;
        }
        bool wants12 = false;
        r = client(s, host, hello12 ? flags | CZ_TLS_NO_13 : flags, timeout_ms, out, &wants12);
        /* Nothing of a refusal was authenticated.  A server that does speak TLS 1.3 marks its
         * random in this handshake (RFC 8446 4.1.3), so nobody can push us down. */
        if (r == 0 && hello12 && !memcmp((*out)->t12->sc.eng.server_random + 24, "DOWNGRD\1", 8)) {
            cz_tls_close(*out);
            *out = NULL;
            if (refused) {
                snprintf(last_err, sizeof(last_err), "TLS downgrade detected");
                return -CZ_EAUTH;
            }
            only12[known].port = 0;       /* it has learnt TLS 1.3 since */
            hello12 = false;
            continue;
        }
        if (r == 0 && refused && strlen(host) < sizeof(only12[0].host) && only12_find(host, port) < 0) {
            unsigned i = only12_next++ % CZ_ARRAY_SIZE(only12);
            strcpy(only12[i].host, host);
            only12[i].port = port;
        }
        if (r == 0 || hello12 || !wants12)
            return r;
        CZ_LOGD(TAG, "%s wants a TLS 1.2 hello: once more", host);
        hello12 = refused = true;
    }
}

/* ---- application data --------------------------------------------------------------- */
ssize_t cz_tls_read(cz_tls_t *t, void *buf, size_t n, int timeout_ms)
{
    if (!n)
        return 0;
    if (t->t13) {
        ssize_t k = tls13_read(t->t13, buf, n, timeout_ms);
        if (k < 0 && k != -CZ_ETIMEDOUT)
            err13(t->t13);
        return k;
    }
    int r = run_until(t, BR_SSL_RECVAPP, timeout_ms);
    if (r == -CZ_ECLOSED)
        return 0;
    if (r < 0)
        return r;
    size_t avail;
    unsigned char *p = br_ssl_engine_recvapp_buf(&t->t12->sc.eng, &avail);
    size_t k = CZ_MIN(avail, n);
    memcpy(buf, p, k);
    br_ssl_engine_recvapp_ack(&t->t12->sc.eng, k);
    return (ssize_t)k;
}

ssize_t cz_tls_write(cz_tls_t *t, const void *buf, size_t n)
{
    if (t->t13) {
        ssize_t k = tls13_write(t->t13, buf, n);
        if (k < 0)
            err13(t->t13);
        return k;
    }
    const u8 *p = buf;
    size_t done = 0;
    while (done < n) {
        int r = run_until(t, BR_SSL_SENDAPP, -1);
        if (r < 0)
            return r;
        size_t room;
        unsigned char *dst = br_ssl_engine_sendapp_buf(&t->t12->sc.eng, &room);
        size_t k = CZ_MIN(room, n - done);
        memcpy(dst, p + done, k);
        br_ssl_engine_sendapp_ack(&t->t12->sc.eng, k);
        done += k;
    }
    return (ssize_t)n;
}

int cz_tls_flush(cz_tls_t *t)
{
    if (t->t13) {
        int r = tls13_flush(t->t13);
        if (r < 0)
            err13(t->t13);
        return r;
    }
    br_ssl_engine_flush(&t->t12->sc.eng, 0);
    int r = run_until(t, BR_SSL_SENDAPP | BR_SSL_RECVAPP, -1);
    return r == -CZ_ECLOSED ? 0 : r;
}

int cz_tls_close(cz_tls_t *t)
{
    if (!t)
        return 0;
    if (t->t13) {
        tls13_close(t->t13);             /* close_notify; the peer's need not be waited for (6.1) */
    } else if (!t->io_err && !(br_ssl_engine_current_state(&t->t12->sc.eng) & BR_SSL_CLOSED)) {
        br_ssl_engine_close(&t->t12->sc.eng);
        /* send our close_notify; do not wait long for the peer's */
        run_until(t, BR_SSL_CLOSED, 500);
    }
    cz_sock_close(t->sock);
    tls_free(t);
    return 0;
}

static const char *curve_name(int curve)
{
    return curve == BR_EC_curve25519 ? "X25519" : curve == BR_EC_secp256r1 ? "P-256"
           : curve == BR_EC_secp384r1 ? "P-384" : curve == BR_EC_secp521r1 ? "P-521" : "";
}

int cz_tls_info(cz_tls_t *t, cz_tls_info_t *info)
{
    memset(info, 0, sizeof(*info));
    int curve;
    if (t->t13) {
        info->version = 0x0304;
        info->suite = t->t13->suite->id;
        curve = t->t13->group;
    } else {
        br_ssl_session_parameters sp;
        br_ssl_engine_get_session_parameters(&t->t12->sc.eng, &sp);
        info->version = (u16)br_ssl_engine_get_version(&t->t12->sc.eng);
        info->suite = sp.cipher_suite;
        cz_secure_zero(&sp, sizeof(sp));
        curve = br_ssl_engine_get_ecdhe_curve(&t->t12->sc.eng);
    }
    snprintf(info->suite_name, sizeof(info->suite_name), "%s", tls_suite_name(info->suite));
    snprintf(info->curve, sizeof(info->curve), "%s", curve_name(curve));
    info->verified = !(t->flags & CZ_TLS_INSECURE);
    if (t->names[0].status > 0 && t->names[1].status > 0)
        snprintf(info->peer, sizeof(info->peer), "CN=%s, O=%s", t->cn, t->org);
    else if (t->names[0].status > 0)
        snprintf(info->peer, sizeof(info->peer), "CN=%s", t->cn);
    else if (t->flags & CZ_TLS_INSECURE)
        snprintf(info->peer, sizeof(info->peer), "(not checked)");
    return 0;
}

/* ---- for the connection pool of http.c -------------------------------------------------- */
cz_sock_t *tls_sock(cz_tls_t *t) { return t->sock; }

bool tls_idle(cz_tls_t *t)
{
    if (t->t13)
        return !t->t13->err && !t->t13->applen && !t->t13->rx_closed && !t->t13->tx_closed && !t->t13->rhave;
    unsigned st = br_ssl_engine_current_state(&t->t12->sc.eng);
    return !t->io_err && !(st & (BR_SSL_CLOSED | BR_SSL_RECVAPP)) && (st & BR_SSL_SENDAPP);
}
