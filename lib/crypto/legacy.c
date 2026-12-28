/* SHA-1, SHA-384, AES decryption / CBC / GCM, RSA, ECDSA and ECDH (cz/crypto.h)
 * as thin wrappers around BearSSL (third_party/bearssl, MIT).  BearSSL's
 * code is constant time; the 64-bit implementations are used where the
 * compiler has __int128 (RSA "i62", P-256 "m64"), else the i31 ones. */
#include <cz/crypto.h>
#include <string.h>
#include <bearssl.h>
#include "crypto_internal.h"

#ifndef CZ_EAUTH
#define CZ_EAUTH 201
#define CZ_EINVAL 22
#define CZ_ENOMEM 12
#endif

_Static_assert(sizeof(cz_sha1_ctx) >= sizeof(br_sha1_context), "cz_sha1_ctx too small");
_Static_assert(sizeof(cz_sha384_ctx) >= sizeof(br_sha384_context), "cz_sha384_ctx too small");
_Static_assert(sizeof(((cz_aes_ctx *)0)->rk) == sizeof(((br_aes_ct64_cbcdec_keys *)0)->skey), "aes key size");

/* ---- hashes ------------------------------------------------------------------------ */
void cz_sha1_init(cz_sha1_ctx *c) { br_sha1_init((br_sha1_context *)c); }
void cz_sha1_update(cz_sha1_ctx *c, const void *d, size_t n) { br_sha1_update((br_sha1_context *)c, d, n); }
void cz_sha1_final(cz_sha1_ctx *c, uint8_t out[20])
{
    br_sha1_out((br_sha1_context *)c, out);
    cz_secure_zero(c, sizeof(*c));
}
void cz_sha1(const void *data, size_t len, uint8_t out[20])
{
    cz_sha1_ctx c;
    cz_sha1_init(&c);
    cz_sha1_update(&c, data, len);
    cz_sha1_final(&c, out);
}

void cz_sha384_init(cz_sha384_ctx *c) { br_sha384_init((br_sha384_context *)c); }
void cz_sha384_update(cz_sha384_ctx *c, const void *d, size_t n) { br_sha384_update((br_sha384_context *)c, d, n); }
void cz_sha384_final(cz_sha384_ctx *c, uint8_t out[48])
{
    br_sha384_out((br_sha384_context *)c, out);
    cz_secure_zero(c, sizeof(*c));
}
void cz_sha384(const void *data, size_t len, uint8_t out[48])
{
    cz_sha384_ctx c;
    cz_sha384_init(&c);
    cz_sha384_update(&c, data, len);
    cz_sha384_final(&c, out);
}

size_t cz_hash_len(int hash)
{
    switch (hash) {
    case CZ_HASH_SHA1: return 20;
    case CZ_HASH_SHA256: return 32;
    case CZ_HASH_SHA384: return 48;
    case CZ_HASH_SHA512: return 64;
    default: return 0;
    }
}

static const br_hash_class *hash_class(int hash)
{
    switch (hash) {
    case CZ_HASH_SHA1: return &br_sha1_vtable;
    case CZ_HASH_SHA256: return &br_sha256_vtable;
    case CZ_HASH_SHA384: return &br_sha384_vtable;
    case CZ_HASH_SHA512: return &br_sha512_vtable;
    default: return NULL;
    }
}

static const unsigned char *hash_oid(int hash)
{
    switch (hash) {
    case CZ_HASH_SHA1: return BR_HASH_OID_SHA1;
    case CZ_HASH_SHA256: return BR_HASH_OID_SHA256;
    case CZ_HASH_SHA384: return BR_HASH_OID_SHA384;
    case CZ_HASH_SHA512: return BR_HASH_OID_SHA512;
    default: return NULL;
    }
}

/* ---- AES ----------------------------------------------------------------------------- */
/* cz_aes_ctx holds BearSSL's compressed aes_ct64 key schedule (aes.c), the
 * same one the ct64 CBC decryptor uses. */
