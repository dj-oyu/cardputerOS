/* ChaCha20-Poly1305 of RFC 8439 section 2.8 (WireGuard, Noise) and
 * XChaCha20-Poly1305 (draft-irtf-cfrg-xchacha: a 24-byte nonce), on this
 * module's ChaCha20 and Poly1305.
 *
 * chacha20.c counts blocks in state words 12-13; RFC 8439 counts in word 12
 * and starts the nonce at word 13.  The two agree when the first nonce word
 * is the counter's upper half, as long as the lower half does not carry over
 * (256 GiB in one message). */
#include <cz/crypto.h>
#include "crypto_internal.h"

static uint64_t block_no(const uint8_t nonce[12], uint32_t n)
{
    return (uint64_t)cz__ld32le(nonce) << 32 | n;
}

static void pad16(cz__poly1305_ctx *c, size_t len)
{
    static const uint8_t zero[16];
    if (len & 15)
        cz__poly1305_update(c, zero, 16 - (len & 15));
}

/* Poly1305(ad || pad || ct || pad || len(ad) || len(ct)) under the key from block 0. */
static void aead_tag(uint8_t tag[16], const uint8_t *ct, size_t len, const uint8_t *ad, size_t adlen,
                     const uint8_t nonce[12], const uint8_t key[32])
{
    uint8_t pk[32], lens[16];
    cz__poly1305_ctx c;
    cz_chacha20_djb(pk, NULL, sizeof(pk), key, nonce + 4, block_no(nonce, 0));
    cz__poly1305_init(&c, pk);
    cz_secure_zero(pk, sizeof(pk));
    if (adlen)
        cz__poly1305_update(&c, ad, adlen);
    pad16(&c, adlen);
    if (len)
        cz__poly1305_update(&c, ct, len);
    pad16(&c, len);
    cz__st64le(lens, adlen);
    cz__st64le(lens + 8, len);
    cz__poly1305_update(&c, lens, sizeof(lens));
    cz__poly1305_final(&c, tag);
}

void cz_chacha20poly1305_encrypt(uint8_t *out, const uint8_t *in, size_t len,
                                 const uint8_t *ad, size_t adlen,
                                 const uint8_t nonce[12], const uint8_t key[32])
{
    if (len)
        cz_chacha20_djb(out, in, len, key, nonce + 4, block_no(nonce, 1));
    aead_tag(out + len, out, len, ad, adlen, nonce, key);
}

int cz_chacha20poly1305_decrypt(uint8_t *out, const uint8_t *in, size_t len,
                                const uint8_t *ad, size_t adlen,
                                const uint8_t nonce[12], const uint8_t key[32])
{
    uint8_t tag[16];
    aead_tag(tag, in, len, ad, adlen, nonce, key);
    int ok = cz_ct_memeq(tag, in + len, 16);
    cz_secure_zero(tag, sizeof(tag));       /* the right tag of a forged message */
    if (!ok)
        return -1;
    if (len)
        cz_chacha20_djb(out, in, len, key, nonce + 4, block_no(nonce, 1));
    return 0;
}

/* HChaCha20(key, nonce[0..16]) and the 12-byte nonce of the inner cipher.
 * HChaCha20 is the ChaCha20 block without the final addition of the state, so
 * it is the block minus the words of the state that it returns. */
static void xchacha_key(uint8_t sub[32], uint8_t n12[12], const uint8_t nonce[24], const uint8_t key[32])
{
    static const uint32_t sigma[4] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 };
    uint8_t ks[64];
    cz_chacha20_djb(ks, NULL, sizeof(ks), key, nonce + 8, cz__ld64le(nonce));
    for (int i = 0; i < 4; i++) {
        cz__st32le(sub + 4 * i, cz__ld32le(ks + 4 * i) - sigma[i]);
        cz__st32le(sub + 16 + 4 * i, cz__ld32le(ks + 48 + 4 * i) - cz__ld32le(nonce + 4 * i));
    }
    cz_secure_zero(ks, sizeof(ks));
    memset(n12, 0, 4);
    memcpy(n12 + 4, nonce + 16, 8);
}

void cz_xchacha20poly1305_encrypt(uint8_t *out, const uint8_t *in, size_t len,
                                  const uint8_t *ad, size_t adlen,
                                  const uint8_t nonce[24], const uint8_t key[32])
{
    uint8_t sub[32], n12[12];
    xchacha_key(sub, n12, nonce, key);
    cz_chacha20poly1305_encrypt(out, in, len, ad, adlen, n12, sub);
    cz_secure_zero(sub, sizeof(sub));
}

int cz_xchacha20poly1305_decrypt(uint8_t *out, const uint8_t *in, size_t len,
                                 const uint8_t *ad, size_t adlen,
                                 const uint8_t nonce[24], const uint8_t key[32])
{
    uint8_t sub[32], n12[12];
    xchacha_key(sub, n12, nonce, key);
    int r = cz_chacha20poly1305_decrypt(out, in, len, ad, adlen, n12, sub);
    cz_secure_zero(sub, sizeof(sub));
    return r;
}
