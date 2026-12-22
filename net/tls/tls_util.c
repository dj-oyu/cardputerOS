/* net/tls helpers: the accept-anything X.509 engine (CZ_TLS_INSECURE), the
 * IP address check (servers addressed by IP), cipher suite names, the
 * elliptic curve implementation. */
#include <cz/kernel.h>
#include <stdlib.h>
#include <string.h>
#include "tls_priv.h"

/* ---- X.509 engine that checks nothing -------------------------------------------- */
static void xa_start_chain(const br_x509_class **ctx, const char *server_name)
{
    (void)server_name;
    tls_x509_any_t *x = (tls_x509_any_t *)(void *)ctx;
    x->ncert = 0;
    x->err = BR_ERR_X509_EMPTY_CHAIN;
}

static void xa_start_cert(const br_x509_class **ctx, uint32_t length)
{
    (void)length;
    tls_x509_any_t *x = (tls_x509_any_t *)(void *)ctx;
    if (x->ncert == 0)
        br_x509_decoder_init(&x->dc, NULL, NULL);
}

static void xa_append(const br_x509_class **ctx, const unsigned char *buf, size_t len)
{
    tls_x509_any_t *x = (tls_x509_any_t *)(void *)ctx;
    if (x->ncert == 0)
        br_x509_decoder_push(&x->dc, buf, len);
}

static void xa_end_cert(const br_x509_class **ctx)
{
    tls_x509_any_t *x = (tls_x509_any_t *)(void *)ctx;
    if (x->ncert++ == 0) {
        const br_x509_pkey *pk = br_x509_decoder_get_pkey(&x->dc);
        if (pk) {
            x->pkey = *pk;                /* points into dc, which lives in x */
            x->err = 0;
        } else {
            int e = br_x509_decoder_last_error(&x->dc);
            x->err = e ? e : BR_ERR_X509_UNSUPPORTED;
        }
    }
}

static unsigned xa_end_chain(const br_x509_class **ctx)
{
    tls_x509_any_t *x = (tls_x509_any_t *)(void *)ctx;
    return (unsigned)x->err;
}

static const br_x509_pkey *xa_get_pkey(const br_x509_class *const *ctx, unsigned *usages)
{
    tls_x509_any_t *x = (tls_x509_any_t *)(void *)ctx;
    if (x->err)
        return NULL;
    if (usages)
        *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
    return &x->pkey;
}

/* ---- the IP address check -------------------------------------------------------- */
/* One DER TLV at *p (before e): its tag and contents; *p moves past it. */
static bool der_tlv(const u8 **p, const u8 *e, u8 *tag, const u8 **val, size_t *vlen)
{
    const u8 *q = *p;
    if (e - q < 2)
        return false;
    *tag = *q++;
    if ((*tag & 0x1f) == 0x1f)
        return false;                     /* multi-byte tags do not occur here */
    size_t l = *q++;
    if (l & 0x80) {
        int n = (int)(l & 0x7f);
        if (n == 0 || n > 3 || e - q < n)
            return false;
        for (l = 0; n--;)
            l = l << 8 | *q++;
    }
    if ((size_t)(e - q) < l)
        return false;
    *val = q;
    *vlen = l;
    *p = q + l;
    return true;
}