static void dec_keys(br_aes_ct64_cbcdec_keys *k, const cz_aes_ctx *c)
{
    k->vtable = &br_aes_ct64_cbcdec_vtable;
    memcpy(k->skey, c->rk, sizeof(k->skey));
    k->num_rounds = (unsigned)c->rounds;
}

void cz_aes_decrypt_block(const cz_aes_ctx *c, const uint8_t in[16], uint8_t out[16])
{
    br_aes_ct64_cbcdec_keys k;
    uint8_t iv[16] = { 0 };
    dec_keys(&k, c);
    memmove(out, in, 16);
    br_aes_ct64_cbcdec_run(&k, iv, out, 16);
    cz_secure_zero(&k, sizeof(k));
}

void cz_aes_cbc_decrypt(const cz_aes_ctx *c, uint8_t iv[16], uint8_t *out, const uint8_t *in, size_t len)
{
    br_aes_ct64_cbcdec_keys k;
    dec_keys(&k, c);
    len &= ~(size_t)15;
    if (out != in)
        memmove(out, in, len);
    br_aes_ct64_cbcdec_run(&k, iv, out, len);
    cz_secure_zero(&k, sizeof(k));
}

void cz_aes_cbc_encrypt(const cz_aes_ctx *c, uint8_t iv[16], uint8_t *out, const uint8_t *in, size_t len)
{
    uint8_t x[16];
    len &= ~(size_t)15;
    for (size_t o = 0; o < len; o += 16) {
        for (int i = 0; i < 16; i++)
            x[i] = in[o + i] ^ iv[i];
        cz_aes_encrypt_block(c, x, iv);
        memcpy(out + o, iv, 16);
    }
    cz_secure_zero(x, sizeof(x));
}

static int gcm(const uint8_t *key, size_t keylen, const uint8_t *iv, size_t ivlen, const void *aad, size_t aadlen,
               uint8_t *data, size_t len, uint8_t *tag, bool encrypt)
{
    if (keylen != 16 && keylen != 24 && keylen != 32)
        return -CZ_EINVAL;
    br_aes_ct64_ctr_keys bc;
    br_gcm_context gc;
    br_aes_ct64_ctr_init(&bc, key, keylen);
    br_gcm_init(&gc, &bc.vtable, br_ghash_ctmul64);
    br_gcm_reset(&gc, iv, ivlen);
    br_gcm_aad_inject(&gc, aad, aadlen);
    br_gcm_flip(&gc);
    br_gcm_run(&gc, encrypt, data, len);
    int r = 0;
    if (encrypt)
        br_gcm_get_tag(&gc, tag);
    else
        r = br_gcm_check_tag(&gc, tag) ? 0 : -CZ_EAUTH;
    cz_secure_zero(&bc, sizeof(bc));
    cz_secure_zero(&gc, sizeof(gc));
    return r;
}

int cz_aes_gcm_encrypt(const uint8_t *key, size_t keylen, const uint8_t *iv, size_t ivlen, const void *aad,
                       size_t aadlen, uint8_t *data, size_t len, uint8_t tag[16])
{
    return gcm(key, keylen, iv, ivlen, aad, aadlen, data, len, tag, true);
}

int cz_aes_gcm_decrypt(const uint8_t *key, size_t keylen, const uint8_t *iv, size_t ivlen, const void *aad,
                       size_t aadlen, uint8_t *data, size_t len, const uint8_t tag[16])
{
    return gcm(key, keylen, iv, ivlen, aad, aadlen, data, len, (uint8_t *)(uintptr_t)tag, false);
}

/* ---- RSA ----------------------------------------------------------------------------- */
static void pub_key(br_rsa_public_key *pk, const cz_rsa_pub_t *k)
{
    /* BearSSL wants the modulus without leading zeros */
    const uint8_t *n = k->n;
    size_t nlen = k->nlen;
    while (nlen > 1 && !n[0]) {
        n++;
        nlen--;
    }
    pk->n = (unsigned char *)(uintptr_t)n;
    pk->nlen = nlen;
    pk->e = (unsigned char *)(uintptr_t)k->e;
    pk->elen = k->elen;
}

