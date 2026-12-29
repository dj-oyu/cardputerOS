/* net/tls internals. */
#pragma once
#include <cz/types.h>
#include <cz/tls.h>
#include <bearssl.h>

#define TLS_CA_DIR "/sd/system/certs"
/* 2025-01-01: a wall clock before this has not been set (no RTC time, no NTP yet) */
#define TLS_MIN_SANE_TIME 1735689600

/* Trust anchors (ca.c): loaded on first use, shared, read-only afterwards. */
int  tls_ca_get(const br_x509_trust_anchor **tas, size_t *n);   /* then tls_ca_put() */
void tls_ca_put(void);
/* Parse PEM or DER certificates into trust anchors (appended to *tas). */
int  tls_ca_parse(const void *data, size_t len, br_x509_trust_anchor **tas, size_t *n, size_t *cap);
void tls_ca_free(br_x509_trust_anchor *tas, size_t n);

/* An X.509 "engine" that accepts any chain: the server's key from the first
 * certificate, nothing checked (CZ_TLS_INSECURE). */
typedef struct {
    const br_x509_class *vtable;
    br_x509_decoder_context dc;
    br_x509_pkey pkey;
    unsigned ncert;
    int err;
} tls_x509_any_t;
void tls_x509_any_init(tls_x509_any_t *x);
/* A server addressed by its IP address: BearSSL's minimal engine (inner)
 * validates the chain without a name, and this wrapper then requires the
 * address among the iPAddress entries of the server certificate's
 * subjectAltName (RFC 6125 6.2; a DNS name or CN that spells the address does
 * not count, as in browsers).  The server certificate is kept while the
 * chain is read (malloc'd, at most TLS_IPCERT_MAX bytes; tls_x509_ip_free). */
#define TLS_IPCERT_MAX (16 * 1024)
typedef struct {
    const br_x509_class *vtable;
    const br_x509_class **inner;
    u8   ip[16];
    u8   iplen;                       /* 4 or 16 */
    u8  *cert;
    u32  len, cap;
    unsigned ncert;
    bool too_big;
} tls_x509_ip_t;
void tls_x509_ip_init(tls_x509_ip_t *x, const br_x509_class **inner, const u8 *ip, size_t iplen);
void tls_x509_ip_free(tls_x509_ip_t *x);
/* Does the DER certificate list ip (iplen 4 or 16) in its subjectAltName? (portable) */
bool tls_cert_has_ip(const u8 *der, size_t len, const u8 *ip, size_t iplen);

/* br_x509_time_check that accepts every date (CZ_TLS_NO_TIME). */
int  tls_time_any(void *ctx, uint32_t nbd, uint32_t nbs, uint32_t nad, uint32_t nas);

const char *tls_suite_name(unsigned suite);
const char *tls_errstr(int br_err, char *buf, size_t n);
/* The elliptic curve code: P-256 and X25519 with the 64-bit implementations
 * (__int128), P-384 / P-521 with i31. */
const br_ec_impl *tls_ec_impl(void);
/* Like br_ecdsa_vrfy, br_rsa_pkcs1_vrfy and br_rsa_pss_vrfy (one hash).  All of these compute on another core if they can, so
 * they may let other threads run. */
uint32_t tls_ecdsa_vrfy(const br_ec_impl *impl, const void *hash, size_t hlen, const br_ec_public_key *pk, const void *sig, size_t slen);
uint32_t tls_rsa_vrfy(const unsigned char *x, size_t xlen, const unsigned char *oid, size_t hlen, const br_rsa_public_key *pk, unsigned char *out);
uint32_t tls_pss_vrfy(const unsigned char *x, size_t xlen, const br_hash_class *h, const void *hash, size_t salt, const br_rsa_public_key *pk);

/* For the connection pool of http.c. */
cz_sock_t *tls_sock(cz_tls_t *t);
bool tls_idle(cz_tls_t *t);               /* usable, and no unread data in the TLS layer */
/* http.c: close every idle pooled connection (the trust anchors changed). */
void http_pool_flush(void);
