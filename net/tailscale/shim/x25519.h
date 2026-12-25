/* The X25519 that wireguard-lwip and MicroLink call, on lib/crypto's
 * (third_party/microlink/PATCHES.md, 6). */
#pragma once
#include <cz/crypto.h>

/* 0, or -1 when the shared secret is all zero (a low-order point). The scalar is always clamped. */
static inline int x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t base[32], int clamp)
{
    (void)clamp;
    return cz_x25519(out, scalar, base);
}

static inline int x25519_base(uint8_t out[32], const uint8_t scalar[32], int clamp)
{
    (void)clamp;
    cz_x25519_public(out, scalar);
    return 0;
}
