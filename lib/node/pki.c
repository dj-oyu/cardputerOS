#if defined(CZ_OXIDE_SHELL) || defined(PKI_TEST)
#include "pki.h"
#include <stdlib.h>
#include <string.h>

#define CHAIN_MAX (128u << 10)

/* ---- PEM ------------------------------------------------------------------------- */
typedef struct {
    u8 *p;
    size_t n, cap;
    bool oom;
} buf_t;

static void append(void *arg, const void *data, size_t n)
{
    buf_t *b = arg;
    if (b->oom) return;
    if (n > b->cap - b->n) {
        size_t cap = CZ_MAX(b->cap * 2, b->n + n + 1024);
        u8 *p = realloc(b->p, cap);
        if (!p) { b->oom = true; return; }
        b->p = p;
        b->cap = cap;
    }
    if (n) memcpy(b->p + b->n, data, n);
    b->n += n;
}

static bool named(const char *have, const char *want)
{
    size_t h = strlen(have), w = strlen(want);
    return h >= w && !strcmp(have + h - w, want) && (h == w || have[h - w - 1] == ' ');
}

int pki_pem(const char *pem, size_t len, const char *name, bool (*fn)(void *, const u8 *, size_t), void *arg)
{
    br_pem_decoder_context pc;
    buf_t obj = {0};
    int count = 0;
    bool wanted = false, inside = false, ok = true, end = false;
    br_pem_decoder_init(&pc);
    while (ok) {
        if (!len) {                       /* the last line may lack its newline */
            if (end) break;
            end = true;
            pem = "\n";
            len = 1;
        }
        size_t k = br_pem_decoder_push(&pc, pem, len);
        pem += k;
        len -= k;
        switch (br_pem_decoder_event(&pc)) {
        case BR_PEM_BEGIN_OBJ:
            inside = true;
            wanted = named(br_pem_decoder_name(&pc), name);
            obj.n = 0;
            br_pem_decoder_setdest(&pc, wanted ? append : NULL, &obj);
            break;
        case BR_PEM_END_OBJ:
            if (wanted) {
                ok = !obj.oom && fn(arg, obj.p, obj.n);
                count++;
            }
            inside = wanted = false;
            break;
        case BR_PEM_ERROR:
            ok = false;
            break;
        }
    }
    if (obj.p) memset(obj.p, 0, obj.cap);  /* it may have been a key */
    free(obj.p);
    return ok && !inside ? count : -1;
}

/* ---- DER ------------------------------------------------------------------------- */
/* The next element of *in; full (may be NULL) gets it with its header. */
static bool der(pki_bytes_t *in, u8 *tag, pki_bytes_t *val, pki_bytes_t *full)
{
    const u8 *p = in->p, *e = p + in->n;
    if (e - p < 2) return false;
    *tag = *p++;
    if ((*tag & 0x1f) == 0x1f) return false;
    size_t n = *p++;
    if (n & 0x80) {
        unsigned bytes = n & 0x7f;
        if (!bytes || bytes > 3 || e - p < bytes) return false;
        for (n = 0; bytes--;) n = n << 8 | *p++;
    }
    if ((size_t)(e - p) < n) return false;
    *val = (pki_bytes_t){p, n};
    if (full) *full = (pki_bytes_t){in->p, (size_t)(p - in->p) + n};
    in->n -= (size_t)(p - in->p) + n;
    in->p = p + n;
    return true;
}

static bool der_is(pki_bytes_t *in, u8 want, pki_bytes_t *val, pki_bytes_t *full)
{
    u8 tag;
    return der(in, &tag, val, full) && tag == want;
}

static u8 peek(const pki_bytes_t *in) { return in->n ? in->p[0] : 0; }

static bool same(pki_bytes_t a, pki_bytes_t b) { return a.n == b.n && !memcmp(a.p, b.p, a.n); }

