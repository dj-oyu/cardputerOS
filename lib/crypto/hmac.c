/* HMAC-SHA256 (RFC 2104 / FIPS 198-1).
 * A context may be copied right after cz_hmac_sha256_init() to reuse the
 * precomputed key schedule (e.g. one MAC per SSH packet with a fixed key). */
#include <cz/crypto.h>
#include "crypto_internal.h"

void cz_hmac_sha256_init(cz_hmac_sha256_ctx *c, const void *key, size_t klen)
{
    uint8_t k0[64], pad[64];
    memset(k0, 0, sizeof(k0));
    if (klen > 64)
        cz_sha256(key, klen, k0);
    else if (klen)
        memcpy(k0, key, klen);
    for (int i = 0; i < 64; i++)
        pad[i] = k0[i] ^ 0x36;
    cz_sha256_init(&c->inner);
    cz_sha256_update(&c->inner, pad, 64);
    for (int i = 0; i < 64; i++)
        pad[i] = k0[i] ^ 0x5c;
    cz_sha256_init(&c->outer);
    cz_sha256_update(&c->outer, pad, 64);
    cz_secure_zero(k0, sizeof(k0));
    cz_secure_zero(pad, sizeof(pad));
}

void cz_hmac_sha256_update(cz_hmac_sha256_ctx *c, const void *data, size_t len)
{
    cz_sha256_update(&c->inner, data, len);
}

void cz_hmac_sha256_final(cz_hmac_sha256_ctx *c, uint8_t out[32])
{
    uint8_t ih[32];
    cz_sha256_final(&c->inner, ih);
    cz_sha256_update(&c->outer, ih, 32);
    cz_sha256_final(&c->outer, out);
    cz_secure_zero(ih, sizeof(ih));
}

void cz_hmac_sha256(const void *key, size_t klen, const void *msg, size_t mlen, uint8_t out[32])
{
    cz_hmac_sha256_ctx c;
    cz_hmac_sha256_init(&c, key, klen);
    cz_hmac_sha256_update(&c, msg, mlen);
    cz_hmac_sha256_final(&c, out);
}