bool tls_cert_has_ip(const u8 *der, size_t len, const u8 *ip, size_t iplen)
{
    static const u8 oid_san[] = { 0x55, 0x1d, 0x11 };          /* 2.5.29.17 */
    const u8 *p = der, *v;
    size_t vl;
    u8 tag;
    /* Certificate ::= SEQUENCE { tbsCertificate SEQUENCE {...}, ... } */
    if (!der_tlv(&p, der + len, &tag, &v, &vl) || tag != 0x30)
        return false;
    p = v;
    if (!der_tlv(&p, v + vl, &tag, &v, &vl) || tag != 0x30)
        return false;
    const u8 *tp = v, *te = v + vl;
    while (tp < te) {                     /* version, serial, ..., [3] extensions */
        if (!der_tlv(&tp, te, &tag, &v, &vl))
            return false;
        if (tag != 0xa3)
            continue;
        const u8 *xp = v, *xe = v + vl;
        if (!der_tlv(&xp, xe, &tag, &v, &vl) || tag != 0x30)
            return false;
        const u8 *ep = v, *ee = v + vl;
        while (ep < ee) {                 /* Extension ::= SEQUENCE { OID, [BOOLEAN], OCTET STRING } */
            const u8 *f, *ov, *fe;
            size_t fl, ol;
            if (!der_tlv(&ep, ee, &tag, &f, &fl) || tag != 0x30)
                return false;
            fe = f + fl;
            if (!der_tlv(&f, fe, &tag, &ov, &ol) || tag != 0x06)
                return false;
            if (ol != sizeof(oid_san) || memcmp(ov, oid_san, sizeof(oid_san)))
                continue;
            if (!der_tlv(&f, fe, &tag, &v, &vl))
                return false;
            if (tag == 0x01 && !der_tlv(&f, fe, &tag, &v, &vl))
                return false;
            if (tag != 0x04)
                return false;
            const u8 *gp = v, *ge = v + vl;
            if (!der_tlv(&gp, ge, &tag, &v, &vl) || tag != 0x30)
                return false;
            const u8 *np = v, *ne = v + vl;
            while (np < ne) {             /* GeneralName; iPAddress is [7] IMPLICIT OCTET STRING */
                if (!der_tlv(&np, ne, &tag, &v, &vl))
                    return false;
                if (tag == 0x87 && vl == iplen && !memcmp(v, ip, iplen))
                    return true;
            }
            return false;                 /* one subjectAltName per certificate */
        }
        return false;
    }
    return false;
}

static void xi_start_chain(const br_x509_class **ctx, const char *server_name)
{
    (void)server_name;
    tls_x509_ip_t *x = (tls_x509_ip_t *)(void *)ctx;
    x->ncert = 0;
    x->len = 0;
    x->too_big = false;
    (*x->inner)->start_chain(x->inner, NULL);          /* chain only: no DNS name to match */
}

static void xi_start_cert(const br_x509_class **ctx, uint32_t length)
{
    tls_x509_ip_t *x = (tls_x509_ip_t *)(void *)ctx;
    if (x->ncert == 0) {
        x->len = 0;
        if (length > TLS_IPCERT_MAX) {
            x->too_big = true;
        } else if (length > x->cap) {
            free(x->cert);
            x->cert = malloc(length);
            x->cap = x->cert ? length : 0;
            x->too_big = !x->cert;
        }
    }
    (*x->inner)->start_cert(x->inner, length);
}

static void xi_append(const br_x509_class **ctx, const unsigned char *buf, size_t len)
{
    tls_x509_ip_t *x = (tls_x509_ip_t *)(void *)ctx;
    if (x->ncert == 0 && !x->too_big) {
        if (len > x->cap - x->len)
            x->too_big = true;
        else {
            memcpy(x->cert + x->len, buf, len);
            x->len += (u32)len;
        }
    }
    (*x->inner)->append(x->inner, buf, len);
}

static void xi_end_cert(const br_x509_class **ctx)
{
    tls_x509_ip_t *x = (tls_x509_ip_t *)(void *)ctx;
    x->ncert++;
    (*x->inner)->end_cert(x->inner);
}

static unsigned xi_end_chain(const br_x509_class **ctx)
{
    tls_x509_ip_t *x = (tls_x509_ip_t *)(void *)ctx;
    unsigned r = (*x->inner)->end_chain(x->inner);
    if (r == 0 && (x->too_big || !x->cert || !tls_cert_has_ip(x->cert, x->len, x->ip, x->iplen)))
        r = BR_ERR_X509_BAD_SERVER_NAME;
    free(x->cert);
    x->cert = NULL;
    x->cap = x->len = 0;
    return r;
}

static const br_x509_pkey *xi_get_pkey(const br_x509_class *const *ctx, unsigned *usages)
{
    tls_x509_ip_t *x = (tls_x509_ip_t *)(void *)ctx;
    return (*x->inner)->get_pkey(x->inner, usages);
}

