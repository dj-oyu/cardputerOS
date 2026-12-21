/* TLS 1.2 client over cz sockets, with BearSSL (third_party/bearssl).
 *
 * The engine is BearSSL's state machine driven by run_until(): records to
 * send go out with cz_sock_write, records to receive come from cz_sock_read
 * with the caller's timeout (a timeout leaves the connection usable).  The
 * I/O buffer is bidirectional (~33 KiB, one malloc per connection with the
 * contexts).
 *
 * Profile: TLS 1.2 only; ECDHE (X25519, P-256, P-384, P-521) or RSA key
 * exchange; ChaCha20-Poly1305, AES-GCM, AES-CCM and AES-CBC (the CBC suites
 * for old servers).  No 3DES, no static ECDH, no TLS 1.0/1.1.  Certificates:
 * BearSSL's "minimal" X.509 engine (path to a trust anchor, validity dates
 * against the wall clock, server name incl. wildcards, key usage), RSA up to
 * 4096 bits and ECDSA.  Trust anchors: ca.c.
 *
 * Randomness: 32 bytes of cz_random_bytes() per connection, injected into
 * the engine's HMAC-DRBG before the handshake.
 */
#include <cz/kernel.h>
#include <cz/crypto.h>
#include <cz/tls.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tls_priv.h"

#define TAG "tls"

struct cz_tls {
    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    tls_x509_any_t xany;               /* CZ_TLS_INSECURE */
    tls_x509_ip_t xip;                 /* a server addressed by its IP address */
    br_name_element names[2];          /* CN, O of the server certificate */
    char cn[64], org[64];
    cz_sock_t *sock;
    int flags;
    bool peer_eof;                     /* TCP closed by the peer */
    int io_err;                        /* the socket failed: the connection is over */
    unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
};

static char last_err[96];

static void tls_free(cz_tls_t *t)
{
    tls_x509_ip_free(&t->xip);
    free(t);
}

const char *cz_tls_last_error(void) { return last_err; }

