/* The AEADs that wireguard-lwip and MicroLink call, on lib/crypto's
 * (third_party/microlink/PATCHES.md, 6). Lengths of a ciphertext count its
 * 16-byte tag; the 64-bit nonce is WireGuard's counter: four zero bytes, then
 * the counter in little endian. dst == src is allowed. */
#pragma once
#include <stdbool.h>
#include <cz/crypto.h>

static inline void cz_ts_nonce(uint8_t n[12], uint64_t counter)
{
    for (int i = 0; i < 12; i++)
        n[i] = i < 4 ? 0 : (uint8_t)(counter >> (8 * (i - 4)));
}

static inline void chacha20poly1305_encrypt(uint8_t *dst, const uint8_t *src, size_t src_len,
                                            const uint8_t *ad, size_t ad_len, uint64_t nonce, const uint8_t *key)
{
    uint8_t n[12];
    cz_ts_nonce(n, nonce);
    cz_chacha20poly1305_encrypt(dst, src, src_len, ad, ad_len, n, key);
}

static inline bool chacha20poly1305_decrypt(uint8_t *dst, const uint8_t *src, size_t src_len,
                                            const uint8_t *ad, size_t ad_len, uint64_t nonce, const uint8_t *key)
{
    uint8_t n[12];
    if (src_len < 16)
        return false;
    cz_ts_nonce(n, nonce);
    return cz_chacha20poly1305_decrypt(dst, src, src_len - 16, ad, ad_len, n, key) == 0;
}

static inline void xchacha20poly1305_encrypt(uint8_t *dst, const uint8_t *src, size_t src_len,
                                             const uint8_t *ad, size_t ad_len, const uint8_t *nonce, const uint8_t *key)
{
    cz_xchacha20poly1305_encrypt(dst, src, src_len, ad, ad_len, nonce, key);
}

static inline bool xchacha20poly1305_decrypt(uint8_t *dst, const uint8_t *src, size_t src_len,
                                             const uint8_t *ad, size_t ad_len, const uint8_t *nonce, const uint8_t *key)
{
    return src_len >= 16 && cz_xchacha20poly1305_decrypt(dst, src, src_len - 16, ad, ad_len, nonce, key) == 0;
}