static const br_x509_class xi_vtable = {
    sizeof(tls_x509_ip_t), xi_start_chain, xi_start_cert, xi_append, xi_end_cert, xi_end_chain, xi_get_pkey,
};

void tls_x509_ip_init(tls_x509_ip_t *x, const br_x509_class **inner, const u8 *ip, size_t iplen)
{
    memset(x, 0, sizeof(*x));
    x->vtable = &xi_vtable;
    x->inner = inner;
    x->iplen = (u8)iplen;
    memcpy(x->ip, ip, iplen);
}

void tls_x509_ip_free(tls_x509_ip_t *x)
{
    free(x->cert);
    x->cert = NULL;
    x->cap = x->len = 0;
}

static const br_x509_class xa_vtable = {
    sizeof(tls_x509_any_t),
    xa_start_chain,
    xa_start_cert,
    xa_append,
    xa_end_cert,
    xa_end_chain,
    xa_get_pkey,
};

void tls_x509_any_init(tls_x509_any_t *x)
{
    memset(x, 0, sizeof(*x));
    x->vtable = &xa_vtable;
}

int tls_time_any(void *ctx, uint32_t nbd, uint32_t nbs, uint32_t nad, uint32_t nas)
{
    (void)ctx;
    (void)nbd;
    (void)nbs;
    (void)nad;
    (void)nas;
    return 0;
}

/* ---- names ------------------------------------------------------------------------- */
static const struct { u16 id; const char *name; } suite_names[] = {
    { 0x1301, "TLS_AES_128_GCM_SHA256" },
    { 0x1302, "TLS_AES_256_GCM_SHA384" },
    { 0x1303, "TLS_CHACHA20_POLY1305_SHA256" },
    { BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, "ECDHE-ECDSA-CHACHA20-POLY1305" },
    { BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256, "ECDHE-RSA-CHACHA20-POLY1305" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, "ECDHE-ECDSA-AES128-GCM-SHA256" },
    { BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, "ECDHE-RSA-AES128-GCM-SHA256" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, "ECDHE-ECDSA-AES256-GCM-SHA384" },
    { BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384, "ECDHE-RSA-AES256-GCM-SHA384" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_128_CCM, "ECDHE-ECDSA-AES128-CCM" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_256_CCM, "ECDHE-ECDSA-AES256-CCM" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, "ECDHE-ECDSA-AES128-SHA256" },
    { BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256, "ECDHE-RSA-AES128-SHA256" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384, "ECDHE-ECDSA-AES256-SHA384" },
    { BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384, "ECDHE-RSA-AES256-SHA384" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA, "ECDHE-ECDSA-AES128-SHA" },
    { BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA, "ECDHE-RSA-AES128-SHA" },
    { BR_TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA, "ECDHE-ECDSA-AES256-SHA" },
    { BR_TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA, "ECDHE-RSA-AES256-SHA" },
    { BR_TLS_RSA_WITH_AES_128_GCM_SHA256, "RSA-AES128-GCM-SHA256" },
    { BR_TLS_RSA_WITH_AES_256_GCM_SHA384, "RSA-AES256-GCM-SHA384" },
    { BR_TLS_RSA_WITH_AES_128_CBC_SHA256, "RSA-AES128-SHA256" },
    { BR_TLS_RSA_WITH_AES_256_CBC_SHA256, "RSA-AES256-SHA256" },
    { BR_TLS_RSA_WITH_AES_128_CBC_SHA, "RSA-AES128-SHA" },
    { BR_TLS_RSA_WITH_AES_256_CBC_SHA, "RSA-AES256-SHA" },
};

const char *tls_suite_name(unsigned suite)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(suite_names); i++)
        if (suite_names[i].id == suite)
            return suite_names[i].name;
    return "?";
}

/* br_ec_all_m31 picks the 64-bit P-256 and X25519 code itself when the
 * compiler has __int128 (BR_INT128, aarch64 GCC); P-384 / P-521 use i31. */
const br_ec_impl *tls_ec_impl(void) { return &br_ec_all_m31; }
