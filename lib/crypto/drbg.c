/* Fast-key-erasure ChaCha20 DRBG core (see drbg.h). Portable. */
#include <cz/crypto.h>
#include "crypto_internal.h"
#include "drbg.h"

static const uint8_t zero_nonce[8];

void cz__drbg_mix(cz__drbg_t *d, const void *input, size_t len)
{
    cz_sha512_ctx h;
    uint8_t out[64];
    cz_sha512_init(&h);
    cz_sha512_update(&h, "cz-drbg", 7);
    cz_sha512_update(&h, d->key, 32);
    cz_sha512_update(&h, input, len);
    cz_sha512_final(&h, out);
    memcpy(d->key, out, 32);
    cz_secure_zero(out, sizeof(out));
    cz_secure_zero(d->buf, sizeof(d->buf));
    d->avail = 0;
    d->generated = 0;
}

static void refill(cz__drbg_t *d)
{
    uint8_t ks[32 + CZ__DRBG_BUF];
    cz_chacha20_djb(ks, NULL, sizeof(ks), d->key, zero_nonce, 0);
    memcpy(d->key, ks, 32);
    memcpy(d->buf, ks + 32, CZ__DRBG_BUF);
    d->avail = CZ__DRBG_BUF;
    cz_secure_zero(ks, sizeof(ks));
}

void cz__drbg_small(cz__drbg_t *d, uint8_t *out, size_t len)
{
    while (len) {
        if (!d->avail)
            refill(d);
        size_t n = len < d->avail ? len : d->avail;
        uint8_t *src = d->buf + (CZ__DRBG_BUF - d->avail);
        memcpy(out, src, n);
        cz_secure_zero(src, n);
        d->avail -= n;
        d->generated += n;
        out += n;
        len -= n;
    }
}

void cz__drbg_ratchet(cz__drbg_t *d, uint8_t k[32], size_t len)
{
    memcpy(k, d->key, 32);
    cz_chacha20_djb(d->key, NULL, 32, k, zero_nonce, 0);
    d->generated += len;
}

void cz__drbg_stream(const uint8_t k[32], uint8_t *out, size_t len)
{
    cz_chacha20_djb(out, NULL, len, k, zero_nonce, 1);
}

void cz__drbg_generate(cz__drbg_t *d, uint8_t *out, size_t len)
{
    if (len <= CZ__DRBG_BUF) {
        cz__drbg_small(d, out, len);
    } else {
        uint8_t k[32];
        cz__drbg_ratchet(d, k, len);
        cz__drbg_stream(k, out, len);
        cz_secure_zero(k, sizeof(k));
    }
}
