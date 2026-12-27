/* TLS 1.3 client (RFC 8446), portable: BearSSL primitives + lib/crypto, I/O
 * through callbacks.  tls.c drives it over cz_sock_t, tests/host/tls over
 * scripted input and POSIX sockets.  See docs/modules/tls.md. */
#pragma once
#include <cz/types.h>
#include <bearssl.h>

#define TLS13_MAX_PLAIN   16384
#define TLS13_MAX_CIPHER  (TLS13_MAX_PLAIN + 256)
#define TLS13_HDR         5
#define TLS13_TAG         16
#define TLS13_MAX_HASH    48

/* handshake message types */
enum {
    T13_CLIENT_HELLO = 1, T13_SERVER_HELLO = 2, T13_NEW_SESSION_TICKET = 4, T13_ENCRYPTED_EXTENSIONS = 8,
    T13_CERTIFICATE = 11, T13_CERTIFICATE_REQUEST = 13, T13_CERTIFICATE_VERIFY = 15, T13_FINISHED = 20,
    T13_KEY_UPDATE = 24, T13_MESSAGE_HASH = 254,
};
/* record types */
enum { T13_REC_CCS = 20, T13_REC_ALERT = 21, T13_REC_HANDSHAKE = 22, T13_REC_APPDATA = 23 };
/* alerts */
enum {
    T13_AL_CLOSE_NOTIFY = 0, T13_AL_UNEXPECTED_MESSAGE = 10, T13_AL_BAD_RECORD_MAC = 20, T13_AL_RECORD_OVERFLOW = 22,
    T13_AL_HANDSHAKE_FAILURE = 40, T13_AL_BAD_CERTIFICATE = 42, T13_AL_UNSUPPORTED_CERTIFICATE = 43,
    T13_AL_CERTIFICATE_EXPIRED = 45, T13_AL_CERTIFICATE_UNKNOWN = 46, T13_AL_ILLEGAL_PARAMETER = 47,
    T13_AL_UNKNOWN_CA = 48, T13_AL_DECODE_ERROR = 50, T13_AL_DECRYPT_ERROR = 51, T13_AL_PROTOCOL_VERSION = 70,
    T13_AL_INTERNAL_ERROR = 80, T13_AL_USER_CANCELED = 90, T13_AL_MISSING_EXTENSION = 109,
    T13_AL_UNSUPPORTED_EXTENSION = 110,
};

/* ---- key schedule and record protection ------------------------------------------- */
typedef struct {
    u16 id;
    u8  key_len, hash_len;
    const br_hash_class *hash;
    bool chacha;
    u64 max_records;                  /* rekey (KeyUpdate) before this many records */
} tls13_suite_t;
const tls13_suite_t *tls13_suite(unsigned id);      /* NULL: not one of ours */

void tls13_extract(const tls13_suite_t *s, const u8 *salt, size_t saltlen, const u8 *ikm, size_t ikmlen, u8 *out);
void tls13_expand_label(const tls13_suite_t *s, const u8 *secret, const char *label, const void *ctx, size_t ctxlen,
                        u8 *out, size_t outlen);
/* Derive-Secret for a finished transcript hash (NULL: the hash of nothing). */
void tls13_derive(const tls13_suite_t *s, const u8 *secret, const char *label, const u8 *thash, u8 *out);
/* The verify_data of a Finished message. */
void tls13_finished(const tls13_suite_t *s, const u8 *traffic_secret, const u8 *thash, u8 *out);

/* One direction of a connection. */
typedef struct {
    const tls13_suite_t *suite;       /* NULL: records are not protected yet */
    u8  secret[TLS13_MAX_HASH];
    u8  key[32], iv[12];
    u64 seq;
    br_aes_ct64_ctr_keys aes;
    br_gcm_context gcm;
} tls13_dir_t;
void tls13_dir_init(tls13_dir_t *d, const tls13_suite_t *s, const u8 *secret);
void tls13_dir_update(tls13_dir_t *d);              /* the next generation ("traffic upd") */
/* rec: header (5) + n bytes of TLSInnerPlaintext + room for the tag.  Writes the
 * header and the tag; returns the record's length. */
size_t tls13_seal(tls13_dir_t *d, u8 *rec, size_t n);
/* rec: header + n bytes (with the tag), decrypted in place.  The length of the
 * TLSInnerPlaintext, or -1 (wrong tag). */
i64 tls13_open(tls13_dir_t *d, u8 *rec, size_t n);

