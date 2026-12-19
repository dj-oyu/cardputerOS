/* X25519 (RFC 7748) and Ed25519 (RFC 8032, SHA-512) on top of Monocypher
 * 4.0.2 (third_party/monocypher, constant-time, BSD-2/CC0). */
#include <cz/crypto.h>
#include "crypto_internal.h"
#include "monocypher.h"
#include "optional/monocypher-ed25519.h"

void cz_x25519_public(uint8_t pub[32], const uint8_t priv[32])
{
    crypto_x25519_public_key(pub, priv);
}

int cz_x25519(uint8_t shared[32], const uint8_t priv[32], const uint8_t peer_pub[32])
{
    crypto_x25519(shared, priv, peer_pub);
    /* RFC 7748 section 6.1 / RFC 8731: abort on an all-zero shared secret
     * (peer sent a low-order point).  Constant-time OR of all bytes. */
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++)
        acc |= shared[i];
    return acc ? 0 : -1;
}

/* Monocypher's secret key = seed || public key; key_pair() wipes the seed. */
static void expand_key(uint8_t sk[64], uint8_t pub[32], const uint8_t seed[32])
{
    uint8_t s[32];
    memcpy(s, seed, 32);
    crypto_ed25519_key_pair(sk, pub, s);
    crypto_wipe(s, sizeof(s));
}

void cz_ed25519_public(uint8_t pub[32], const uint8_t seed[32])
{
    uint8_t sk[64];
    expand_key(sk, pub, seed);
    crypto_wipe(sk, sizeof(sk));
}

/* The public key is re-derived from the seed: signing with a mismatched
 * (seed, pub) pair would leak the private scalar, so the caller's pub is
 * only accepted as a hint and never trusted. */
void cz_ed25519_sign(uint8_t sig[64], const uint8_t seed[32], const uint8_t pub[32],
                     const void *msg, size_t len)
{
    uint8_t sk[64], derived[32];
    (void)pub;
    expand_key(sk, derived, seed);
    crypto_ed25519_sign(sig, sk, (const uint8_t *)msg, len);
    crypto_wipe(sk, sizeof(sk));
}

int cz_ed25519_verify(const uint8_t sig[64], const uint8_t pub[32], const void *msg, size_t len)
{
    return crypto_ed25519_check(sig, pub, (const uint8_t *)msg, len) == 0 ? 0 : -1;
}
