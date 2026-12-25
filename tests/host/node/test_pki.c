/* lib/node/pki.c on the certificates run.sh makes. */
#include "pki.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *dir;
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static char *load(const char *name, size_t *n)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) { printf("no %s\n", path); exit(2); }
    char *p = malloc(1 << 20);
    *n = fread(p, 1, 1 << 20, f);
    fclose(f);
    return p;
}

typedef struct { u8 *p[8]; size_t len[8]; int n; } ders_t;
static bool keep(void *arg, const u8 *p, size_t n)
{
    ders_t *d = arg;
    d->p[d->n] = malloc(n);
    memcpy(d->p[d->n], p, n);
    d->len[d->n++] = n;
    return true;
}
static ders_t certs(const char *name)
{
    size_t n;
    ders_t d = {0};
    char *pem = load(name, &n);
    CHECK(pki_pem(pem, n, "CERTIFICATE", keep, &d) == d.n && d.n > 0);
    free(pem);
    return d;
}
static void drop(ders_t *d) { while (d->n) free(d->p[--d->n]); }

static u8 dn[512];
static size_t dnlen;
static void dn_add(void *arg, const void *p, size_t n) { (void)arg; memcpy(dn + dnlen, p, n); dnlen += n; }

/* The result of checking ca-chain.pem against ca.pem and the lists in the file crl (may be NULL). */
static unsigned verify(const char *ca, const char *crl, const char *host, i64 now, i64 *until)
{
    char name[64];
    snprintf(name, sizeof name, "%s.pem", ca);
    ders_t root = certs(name);
    snprintf(name, sizeof name, "%s-chain.pem", ca);
    ders_t chain = certs(name);
    br_x509_decoder_context dc;
    dnlen = 0;
    br_x509_decoder_init(&dc, dn_add, NULL);
    br_x509_decoder_push(&dc, root.p[0], root.len[0]);
    br_x509_trust_anchor ta = { .dn = {dn, dnlen}, .flags = BR_X509_TA_CA, .pkey = *br_x509_decoder_get_pkey(&dc) };
    pki_crl_t *lists = NULL;
    if (crl) {
        size_t n;
        char *pem = load(crl, &n);
        CHECK(pki_crl_load(pem, n, &lists));
        free(pem);
    }
    br_x509_minimal_context xc;
    br_x509_minimal_init_full(&xc, &ta, 1);
    br_x509_minimal_set_time(&xc, (u32)(now / 86400 + 719528), (u32)(now % 86400));
    pki_chain_t c;
    pki_chain_init(&c, &xc.vtable, &ta, 1, lists, now);
    const br_x509_class **v = &c.vtable;
    (*v)->start_chain(v, host);
    for (int i = 0; i < chain.n; i++) {
        (*v)->start_cert(v, (u32)chain.len[i]);
        for (size_t at = 0; at < chain.len[i]; at += 100)
            (*v)->append(v, chain.p[i] + at, CZ_MIN(chain.len[i] - at, (size_t)100));
        (*v)->end_cert(v);
    }
    unsigned rc = (*v)->end_chain(v);
    CHECK(rc || (*v)->get_pkey(v, NULL));
    if (until) *until = c.until;
    pki_chain_free(&c);
    pki_crl_free(lists);
    drop(&root);
    drop(&chain);
    return rc;
}

/* No prefix and no single damaged byte may crash the parser. */
static void damage(const char *name)
{
    size_t n;
    ders_t d = {0};
    char *pem = load(name, &n);
    CHECK(pki_pem(pem, n, "X509 CRL", keep, &d) == 1);
    CHECK(pki_pem(pem, n - 40, "X509 CRL", keep, &(ders_t){0}) == -1);
    char *text = malloc(d.len[0] * 2 + 200);
    for (size_t i = 0; i < d.len[0] * 2; i++) {
        size_t len = i < d.len[0] ? i : d.len[0];
        u8 *copy = malloc(len + 1);
        memcpy(copy, d.p[0], len);
        if (i >= d.len[0]) copy[i - d.len[0]] ^= 0xff;
        size_t k = br_pem_encode(text, copy, len, "X509 CRL", 0);
        pki_crl_t *l;
        bool ok = pki_crl_load(text, k, &l);
        CHECK(i >= d.len[0] || !ok);
        pki_crl_free(l);
        free(copy);
    }
    free(text);
    drop(&d);
    free(pem);
}

int main(int argc, char **argv)
{
    dir = argc > 1 ? argv[1] : ".";
    i64 now = time(NULL), day = 86400, until;
    for (int i = 0; i < 2; i++) {
        const char *ca = i ? "rsa" : "ec";
        char f[64];
#define F(s) (snprintf(f, sizeof f, "%s-" s, ca), f)
        CHECK(verify(ca, NULL, "good.test", now, &until) == 0);
        CHECK(until > now + 39 * day && until < now + 41 * day);         /* the leaf's */
        CHECK(verify(ca, F("empty.crl"), "good.test", now, &until) == 0);
        CHECK(until > now + 29 * day && until < now + 31 * day);         /* the list's */
        CHECK(verify(ca, F("mid-empty.crl"), "good.test", now, NULL) == 0);
        CHECK(verify(ca, F("mid-empty.crl"), "good.test", now + 35 * day, NULL) == BR_ERR_X509_EXPIRED);
        CHECK(verify(ca, F("leaf-revoked.crl"), "good.test", now, NULL) == PKI_REVOKED);
        CHECK(verify(ca, F("mid-revoked.crl"), "good.test", now, NULL) == PKI_REVOKED);
        CHECK(verify(ca, F("leaf-revoked.crl"), "bad.test", now, NULL) == BR_ERR_X509_BAD_SERVER_NAME);
        CHECK(verify(ca, NULL, "good.test", now + 45 * day, NULL) == BR_ERR_X509_EXPIRED);
        CHECK(verify(ca, NULL, "good.test", now - 9 * day, NULL) == BR_ERR_X509_EXPIRED);
        size_t n;
        pki_crl_t *l;
        char *pem = load(F("limited.crl"), &n);
        CHECK(!pki_crl_load(pem, n, &l) && !l);                          /* critical extension */
        free(pem);
        damage(F("leaf-revoked.crl"));
    }
    CHECK(verify("ec", "rsa-leaf-revoked.crl", "good.test", now, NULL) == 0);     /* another issuer's */
    CHECK(verify("ec", "fake.crl", "good.test", now, NULL) == BR_ERR_X509_NOT_TRUSTED);
    pki_crl_t *l;
    CHECK(!pki_crl_load("invalid", 7, &l) && !l);
    printf("%s: %d checks, %d failed\n", fails ? "PKI TESTS FAILED" : "ALL PKI TESTS PASSED", checks, fails);
    return fails != 0;
}
