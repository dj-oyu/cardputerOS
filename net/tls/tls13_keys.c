/* TLS 1.3 key schedule (RFC 8446 7), record protection (5.2) and the
 * signature of CertificateVerify (4.4.3).  Portable.
 *
 * ChaCha20 is lib/crypto's (NEON through GCC vectors), everything else
 * BearSSL's constant-time code. */
#include <cz/crypto.h>
#include <string.h>
#include "tls13.h"

/* AES-GCM: RFC 8446 5.5 allows 2^24.5 full records per key; ChaCha20-Poly1305
 * has no practical limit. */
static const tls13_suite_t suites[] = {
    { 0x1303, 32, 32, &br_sha256_vtable, true, 1ull << 48 },
    { 0x1301, 16, 32, &br_sha256_vtable, false, 1ull << 23 },
    { 0x1302, 32, 48, &br_sha384_vtable, false, 1ull << 23 },
};

const tls13_suite_t *tls13_suite(unsigned id)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(suites); i++)
        if (suites[i].id == id)
            return &suites[i];
    return NULL;
}

/* ---- HKDF ------------------------------------------------------------------------- */
static void hmac(const br_hash_class *h, const u8 *key, size_t klen, const void *a, size_t alen, const void *b,
                 size_t blen, u8 *out)
{
    br_hmac_key_context kc;
    br_hmac_context hc;
    br_hmac_key_init(&kc, h, key, klen);
    br_hmac_init(&hc, &kc, 0);
    br_hmac_update(&hc, a, alen);
    if (blen)
        br_hmac_update(&hc, b, blen);
    br_hmac_out(&hc, out);
    cz_secure_zero(&kc, sizeof(kc));
    cz_secure_zero(&hc, sizeof(hc));
}

void tls13_extract(const tls13_suite_t *s, const u8 *salt, size_t saltlen, const u8 *ikm, size_t ikmlen, u8 *out)
{
    static const u8 zeros[TLS13_MAX_HASH];
    if (!salt) {
        salt = zeros;
        saltlen = s->hash_len;
    }
    if (!ikm) {
        ikm = zeros;
        ikmlen = s->hash_len;
    }
    hmac(s->hash, salt, saltlen, ikm, ikmlen, NULL, 0, out);
}

void tls13_expand_label(const tls13_suite_t *s, const u8 *secret, const char *label, const void *ctx, size_t ctxlen,
                        u8 *out, size_t outlen)
{
    /* HkdfLabel, then the block counter of HKDF-Expand; no caller needs more
     * than one block (outlen <= hash_len) */
    u8 info[2 + 1 + 6 + 12 + 1 + TLS13_MAX_HASH + 1], t[TLS13_MAX_HASH];
    size_t ll = strlen(label), n = 0;
    if (ll > 12 || ctxlen > TLS13_MAX_HASH || outlen > s->hash_len) {
        memset(out, 0, outlen);
        return;
    }
    info[n++] = (u8)(outlen >> 8);
    info[n++] = (u8)outlen;
    info[n++] = (u8)(6 + ll);
    memcpy(info + n, "tls13 ", 6);
    memcpy(info + n + 6, label, ll);
    n += 6 + ll;
    info[n++] = (u8)ctxlen;
    if (ctxlen)
        memcpy(info + n, ctx, ctxlen);
    n += ctxlen;
    info[n++] = 1;
    hmac(s->hash, secret, s->hash_len, info, n, NULL, 0, t);
    memcpy(out, t, outlen);
    cz_secure_zero(t, sizeof(t));
}

void tls13_derive(const tls13_suite_t *s, const u8 *secret, const char *label, const u8 *thash, u8 *out)
{
    u8 empty[TLS13_MAX_HASH];
    if (!thash) {
        br_hash_compat_context hc;
        s->hash->init(&hc.vtable);
        s->hash->out(&hc.vtable, empty);
        thash = empty;
    }
    tls13_expand_label(s, secret, label, thash, s->hash_len, out, s->hash_len);
}

void tls13_finished(const tls13_suite_t *s, const u8 *traffic_secret, const u8 *thash, u8 *out)
{
    u8 fk[TLS13_MAX_HASH];
    tls13_expand_label(s, traffic_secret, "finished", NULL, 0, fk, s->hash_len);
    hmac(s->hash, fk, s->hash_len, thash, s->hash_len, NULL, 0, out);
    cz_secure_zero(fk, sizeof(fk));
}

/* ---- record protection ------------------------------------------------------------ */
void tls13_dir_init(tls13_dir_t *d, const tls13_suite_t *s, const u8 *secret)
{
    if (secret != d->secret)
        memcpy(d->secret, secret, s->hash_len);
    d->suite = s;
    d->seq = 0;
    tls13_expand_label(s, d->secret, "key", NULL, 0, d->key, s->key_len);
    tls13_expand_label(s, d->secret, "iv", NULL, 0, d->iv, sizeof(d->iv));
    if (!s->chacha) {
        br_aes_ct64_ctr_init(&d->aes, d->key, s->key_len);
        br_gcm_init(&d->gcm, &d->aes.vtable, br_ghash_ctmul64);
    }
}

void tls13_dir_update(tls13_dir_t *d)
{
    u8 next[TLS13_MAX_HASH];
    tls13_expand_label(d->suite, d->secret, "traffic upd", NULL, 0, next, d->suite->hash_len);
    tls13_dir_init(d, d->suite, next);
    cz_secure_zero(next, sizeof(next));
}