static void priv_key(br_rsa_private_key *sk, const cz_rsa_priv_t *k)
{
    sk->n_bitlen = k->bits;
    sk->p = (unsigned char *)(uintptr_t)k->p;
    sk->plen = k->plen;
    sk->q = (unsigned char *)(uintptr_t)k->q;
    sk->qlen = k->qlen;
    sk->dp = (unsigned char *)(uintptr_t)k->dp;
    sk->dplen = k->dplen;
    sk->dq = (unsigned char *)(uintptr_t)k->dq;
    sk->dqlen = k->dqlen;
    sk->iq = (unsigned char *)(uintptr_t)k->iq;
    sk->iqlen = k->iqlen;
}

int cz_rsa_pkcs1_verify(const cz_rsa_pub_t *k, int hash, const uint8_t *digest, const uint8_t *sig, size_t siglen)
{
    size_t hl = cz_hash_len(hash);
    if (!hl || !k->nlen || siglen > 512)
        return -CZ_EINVAL;
    br_rsa_public_key pk;
    pub_key(&pk, k);
    uint8_t out[64];
    if (!br_rsa_pkcs1_vrfy_get_default()(sig, siglen, hash_oid(hash), hl, &pk, out))
        return -CZ_EAUTH;
    return cz_ct_memeq(out, digest, hl) ? 0 : -CZ_EAUTH;
}

int cz_rsa_pss_verify(const cz_rsa_pub_t *k, int hash, const uint8_t *digest, size_t saltlen, const uint8_t *sig,
                      size_t siglen)
{
    const br_hash_class *hc = hash_class(hash);
    if (!hc || !k->nlen || siglen > 512)
        return -CZ_EINVAL;
    br_rsa_public_key pk;
    pub_key(&pk, k);
    return br_rsa_pss_vrfy_get_default()(sig, siglen, hc, hc, digest, saltlen, &pk) ? 0 : -CZ_EAUTH;
}

int cz_rsa_pkcs1_sign(const cz_rsa_priv_t *k, int hash, const uint8_t *digest, uint8_t *sig)
{
    size_t hl = cz_hash_len(hash);
    if (!hl || k->bits < 512 || k->bits > 4096)
        return -CZ_EINVAL;
    br_rsa_private_key sk;
    priv_key(&sk, k);
    return br_rsa_pkcs1_sign_get_default()(hash_oid(hash), digest, hl, &sk, sig) ? 0 : -CZ_EINVAL;
}

int cz_rsa_pss_sign(const cz_rsa_priv_t *k, int hash, const uint8_t *digest, size_t saltlen, uint8_t *sig)
{
    const br_hash_class *hc = hash_class(hash);
    if (!hc || k->bits < 512 || k->bits > 4096)
        return -CZ_EINVAL;
    br_rsa_private_key sk;
    priv_key(&sk, k);
    br_hmac_drbg_context rng;
    uint8_t seed[32];
    cz_random_bytes(seed, sizeof(seed));
    br_hmac_drbg_init(&rng, &br_sha256_vtable, seed, sizeof(seed));
    cz_secure_zero(seed, sizeof(seed));
    uint32_t ok = br_rsa_pss_sign_get_default()(&rng.vtable, hc, hc, digest, saltlen, &sk, sig);
    cz_secure_zero(&rng, sizeof(rng));
    return ok ? 0 : -CZ_EINVAL;
}

int cz_rsa_oaep_encrypt(const cz_rsa_pub_t *k, const void *label, size_t llen, const void *in, size_t len,
                        uint8_t *out, size_t outmax)
{
    if (!k->nlen)
        return -CZ_EINVAL;
    br_rsa_public_key pk;
    pub_key(&pk, k);
    br_hmac_drbg_context rng;
    uint8_t seed[32];
    cz_random_bytes(seed, sizeof(seed));
    br_hmac_drbg_init(&rng, &br_sha256_vtable, seed, sizeof(seed));
    cz_secure_zero(seed, sizeof(seed));
    size_t n = br_rsa_oaep_encrypt_get_default()(&rng.vtable, &br_sha256_vtable, label, llen, &pk, out, outmax,
                                                 in, len);
    cz_secure_zero(&rng, sizeof(rng));
    return n ? (int)n : -CZ_EINVAL;
}