/* UTCTime or GeneralizedTime as RFC 5280 writes them: ...ssZ */
static bool der_time(pki_bytes_t *in, i64 *out)
{
    pki_bytes_t v;
    u8 tag;
    if (!der(in, &tag, &v, NULL) || (tag != 0x17 && tag != 0x18)) return false;
    unsigned digits = tag == 0x17 ? 12 : 14, d[7] = {0}, k = tag == 0x17 ? 1 : 0;
    if (v.n != digits + 1 || v.p[digits] != 'Z') return false;
    for (unsigned i = 0; i < digits; i += 2) {
        if (v.p[i] < '0' || v.p[i] > '9' || v.p[i + 1] < '0' || v.p[i + 1] > '9') return false;
        d[k++] = (v.p[i] - '0') * 10u + (v.p[i + 1] - '0');
    }
    if (tag == 0x17) d[0] = d[1] < 50 ? 20 : 19;
    i64 y = d[0] * 100 + d[1];
    unsigned m = d[2], day = d[3];
    if (m < 1 || m > 12 || day < 1 || day > 31 || d[4] > 23 || d[5] > 59 || d[6] > 60) return false;
    y -= m <= 2;                          /* days since 1970-01-01, years starting in March */
    i64 era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    i64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    i64 days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    *out = days * 86400 + d[4] * 3600 + d[5] * 60 + d[6];
    return true;
}

/* SEQUENCE { tbs, algorithm, BIT STRING }: a certificate or a list */
typedef struct { pki_bytes_t tbs, whole, alg, sig; } signed_t;

static bool der_signed(const u8 *p, size_t n, signed_t *s)
{
    pki_bytes_t in = {p, n}, body, alg;
    if (!der_is(&in, 0x30, &body, NULL) || in.n) return false;
    if (!der_is(&body, 0x30, &s->tbs, &s->whole) || !der_is(&body, 0x30, &alg, NULL) ||
        !der_is(&alg, 0x06, &s->alg, NULL) || !der_is(&body, 0x03, &s->sig, NULL) || body.n) return false;
    if (!s->sig.n || s->sig.p[0]) return false;
    s->sig.p++;
    s->sig.n--;
    return true;
}

static bool signed_by(const signed_t *s, const br_x509_pkey *key)
{
    static const struct { u8 oid[9], len, type; const br_hash_class *hash; const u8 *hash_oid; } algs[] = {
        {{0x2a,0x86,0x48,0x86,0xf7,0x0d,0x01,0x01,0x0b}, 9, BR_KEYTYPE_RSA, &br_sha256_vtable, BR_HASH_OID_SHA256},
        {{0x2a,0x86,0x48,0x86,0xf7,0x0d,0x01,0x01,0x0c}, 9, BR_KEYTYPE_RSA, &br_sha384_vtable, BR_HASH_OID_SHA384},
        {{0x2a,0x86,0x48,0x86,0xf7,0x0d,0x01,0x01,0x0d}, 9, BR_KEYTYPE_RSA, &br_sha512_vtable, BR_HASH_OID_SHA512},
        {{0x2a,0x86,0x48,0xce,0x3d,0x04,0x03,0x02}, 8, BR_KEYTYPE_EC, &br_sha256_vtable, NULL},
        {{0x2a,0x86,0x48,0xce,0x3d,0x04,0x03,0x03}, 8, BR_KEYTYPE_EC, &br_sha384_vtable, NULL},
        {{0x2a,0x86,0x48,0xce,0x3d,0x04,0x03,0x04}, 8, BR_KEYTYPE_EC, &br_sha512_vtable, NULL},
    };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(algs); i++) {
        if (s->alg.n != algs[i].len || memcmp(s->alg.p, algs[i].oid, s->alg.n)) continue;
        if (key->key_type != algs[i].type) return false;
        br_hash_compat_context h;
        u8 digest[64], found[64];
        size_t n = (algs[i].hash->desc >> BR_HASHDESC_OUT_OFF) & BR_HASHDESC_OUT_MASK;
        algs[i].hash->init(&h.vtable);
        algs[i].hash->update(&h.vtable, s->whole.p, s->whole.n);
        algs[i].hash->out(&h.vtable, digest);
        if (key->key_type == BR_KEYTYPE_EC)
            return br_ecdsa_vrfy_asn1_get_default()(&br_ec_all_m31, digest, n, &key->key.ec, s->sig.p, s->sig.n) == 1;
        return br_rsa_pkcs1_vrfy_get_default()(s->sig.p, s->sig.n, algs[i].hash_oid, n, &key->key.rsa, found) == 1 &&
               !memcmp(found, digest, n);
    }
    return false;
}

