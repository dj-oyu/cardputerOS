/* Internal helpers shared by the lib/crypto primitives.  Portable C99 (plus
 * GCC/clang builtins); no kernel headers so everything builds on the host. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

static inline uint32_t cz__ld32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void cz__st32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline uint64_t cz__ld64le(const uint8_t *p)
{
    return (uint64_t)cz__ld32le(p) | ((uint64_t)cz__ld32le(p + 4) << 32);
}
static inline void cz__st64le(uint8_t *p, uint64_t v)
{
    cz__st32le(p, (uint32_t)v); cz__st32le(p + 4, (uint32_t)(v >> 32));
}
static inline uint32_t cz__ld32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline void cz__st32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static inline uint64_t cz__ld64be(const uint8_t *p)
{
    return ((uint64_t)cz__ld32be(p) << 32) | (uint64_t)cz__ld32be(p + 4);
}
static inline void cz__st64be(uint8_t *p, uint64_t v)
{
    cz__st32be(p, (uint32_t)(v >> 32)); cz__st32be(p + 4, (uint32_t)v);
}
static inline uint32_t cz__rotl32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
static inline uint32_t cz__rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static inline uint64_t cz__rotr64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

/* Compiler barrier: keeps wiped buffers from being optimised away. */
#define CZ__BARRIER(p) __asm__ __volatile__("" : : "r"(p) : "memory")

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define CZ__LITTLE_ENDIAN 1
#else
#define CZ__LITTLE_ENDIAN 0
#endif

/* Portable 128-bit vectors (GCC >= 12 / clang): NEON on aarch64, SSE on x86. */
#if CZ__LITTLE_ENDIAN && (defined(__aarch64__) || defined(__x86_64__)) && \
    (defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 12)) && !defined(CZ_CRYPTO_NO_VECTOR)
#define CZ__HAVE_VEC 1
typedef uint32_t cz__v4u32 __attribute__((vector_size(16), aligned(16)));
typedef uint64_t cz__v2u64 __attribute__((vector_size(16), aligned(16)));
#else
#define CZ__HAVE_VEC 0
#endif

/* Streaming Poly1305 (internal; the public API is one-shot cz_poly1305). */
typedef struct {
    uint64_t r0, r1, r2;     /* clamped r, 44/44/42-bit limbs        */
    uint64_t s1, s2;         /* r1*20, r2*20 (5 * 4 for 2^130 wrap)   */
    uint64_t h0, h1, h2;     /* accumulator                           */
    uint64_t pad0, pad1;     /* s (second half of the key)            */
    uint8_t  buf[16];
    size_t   n;
} cz__poly1305_ctx;
void cz__poly1305_init(cz__poly1305_ctx *c, const uint8_t key[32]);
void cz__poly1305_update(cz__poly1305_ctx *c, const uint8_t *m, size_t len);
void cz__poly1305_final(cz__poly1305_ctx *c, uint8_t tag[16]);

/* SHA-256 / SHA-512 compression (used by HMAC + DRBG) */
void cz__sha256_blocks(uint32_t h[8], const uint8_t *p, size_t nblocks);
void cz__sha512_blocks(uint64_t h[8], const uint8_t *p, size_t nblocks);

/* Let other threads run during long computations (RSA key generation): the
 * target's yields at most every few ms (random.c), the host's does nothing. */
void cz__crypto_yield(void);