/* ---- error texts ---------------------------------------------------------------- */
static const struct { int code; const char *text; } errs[] = {
    { BR_ERR_BAD_PARAM, "bad parameter" },
    { BR_ERR_UNSUPPORTED_VERSION, "the server wants a TLS version other than 1.2" },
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
    { BR_ERR_BAD_SIGNATURE, "bad key exchange signature" },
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
    case 40: return "handshake failure";
    case 42: return "bad certificate";
    case 43: return "unsupported certificate";
    case 46: return "certificate unknown";
    case 47: return "illegal parameter";
    case 48: return "unknown CA";
    case 50: return "decode error";
    case 51: return "decrypt error";
    case 70: return "protocol version";
    case 71: return "insufficient security";
    case 80: return "internal error";
    case 112: return "unrecognized name";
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

/* ---- engine I/O ------------------------------------------------------------------- */
/* Run the engine until one of the states in `target` is reached.
 * 0, -CZ_ETIMEDOUT (connection still usable), -CZ_ECLOSED (closed
 * cleanly), other errors. */
static int run_until(cz_tls_t *t, unsigned target, int timeout_ms)
{
    br_ssl_engine_context *eng = &t->sc.eng;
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
                    t->peer_eof = true;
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

static void setup(cz_tls_t *t, const br_x509_trust_anchor *tas, size_t ntas)
{
    static const br_hash_class *const hashes[] = {
        &br_md5_vtable, &br_sha1_vtable, &br_sha224_vtable,
        &br_sha256_vtable, &br_sha384_vtable, &br_sha512_vtable,
    };
    br_ssl_client_context *cc = &t->sc;
    br_x509_minimal_context *xc = &t->xc;
    br_ssl_client_zero(cc);
    br_ssl_engine_set_versions(&cc->eng, BR_TLS12, BR_TLS12);
    br_x509_minimal_init(xc, &br_sha256_vtable, tas, ntas);
    br_ssl_engine_set_suites(&cc->eng, suites, CZ_ARRAY_SIZE(suites));
    br_ssl_client_set_default_rsapub(cc);
    br_ssl_engine_set_default_rsavrfy(&cc->eng);
    br_ssl_engine_set_default_ecdsa(&cc->eng);
    br_ssl_engine_set_ec(&cc->eng, tls_ec_impl());
    br_x509_minimal_set_rsa(xc, br_ssl_engine_get_rsavrfy(&cc->eng));
    br_x509_minimal_set_ecdsa(xc, br_ssl_engine_get_ec(&cc->eng), br_ssl_engine_get_ecdsa(&cc->eng));
    for (int id = br_md5_ID; id <= br_sha512_ID; id++) {
        br_ssl_engine_set_hash(&cc->eng, id, hashes[id - 1]);
        br_x509_minimal_set_hash(xc, id, hashes[id - 1]);
    }
    br_ssl_engine_set_prf10(&cc->eng, &br_tls10_prf);
    br_ssl_engine_set_prf_sha256(&cc->eng, &br_tls12_sha256_prf);
    br_ssl_engine_set_prf_sha384(&cc->eng, &br_tls12_sha384_prf);
    br_ssl_engine_set_default_aes_cbc(&cc->eng);
    br_ssl_engine_set_default_aes_ccm(&cc->eng);
    br_ssl_engine_set_default_aes_gcm(&cc->eng);
    br_ssl_engine_set_default_chapol(&cc->eng);
    /* the server certificate's CN and O, for cz_tls_info */
    t->names[0] = (br_name_element){ .oid = OID_CN, .buf = t->cn, .len = sizeof(t->cn) };
    t->names[1] = (br_name_element){ .oid = OID_O, .buf = t->org, .len = sizeof(t->org) };
    br_x509_minimal_set_name_elements(xc, t->names, 2);
    if (t->flags & CZ_TLS_INSECURE) {
        tls_x509_any_init(&t->xany);
        br_ssl_engine_set_x509(&cc->eng, &t->xany.vtable);
    } else {
        br_ssl_engine_set_x509(&cc->eng, &xc->vtable);
    }
    br_ssl_engine_set_buffer(&cc->eng, t->iobuf, sizeof(t->iobuf), 1);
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
                     const br_x509_trust_anchor *tas, size_t ntas, cz_tls_t **out);

int cz_tls_client(cz_sock_t *sock, const char *server_name, int flags, int timeout_ms, cz_tls_t **out)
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
    int r = handshake(sock, server_name, flags, timeout_ms, tas, ntas, out);
    if (!(flags & CZ_TLS_INSECURE))
        tls_ca_put();                    /* the anchors are only needed for the handshake */
    return r;
}

static int handshake(cz_sock_t *sock, const char *server_name, int flags, int timeout_ms,
                     const br_x509_trust_anchor *tas, size_t ntas, cz_tls_t **out)
{
    cz_tls_t *t = calloc(1, sizeof(*t));
    if (!t) {
        cz_sock_close(sock);
        return -CZ_ENOMEM;
    }
    t->sock = sock;
    t->flags = flags;
    setup(t, tas, ntas);
    if (!(flags & CZ_TLS_INSECURE) && !set_time(t)) {
        snprintf(last_err, sizeof(last_err), "the clock is not set: certificates cannot be checked");
        cz_sock_close(sock);
        tls_free(t);
        return -CZ_EAUTH;
    }
    u8 seed[32];
    cz_random_bytes(seed, sizeof(seed));
    br_ssl_engine_inject_entropy(&t->sc.eng, seed, sizeof(seed));
    cz_secure_zero(seed, sizeof(seed));
    /* An IP address is not sent as SNI (RFC 6066), and BearSSL matches DNS
     * names only: its chain check runs without a name and the IP wrapper
     * requires the address in the certificate's subjectAltName. */
    u32 ip;
    bool by_ip = server_name && *server_name && cz_ip_from_str(server_name, &ip) == 0;
    const char *sni = server_name && *server_name && !by_ip ? server_name : NULL;
    if (by_ip && !(flags & CZ_TLS_INSECURE)) {
        tls_x509_ip_init(&t->xip, &t->xc.vtable, (const u8 *)&ip);
        br_ssl_engine_set_x509(&t->sc.eng, &t->xip.vtable);
    } else if (!sni && !(flags & CZ_TLS_INSECURE)) {
        snprintf(last_err, sizeof(last_err), "no server name to check the certificate against");
        cz_sock_close(sock);
        tls_free(t);
        return -CZ_EINVAL;
    }
    if (!br_ssl_client_reset(&t->sc, sni, 0)) {
        int r = fail_br(br_ssl_engine_last_error(&t->sc.eng));
        cz_sock_close(sock);
        tls_free(t);
        return r;
    }
    u64 t0 = cz_time_ms();
    int r = run_until(t, BR_SSL_SENDAPP | BR_SSL_RECVAPP, timeout_ms);
    if (r < 0) {
        if (r == -CZ_ETIMEDOUT)
            snprintf(last_err, sizeof(last_err), "handshake timed out");
        else if (r == -CZ_ECLOSED && !last_err[0])
            snprintf(last_err, sizeof(last_err), "the server closed the connection during the handshake");
        CZ_LOGD(TAG, "handshake with %s failed: %s", server_name ? server_name : "?", last_err);
        cz_sock_abort(sock);
        tls_free(t);
        return r == -CZ_ECLOSED ? -CZ_EPROTO : r;
    }
    CZ_LOGD(TAG, "%s: %s in %llu ms", server_name ? server_name : "?",
            tls_suite_name(t->sc.eng.session.cipher_suite), (unsigned long long)(cz_time_ms() - t0));
    *out = t;
    return 0;
}

int cz_tls_connect(const char *host, u16 port, int flags, int timeout_ms, cz_tls_t **out)
{
    *out = NULL;
    last_err[0] = 0;
    cz_sock_t *s;
    int r = cz_tcp_connect(host, port, timeout_ms, &s);
    if (r < 0) {
        snprintf(last_err, sizeof(last_err), "cannot connect to %s:%u (%d)", host, port, r);
        return r;
    }
    return cz_tls_client(s, host, flags, timeout_ms, out);
}

ssize_t cz_tls_read(cz_tls_t *t, void *buf, size_t n, int timeout_ms)
{
    if (!n)
        return 0;
    int r = run_until(t, BR_SSL_RECVAPP, timeout_ms);
    if (r == -CZ_ECLOSED)
        return 0;
    if (r < 0)
        return r;
    size_t avail;
    unsigned char *p = br_ssl_engine_recvapp_buf(&t->sc.eng, &avail);
    size_t k = CZ_MIN(avail, n);
    memcpy(buf, p, k);
    br_ssl_engine_recvapp_ack(&t->sc.eng, k);
    return (ssize_t)k;
}

ssize_t cz_tls_write(cz_tls_t *t, const void *buf, size_t n)
{
    const u8 *p = buf;
    size_t done = 0;
    while (done < n) {
        int r = run_until(t, BR_SSL_SENDAPP, -1);
        if (r < 0)
            return r;
        size_t room;
        unsigned char *dst = br_ssl_engine_sendapp_buf(&t->sc.eng, &room);
        size_t k = CZ_MIN(room, n - done);
        memcpy(dst, p + done, k);
        br_ssl_engine_sendapp_ack(&t->sc.eng, k);
        done += k;
    }
    return (ssize_t)n;
}

int cz_tls_flush(cz_tls_t *t)
{
    br_ssl_engine_flush(&t->sc.eng, 0);
    int r = run_until(t, BR_SSL_SENDAPP | BR_SSL_RECVAPP, -1);
    return r == -CZ_ECLOSED ? 0 : r;
}

int cz_tls_close(cz_tls_t *t)
{
    if (!t)
        return 0;
    if (!t->io_err && !(br_ssl_engine_current_state(&t->sc.eng) & BR_SSL_CLOSED)) {
        br_ssl_engine_close(&t->sc.eng);
        /* send our close_notify; do not wait long for the peer's */
        run_until(t, BR_SSL_CLOSED, 500);
    }
    cz_sock_close(t->sock);
    cz_secure_zero(t, sizeof(*t));
    tls_free(t);
    return 0;
}

int cz_tls_info(cz_tls_t *t, cz_tls_info_t *info)
{
    memset(info, 0, sizeof(*info));
    br_ssl_session_parameters sp;
    br_ssl_engine_get_session_parameters(&t->sc.eng, &sp);
    info->version = br_ssl_engine_get_version(&t->sc.eng);
    info->suite = sp.cipher_suite;
    snprintf(info->suite_name, sizeof(info->suite_name), "%s", tls_suite_name(sp.cipher_suite));
    int curve = br_ssl_engine_get_ecdhe_curve(&t->sc.eng);
    snprintf(info->curve, sizeof(info->curve), "%s",
             curve == BR_EC_curve25519 ? "X25519" : curve == BR_EC_secp256r1 ? "P-256"
             : curve == BR_EC_secp384r1 ? "P-384" : curve == BR_EC_secp521r1 ? "P-521" : "");
    info->verified = !(t->flags & CZ_TLS_INSECURE);
    if (t->names[0].status > 0 && t->names[1].status > 0)
        snprintf(info->peer, sizeof(info->peer), "CN=%s, O=%s", t->cn, t->org);
    else if (t->names[0].status > 0)
        snprintf(info->peer, sizeof(info->peer), "CN=%s", t->cn);
    else if (t->flags & CZ_TLS_INSECURE)
        snprintf(info->peer, sizeof(info->peer), "(not checked)");
    return 0;
}