int cz_rsa_oaep_decrypt(const cz_rsa_priv_t *k, const void *label, size_t llen, uint8_t *data, size_t len)
{
    br_rsa_private_key sk;
    priv_key(&sk, k);
    size_t n = len;
    if (!br_rsa_oaep_decrypt_get_default()(&br_sha256_vtable, label, llen, &sk, data, &n))
        return -CZ_EAUTH;
    return (int)n;
}

/* The key generator draws random bits for every prime candidate: a PRNG that
 * wraps an HMAC-DRBG and lets other threads run on each draw keeps a
 * 2048-bit key generation (seconds) from blocking the system. */
typedef struct {
    const br_prng_class *vtable;
    br_hmac_drbg_context drbg;
} yield_rng_t;

static void yr_init(const br_prng_class **ctx, const void *params, const void *seed, size_t len)
{
    (void)params;
    yield_rng_t *y = (yield_rng_t *)(void *)ctx;
    br_hmac_drbg_init(&y->drbg, &br_sha256_vtable, seed, len);
}

static void yr_generate(const br_prng_class **ctx, void *out, size_t len)
{
    yield_rng_t *y = (yield_rng_t *)(void *)ctx;
    cz__crypto_yield();
    br_hmac_drbg_generate(&y->drbg, out, len);
}

static void yr_update(const br_prng_class **ctx, const void *seed, size_t len)
{
    yield_rng_t *y = (yield_rng_t *)(void *)ctx;
    br_hmac_drbg_update(&y->drbg, seed, len);
}

static const br_prng_class yield_rng_vtable = { sizeof(yield_rng_t), yr_init, yr_generate, yr_update };

int cz_rsa_keygen(uint32_t bits, void *buf, size_t buflen, cz_rsa_priv_t *priv, cz_rsa_pub_t *pub)
{
    if (bits < 512 || bits > 4096 || buflen < CZ_RSA_KEYBUF(bits))
        return -CZ_EINVAL;
    uint8_t *kpriv = buf;
    uint8_t *kpub = kpriv + BR_RSA_KBUF_PRIV_SIZE(bits);
    uint8_t *n = kpub + BR_RSA_KBUF_PUB_SIZE(bits);
    yield_rng_t rng = { .vtable = &yield_rng_vtable };
    uint8_t seed[48];
    cz_random_bytes(seed, sizeof(seed));
    yr_init(&rng.vtable, NULL, seed, sizeof(seed));
    cz_secure_zero(seed, sizeof(seed));
    br_rsa_private_key sk;
    br_rsa_public_key pk;
    uint32_t ok = br_rsa_keygen_get_default()(&rng.vtable, &sk, kpriv, &pk, kpub, bits, 65537);
    cz_secure_zero(&rng, sizeof(rng));
    if (!ok)
        return -CZ_EINVAL;
    (void)n;
    priv->bits = sk.n_bitlen;
    priv->p = sk.p;
    priv->plen = sk.plen;
    priv->q = sk.q;
    priv->qlen = sk.qlen;
    priv->dp = sk.dp;
    priv->dplen = sk.dplen;
    priv->dq = sk.dq;
    priv->dqlen = sk.dqlen;
    priv->iq = sk.iq;
    priv->iqlen = sk.iqlen;
    pub->n = pk.n;
    pub->nlen = pk.nlen;
    pub->e = pk.e;
    pub->elen = pk.elen;
    return 0;
}

/* ---- ECDSA / ECDH --------------------------------------------------------------------- */
static size_t scalar_len(int curve)
{
    switch (curve) {
    case CZ_EC_P256: return 32;
    case CZ_EC_P384: return 48;
    case CZ_EC_P521: return 66;
    default: return 0;
    }
}

