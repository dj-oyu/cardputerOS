/* Poly1305 one-time authenticator (RFC 8439 section 2.5), 44/44/42-bit
 * limbs with 64x64->128 multiplies (unsigned __int128: mul+umulh on
 * AArch64).  Constant time. Design follows poly1305-donna (public domain). */
#include <cz/crypto.h>
#include "crypto_internal.h"

typedef unsigned __int128 u128;
#define M44 0xfffffffffffULL
#define M42 0x3ffffffffffULL

void cz__poly1305_init(cz__poly1305_ctx *c, const uint8_t key[32])
{
    uint64_t t0 = cz__ld64le(key), t1 = cz__ld64le(key + 8);
    c->r0 = t0 & 0xffc0fffffffULL;
    c->r1 = ((t0 >> 44) | (t1 << 20)) & 0xfffffc0ffffULL;
    c->r2 = (t1 >> 24) & 0x00ffffffc0fULL;
    c->s1 = c->r1 * 20;
    c->s2 = c->r2 * 20;
    c->h0 = c->h1 = c->h2 = 0;
    c->pad0 = cz__ld64le(key + 16);
    c->pad1 = cz__ld64le(key + 24);
    c->n = 0;
}

static void poly_blocks(cz__poly1305_ctx *c, const uint8_t *m, size_t nblocks, uint64_t hibit)
{
    const uint64_t r0 = c->r0, r1 = c->r1, r2 = c->r2, s1 = c->s1, s2 = c->s2;
    uint64_t h0 = c->h0, h1 = c->h1, h2 = c->h2;
    while (nblocks--) {
        uint64_t t0 = cz__ld64le(m), t1 = cz__ld64le(m + 8);
        h0 += t0 & M44;
        h1 += ((t0 >> 44) | (t1 << 20)) & M44;
        h2 += ((t1 >> 24) & M42) | hibit;
        u128 d0 = (u128)h0 * r0 + (u128)h1 * s2 + (u128)h2 * s1;
        u128 d1 = (u128)h0 * r1 + (u128)h1 * r0 + (u128)h2 * s2;
        u128 d2 = (u128)h0 * r2 + (u128)h1 * r1 + (u128)h2 * r0;
        uint64_t cy = (uint64_t)(d0 >> 44); h0 = (uint64_t)d0 & M44;
        d1 += cy; cy = (uint64_t)(d1 >> 44); h1 = (uint64_t)d1 & M44;
        d2 += cy; cy = (uint64_t)(d2 >> 42); h2 = (uint64_t)d2 & M42;
        h0 += cy * 5; cy = h0 >> 44; h0 &= M44;
        h1 += cy;
        m += 16;
    }
    c->h0 = h0; c->h1 = h1; c->h2 = h2;
}

void cz__poly1305_update(cz__poly1305_ctx *c, const uint8_t *m, size_t len)
{
    if (c->n) {
        size_t k = 16 - c->n;
        if (k > len)
            k = len;
        memcpy(c->buf + c->n, m, k);
        c->n += k; m += k; len -= k;
        if (c->n < 16)
            return;
        poly_blocks(c, c->buf, 1, 1ULL << 40);
        c->n = 0;
    }
    if (len >= 16) {
        poly_blocks(c, m, len / 16, 1ULL << 40);
        m += len & ~(size_t)15;
        len &= 15;
    }
    if (len) {
        memcpy(c->buf, m, len);
        c->n = len;
    }
}

void cz__poly1305_final(cz__poly1305_ctx *c, uint8_t tag[16])
{
    if (c->n) {
        c->buf[c->n] = 1;
        memset(c->buf + c->n + 1, 0, 15 - c->n);
        poly_blocks(c, c->buf, 1, 0);
    }
    uint64_t h0 = c->h0, h1 = c->h1, h2 = c->h2, cy;
    /* full carry */
    cy = h1 >> 44; h1 &= M44;
    h2 += cy; cy = h2 >> 42; h2 &= M42;
    h0 += cy * 5; cy = h0 >> 44; h0 &= M44;
    h1 += cy; cy = h1 >> 44; h1 &= M44;
    h2 += cy; cy = h2 >> 42; h2 &= M42;
    h0 += cy * 5; cy = h0 >> 44; h0 &= M44;
    h1 += cy;
    /* g = h + 5 - 2^130; use g if h >= p (no borrow), constant time */
    uint64_t g0 = h0 + 5; cy = g0 >> 44; g0 &= M44;
    uint64_t g1 = h1 + cy; cy = g1 >> 44; g1 &= M44;
    uint64_t g2 = h2 + cy - (1ULL << 42);
    uint64_t mask = (g2 >> 63) - 1;     /* all ones when h >= p */
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    /* h + s mod 2^128 */
    uint64_t t0 = c->pad0, t1 = c->pad1;
    h0 += t0 & M44; cy = h0 >> 44; h0 &= M44;
    h1 += (((t0 >> 44) | (t1 << 20)) & M44) + cy; cy = h1 >> 44; h1 &= M44;
    h2 += ((t1 >> 24) & M42) + cy; h2 &= M42;
    cz__st64le(tag, h0 | (h1 << 44));
    cz__st64le(tag + 8, (h1 >> 20) | (h2 << 24));
    cz_secure_zero(c, sizeof(*c));
}

void cz_poly1305(uint8_t tag[16], const void *msg, size_t len, const uint8_t key[32])
{
    cz__poly1305_ctx c;
    cz__poly1305_init(&c, key);
    cz__poly1305_update(&c, msg, len);
    cz__poly1305_final(&c, tag);
}
