/* Certificates for lib/node/tls.c: PEM files, and certificate revocation lists, which BearSSL's
 * X.509 engine does not know.  Portable (BearSSL only): tests/host/node checks it. */
#pragma once
#include <cz/types.h>
#include <bearssl.h>

/* Call fn for every PEM object named `name` or ending in " name" (DER bytes).  The number of
 * objects, or -1: damaged text, no memory, or fn returned false. */
int pki_pem(const char *pem, size_t len, const char *name, bool (*fn)(void *arg, const u8 *der, size_t n), void *arg);

typedef struct { const u8 *p; size_t n; } pki_bytes_t;

typedef struct pki_crl {
    struct pki_crl *next;
    pki_bytes_t issuer, revoked;      /* in der */
    i64 from, until;
    size_t len;
    u8 der[];
} pki_crl_t;

/* All lists of a PEM text; false (and *out NULL) unless every one of them is understood. */
bool pki_crl_load(const char *pem, size_t len, pki_crl_t **out);
void pki_crl_free(pki_crl_t *c);

/* An X.509 engine around another one (inner): once that has accepted the chain, no certificate on
 * the path to the trust anchor may be revoked.  A list counts for the certificates of its issuer;
 * it must be signed by that issuer and be current. */
#define PKI_REVOKED 1000              /* end_chain: beside BearSSL's codes */
#define PKI_CERTS   16
typedef struct {
    const br_x509_class *vtable;
    const br_x509_class **inner;
    const br_x509_trust_anchor *tas;
    size_t ntas;
    const pki_crl_t *crls;
    i64 now;
    i64 from, until;                  /* out: the path and its lists are valid from .. until */
    u8 *cert[PKI_CERTS];
    size_t len[PKI_CERTS], total;
    unsigned n;
    bool too_big;
} pki_chain_t;
void pki_chain_init(pki_chain_t *c, const br_x509_class **inner, const br_x509_trust_anchor *tas, size_t ntas,
                    const pki_crl_t *crls, i64 now);
void pki_chain_free(pki_chain_t *c);