int cz_ecdsa_verify(int curve, const uint8_t *pub, size_t publen, const uint8_t *digest, size_t dlen,
                    const uint8_t *sig, size_t siglen, bool der)
{
    size_t sl = scalar_len(curve);
    if (!sl || publen != 2 * sl + 1 || pub[0] != 4 || !dlen || dlen > 64)
        return -CZ_EINVAL;
    br_ec_public_key pk = { .curve = curve, .q = (unsigned char *)(uintptr_t)pub, .qlen = publen };
    uint32_t ok = der ? br_ecdsa_i31_vrfy_asn1(&br_ec_all_m31, digest, dlen, &pk, sig, siglen)
                      : br_ecdsa_i31_vrfy_raw(&br_ec_all_m31, digest, dlen, &pk, sig, siglen);
    return ok ? 0 : -CZ_EAUTH;
}

int cz_ecdsa_sign(int curve, const uint8_t *priv, size_t privlen, int hash, const uint8_t *digest, uint8_t *sig,
                  bool der)
{
    const br_hash_class *hc = hash_class(hash);
    if (!scalar_len(curve) || !hc || !privlen || privlen > CZ_EC_MAX_PRIV)
        return -CZ_EINVAL;
    br_ec_private_key sk = { .curve = curve, .x = (unsigned char *)(uintptr_t)priv, .xlen = privlen };
    size_t n = der ? br_ecdsa_i31_sign_asn1(&br_ec_all_m31, hc, digest, &sk, sig)
                   : br_ecdsa_i31_sign_raw(&br_ec_all_m31, hc, digest, &sk, sig);
    return n ? (int)n : -CZ_EINVAL;
}

int cz_ec_public(int curve, const uint8_t *priv, size_t privlen, uint8_t *pub)
{
    if (!scalar_len(curve) || !privlen || privlen > CZ_EC_MAX_PRIV)
        return -CZ_EINVAL;
    br_ec_private_key sk = { .curve = curve, .x = (unsigned char *)(uintptr_t)priv, .xlen = privlen };
    size_t n = br_ec_compute_pub(&br_ec_all_m31, NULL, pub, &sk);
    return n ? (int)n : -CZ_EINVAL;
}

int cz_ec_keygen(int curve, uint8_t *priv, size_t *privlen, uint8_t *pub, size_t *publen)
{
    if (!scalar_len(curve))
        return -CZ_EINVAL;
    br_hmac_drbg_context rng;
    uint8_t seed[48];
    cz_random_bytes(seed, sizeof(seed));
    br_hmac_drbg_init(&rng, &br_sha256_vtable, seed, sizeof(seed));
    cz_secure_zero(seed, sizeof(seed));
    br_ec_private_key sk;
    size_t n = br_ec_keygen(&rng.vtable, &br_ec_all_m31, &sk, priv, curve);
    cz_secure_zero(&rng, sizeof(rng));
    if (!n)
        return -CZ_EINVAL;
    *privlen = n;
    int pl = cz_ec_public(curve, priv, n, pub);
    if (pl < 0)
        return pl;
    *publen = (size_t)pl;
    return 0;
}

int cz_ecdh(int curve, const uint8_t *priv, size_t privlen, const uint8_t *peer_pub, size_t publen, uint8_t *out)
{
    size_t sl = scalar_len(curve);
    if (!sl || publen != 2 * sl + 1 || !privlen || privlen > CZ_EC_MAX_PRIV)
        return -CZ_EINVAL;
    uint8_t pt[CZ_EC_MAX_PUB];
    memcpy(pt, peer_pub, publen);
    uint32_t ok = br_ec_all_m31.mul(pt, publen, priv, privlen, curve);
    if (!ok) {
        cz_secure_zero(pt, sizeof(pt));
        return -CZ_EINVAL;
    }
    size_t xlen;
    size_t xoff = br_ec_all_m31.xoff(curve, &xlen);
    memcpy(out, pt + xoff, xlen);
    cz_secure_zero(pt, sizeof(pt));
    return (int)xlen;
}