/* ---- revocation lists -------------------------------------------------------------- */
static bool crl_parse(pki_crl_t *c)
{
    signed_t s;
    pki_bytes_t v;
    if (!der_signed(c->der, c->len, &s)) return false;
    pki_bytes_t in = s.tbs;
    if (peek(&in) == 0x02 && !der_is(&in, 0x02, &v, NULL)) return false;
    if (!der_is(&in, 0x30, &v, NULL) || !der_is(&in, 0x30, &v, &c->issuer) || !der_time(&in, &c->from)) return false;
    /* A list without nextUpdate stays at 0: never current */
    if ((peek(&in) == 0x17 || peek(&in) == 0x18) && !der_time(&in, &c->until)) return false;
    if (peek(&in) == 0x30) {
        if (!der_is(&in, 0x30, &c->revoked, NULL)) return false;
        for (pki_bytes_t all = c->revoked, one; all.n;)
            if (!der_is(&all, 0x30, &one, NULL) || !der_is(&one, 0x02, &v, NULL)) return false;
    }
    if (in.n) {                           /* a critical extension limits what the list says */
        pki_bytes_t ext, one;
        if (!der_is(&in, 0xa0, &ext, NULL) || in.n || !der_is(&ext, 0x30, &v, NULL)) return false;
        while (v.n) {
            pki_bytes_t f;
            if (!der_is(&v, 0x30, &one, NULL) || !der_is(&one, 0x06, &f, NULL)) return false;
            if (peek(&one) == 0x01 && (!der_is(&one, 0x01, &f, NULL) || f.n != 1 || f.p[0])) return false;
        }
    }
    return true;
}

static bool crl_add(void *arg, const u8 *p, size_t n)
{
    pki_crl_t **list = arg, *c = calloc(1, sizeof(*c) + n);
    if (!c) return false;
    if (n) memcpy(c->der, p, n);
    c->len = n;
    c->next = *list;
    *list = c;
    return crl_parse(c);
}

bool pki_crl_load(const char *pem, size_t len, pki_crl_t **out)
{
    *out = NULL;
    if (pki_pem(pem, len, "CRL", crl_add, out) > 0) return true;
    pki_crl_free(*out);
    *out = NULL;
    return false;
}

void pki_crl_free(pki_crl_t *c)
{
    while (c) {
        pki_crl_t *next = c->next;
        free(c);
        c = next;
    }
}

/* ---- the path ---------------------------------------------------------------------- */
typedef struct {
    signed_t s;
    pki_bytes_t serial, issuer, subject;
    i64 from, until;
} cert_t;

static bool cert_parse(const u8 *p, size_t n, cert_t *c)
{
    pki_bytes_t v;
    if (!der_signed(p, n, &c->s)) return false;
    pki_bytes_t in = c->s.tbs;
    if (peek(&in) == 0xa0 && !der_is(&in, 0xa0, &v, NULL)) return false;
    return der_is(&in, 0x02, &c->serial, NULL) && der_is(&in, 0x30, &v, NULL) &&
           der_is(&in, 0x30, &v, &c->issuer) && der_is(&in, 0x30, &v, NULL) &&
           der_time(&v, &c->from) && der_time(&v, &c->until) && der_is(&in, 0x30, &v, &c->subject);
}

/* The anchor that signed s, or NULL. */
static const br_x509_trust_anchor *anchor_of(const pki_chain_t *c, pki_bytes_t issuer, const signed_t *s)
{
    for (size_t i = 0; i < c->ntas; i++) {
        pki_bytes_t dn = {c->tas[i].dn.data, c->tas[i].dn.len};
        if (same(dn, issuer) && signed_by(s, &c->tas[i].pkey)) return &c->tas[i];
    }
    return NULL;
}