/* CertificateVerify: 0, BR_ERR_BAD_SIGNATURE, BR_ERR_INVALID_ALGORITHM (scheme not
 * allowed in TLS 1.3) or BR_ERR_WRONG_KEY_USAGE (scheme and key do not match). */
int tls13_verify_signature(const br_x509_pkey *pk, unsigned scheme, const u8 *thash, size_t hlen, const u8 *sig,
                           size_t siglen);

/* ---- connection ------------------------------------------------------------------- */
typedef struct {
    ssize_t (*send)(void *arg, const u8 *p, size_t n);                  /* everything, or < 0 */
    ssize_t (*recv)(void *arg, u8 *p, size_t n, int timeout_ms);        /* > 0; 0 = timeout; -CZ_ECLOSED = EOF */
    u64     (*now_ms)(void *arg);
    void    (*yield)(void *arg);                                        /* between expensive steps */
    void    *arg;
} tls13_io_t;

typedef struct {
    const char *sni;                  /* server name (DNS), NULL for an IP address */
    const br_x509_class **x509;       /* checks the certificate chain */
    const u16 *suites12;              /* TLS 1.2 suites to offer as well; NULL: TLS 1.3 only */
    size_t nsuites12;
#ifdef TLS13_TEST
    struct tls13_test *test;
#endif
} tls13_cfg_t;

#ifdef TLS13_TEST
/* Known-answer tests: replays the ClientHellos and keys of RFC 8448. */
struct tls13_test {
    const u8 *ch[2]; size_t chlen[2];
    const u8 *priv[2]; size_t privlen[2]; int group[2];
    int extra_ext;                    /* an extension those ClientHellos have and ours do not */
    u64 max_records;                  /* overrides the suite's */
};
#endif

typedef struct tls13 {
    tls13_io_t io;
    tls13_cfg_t cfg;
    const tls13_suite_t *suite;
    int group;                        /* BR_EC_* of the key exchange */
    tls13_dir_t rx, tx;
    /* errors: sticky */
    int  err;                         /* -CZ_E*, 0 = fine */
    int  br_err;                      /* BR_ERR_* with more detail, or 0 */
    int  alert_in, alert_out;         /* fatal alert received / sent, -1 = none */
    const char *why;                  /* static text, or NULL (br_err / the alerts say it) */
    bool established, rx_closed, tx_closed, ccs_sent;
    /* received record */
    u8  *rbuf;                        /* TLS13_HDR + TLS13_MAX_CIPHER */
    size_t rhave;
    const u8 *app;                    /* unread application data, in rbuf */
    size_t applen;
    u8  *hs;                          /* handshake message reassembly */
    size_t hslen, hscap, hspos;
    unsigned idle_records;            /* records without application data in a row */
    /* everything received until the ServerHello is understood (for the TLS 1.2 engine) */
    u8  *early;
    size_t earlylen;
    bool keep_early;
    /* application data to send */
    u8  *tbuf;                        /* TLS13_HDR + TLS13_MAX_PLAIN + 1 + TLS13_TAG */
    size_t tlen;
    /* handshake state */
    u8  *ch;                          /* the ClientHello message */
    size_t chlen;
    u8  random[32], session_id[32];
    u8  priv[66];
    size_t privlen;
    br_hash_compat_context th;        /* transcript */
    u8  hs_secret[TLS13_MAX_HASH];
} tls13_t;

/* Allocates the buffers.  0 or -CZ_ENOMEM. */
int  tls13_init(tls13_t *t, const tls13_io_t *io, const tls13_cfg_t *cfg);
void tls13_free(tls13_t *t);          /* wipes the secrets; does not send anything */

/* 0: connected.  TLS13_USE_12: the server chose TLS 1.2: continue with t->ch, t->random
 * and the received bytes t->early on the same connection.  Else -CZ_E*. */
#define TLS13_USE_12 1
int  tls13_handshake(tls13_t *t, int timeout_ms);
/* As cz_tls_read / cz_tls_write / cz_tls_flush. */
ssize_t tls13_read(tls13_t *t, u8 *buf, size_t n, int timeout_ms);
ssize_t tls13_write(tls13_t *t, const u8 *buf, size_t n);
int  tls13_flush(tls13_t *t);
void tls13_close(tls13_t *t);         /* flush, close_notify */
int  tls13_rekey(tls13_t *t, bool ask_peer);      /* send a KeyUpdate */