/* BearSSL's ChaCha20 interface (96-bit nonce, 32-bit counter) on lib/crypto's
 * (64-bit counter in state words 12-13): the first nonce word is the counter's
 * upper half; a record never carries the lower one over. */
static uint32_t chacha_run(const void *key, const void *iv, uint32_t cc, void *data, size_t len)
{
    const u8 *n = iv;
    u32 hi = (u32)n[0] | (u32)n[1] << 8 | (u32)n[2] << 16 | (u32)n[3] << 24;
    if (len)
        cz_chacha20_djb(data, data, len, key, n + 4, (u64)hi << 32 | cc);
    return cc + (u32)((len + 63) >> 6);
}

static void crypt(tls13_dir_t *d, const u8 *hdr, u8 *data, size_t n, u8 tag[16], bool encrypt)
{
    u8 nonce[12];
    memcpy(nonce, d->iv, 12);
    for (int i = 0; i < 8; i++)
        nonce[4 + i] ^= (u8)(d->seq >> (56 - 8 * i));
    d->seq++;
    if (d->suite->chacha) {
        br_poly1305_run poly = br_poly1305_ctmulq_get();
        if (!poly)
            poly = &br_poly1305_ctmul_run;
        poly(d->key, nonce, data, n, hdr, TLS13_HDR, tag, chacha_run, encrypt);
    } else {
        br_gcm_reset(&d->gcm, nonce, sizeof(nonce));
        br_gcm_aad_inject(&d->gcm, hdr, TLS13_HDR);
        br_gcm_flip(&d->gcm);
        br_gcm_run(&d->gcm, encrypt, data, n);
        br_gcm_get_tag(&d->gcm, tag);
    }
}

size_t tls13_seal(tls13_dir_t *d, u8 *rec, size_t n)
{
    size_t len = n + TLS13_TAG;
    rec[0] = T13_REC_APPDATA;
    rec[1] = 3;
    rec[2] = 3;
    rec[3] = (u8)(len >> 8);
    rec[4] = (u8)len;
    crypt(d, rec, rec + TLS13_HDR, n, rec + TLS13_HDR + n, true);
    return TLS13_HDR + len;
}

i64 tls13_open(tls13_dir_t *d, u8 *rec, size_t n)
{
    u8 tag[TLS13_TAG];
    if (n < TLS13_TAG)
        return -1;
    n -= TLS13_TAG;
    crypt(d, rec, rec + TLS13_HDR, n, tag, false);
    int ok = cz_ct_memeq(tag, rec + TLS13_HDR + n, TLS13_TAG);
    return ok ? (i64)n : -1;
}

/* ---- CertificateVerify ------------------------------------------------------------ */
/* The schemes TLS 1.3 allows in CertificateVerify, of those we offer. */
static const struct { u16 scheme; u8 key_type; u8 curve; const br_hash_class *hash; } schemes[] = {
    { 0x0403, BR_KEYTYPE_EC, BR_EC_secp256r1, &br_sha256_vtable },
    { 0x0503, BR_KEYTYPE_EC, BR_EC_secp384r1, &br_sha384_vtable },
    { 0x0603, BR_KEYTYPE_EC, BR_EC_secp521r1, &br_sha512_vtable },
    { 0x0804, BR_KEYTYPE_RSA, 0, &br_sha256_vtable },
    { 0x0805, BR_KEYTYPE_RSA, 0, &br_sha384_vtable },
    { 0x0806, BR_KEYTYPE_RSA, 0, &br_sha512_vtable },
};

int tls13_verify_signature(const br_x509_pkey *pk, unsigned scheme, const u8 *thash, size_t hlen, const u8 *sig,
                           size_t siglen)
{
    static const char ctx[] = "TLS 1.3, server CertificateVerify";       /* the NUL is part of it */
    size_t i;
    for (i = 0; i < CZ_ARRAY_SIZE(schemes); i++)
        if (schemes[i].scheme == scheme)
            break;
    if (i == CZ_ARRAY_SIZE(schemes))
        return BR_ERR_INVALID_ALGORITHM;
    if ((pk->key_type & 0x0f) != schemes[i].key_type ||
        (schemes[i].key_type == BR_KEYTYPE_EC && pk->key.ec.curve != schemes[i].curve))
        return BR_ERR_WRONG_KEY_USAGE;
    const br_hash_class *h = schemes[i].hash;
    size_t dlen = (h->desc >> BR_HASHDESC_OUT_OFF) & BR_HASHDESC_OUT_MASK;
    u8 pad[64], digest[64];
    br_hash_compat_context hc;
    memset(pad, 0x20, sizeof(pad));
    h->init(&hc.vtable);
    h->update(&hc.vtable, pad, sizeof(pad));
    h->update(&hc.vtable, ctx, sizeof(ctx));
    h->update(&hc.vtable, thash, hlen);
    h->out(&hc.vtable, digest);
    u32 ok;
    if (schemes[i].key_type == BR_KEYTYPE_EC)
        ok = br_ecdsa_vrfy_asn1_get_default()(&br_ec_all_m31, digest, dlen, &pk->key.ec, sig, siglen);
    else     /* RSASSA-PSS, MGF1 with the same hash, salt as long as the hash (4.2.3) */
        ok = br_rsa_pss_vrfy_get_default()(sig, siglen, h, h, digest, dlen, &pk->key.rsa);
    return ok ? 0 : BR_ERR_BAD_SIGNATURE;
}