static unsigned check_path(pki_chain_t *c)
{
    c->from = INT64_MIN;
    c->until = INT64_MAX;
    for (unsigned i = 0; i < c->n; i++) {
        cert_t cert, up;
        if (!cert_parse(c->cert[i], c->len[i], &cert)) return BR_ERR_X509_UNSUPPORTED;
        c->from = CZ_MAX(c->from, cert.from);
        c->until = CZ_MIN(c->until, cert.until);
        br_x509_decoder_context dc;
        const br_x509_pkey *upkey = NULL;
        if (i + 1 < c->n && cert_parse(c->cert[i + 1], c->len[i + 1], &up) && same(up.subject, cert.issuer)) {
            br_x509_decoder_init(&dc, NULL, NULL);
            br_x509_decoder_push(&dc, c->cert[i + 1], c->len[i + 1]);
            upkey = br_x509_decoder_get_pkey(&dc);
        }
        for (const pki_crl_t *l = c->crls; l; l = l->next) {
            signed_t s;
            if (!same(l->issuer, cert.issuer)) continue;
            if (!der_signed(l->der, l->len, &s) ||
                (!(upkey && signed_by(&s, upkey)) && !anchor_of(c, l->issuer, &s))) return BR_ERR_X509_NOT_TRUSTED;
            for (pki_bytes_t all = l->revoked, one, serial; all.n;)
                if (der_is(&all, 0x30, &one, NULL) && der_is(&one, 0x02, &serial, NULL)) {
                    if (same(serial, cert.serial)) return PKI_REVOKED;
                } else {
                    return BR_ERR_X509_NOT_TRUSTED;
                }
            c->from = CZ_MAX(c->from, l->from);
            c->until = CZ_MIN(c->until, l->until);
        }
        if (anchor_of(c, cert.issuer, &cert.s)) break;     /* what follows is not on the path */
    }
    return c->now < c->from || c->now > c->until ? BR_ERR_X509_EXPIRED : 0;
}

/* ---- the engine -------------------------------------------------------------------- */
static pki_chain_t *self(const br_x509_class *const *ctx) { return (pki_chain_t *)(void *)ctx; }

static void start_chain(const br_x509_class **ctx, const char *name)
{
    pki_chain_t *c = self(ctx);
    pki_chain_free(c);
    (*c->inner)->start_chain(c->inner, name);
}

static void start_cert(const br_x509_class **ctx, u32 length)
{
    pki_chain_t *c = self(ctx);
    if (c->n == PKI_CERTS || length > CHAIN_MAX - c->total || !(c->cert[c->n] = malloc(length ? length : 1)))
        c->too_big = true;
    else
        c->total += length;
    (*c->inner)->start_cert(c->inner, length);
}

static void append_cert(const br_x509_class **ctx, const unsigned char *p, size_t n)
{
    pki_chain_t *c = self(ctx);
    if (!c->too_big) {                    /* never more than start_cert announced */
        memcpy(c->cert[c->n] + c->len[c->n], p, n);
        c->len[c->n] += n;
    }
    (*c->inner)->append(c->inner, p, n);
}

static void end_cert(const br_x509_class **ctx)
{
    pki_chain_t *c = self(ctx);
    if (!c->too_big) c->n++;
    (*c->inner)->end_cert(c->inner);
}

static unsigned end_chain(const br_x509_class **ctx)
{
    pki_chain_t *c = self(ctx);
    unsigned rc = (*c->inner)->end_chain(c->inner);
    if (!rc) rc = c->too_big ? BR_ERR_X509_LIMIT_EXCEEDED : check_path(c);
    pki_chain_free(c);
    return rc;
}

static const br_x509_pkey *get_pkey(const br_x509_class *const *ctx, unsigned *usages)
{
    pki_chain_t *c = self(ctx);
    return (*c->inner)->get_pkey(c->inner, usages);
}

static const br_x509_class vtable = {
    sizeof(pki_chain_t), start_chain, start_cert, append_cert, end_cert, end_chain, get_pkey,
};

void pki_chain_init(pki_chain_t *c, const br_x509_class **inner, const br_x509_trust_anchor *tas, size_t ntas,
                    const pki_crl_t *crls, i64 now)
{
    *c = (pki_chain_t){ .vtable = &vtable, .inner = inner, .tas = tas, .ntas = ntas, .crls = crls, .now = now };
}

void pki_chain_free(pki_chain_t *c)
{
    for (unsigned i = 0; i < PKI_CERTS; i++) {
        free(c->cert[i]);
        c->cert[i] = NULL;
        c->len[i] = 0;
    }
    c->n = 0;
    c->total = 0;
    c->too_big = false;
}
#endif
