/* ChaCha20, original DJB variant: 64-bit nonce (state words 14-15) and
 * 64-bit block counter (words 12-13), as used by chacha20-poly1305@openssh.com.
 *
 * Two code paths, both constant time:
 *   - 4-way "vertical" SIMD (each 128-bit vector holds one state word of four
 *     consecutive blocks) using GCC/clang generic vectors: NEON on the
 *     Cortex-A53, SSE on x86 hosts.  Used while >= 256 bytes remain.
 *   - scalar, one 64-byte block at a time (tails, short SSH packets).      */
#include <cz/crypto.h>
#include "crypto_internal.h"

#define QR(a, b, c, d)                       \
    a += b; d ^= a; d = cz__rotl32(d, 16);   \
    c += d; b ^= c; b = cz__rotl32(b, 12);   \
    a += b; d ^= a; d = cz__rotl32(d, 8);    \
    c += d; b ^= c; b = cz__rotl32(b, 7)

static void chacha_setup(uint32_t st[16], const uint8_t key[32], const uint8_t nonce[8], uint64_t ctr)
{
    st[0] = 0x61707865; st[1] = 0x3320646e; st[2] = 0x79622d32; st[3] = 0x6b206574;
    for (int i = 0; i < 8; i++)
        st[4 + i] = cz__ld32le(key + 4 * i);
    st[12] = (uint32_t)ctr;
    st[13] = (uint32_t)(ctr >> 32);
    st[14] = cz__ld32le(nonce);
    st[15] = cz__ld32le(nonce + 4);
}

/* One block of keystream (64 bytes) for the state st (counter not advanced). */
static void chacha_block(uint8_t ks[64], const uint32_t st[16])
{
    uint32_t x0 = st[0], x1 = st[1], x2 = st[2], x3 = st[3];
    uint32_t x4 = st[4], x5 = st[5], x6 = st[6], x7 = st[7];
    uint32_t x8 = st[8], x9 = st[9], x10 = st[10], x11 = st[11];
    uint32_t x12 = st[12], x13 = st[13], x14 = st[14], x15 = st[15];
    for (int i = 0; i < 10; i++) {
        QR(x0, x4, x8, x12);  QR(x1, x5, x9, x13);  QR(x2, x6, x10, x14); QR(x3, x7, x11, x15);
        QR(x0, x5, x10, x15); QR(x1, x6, x11, x12); QR(x2, x7, x8, x13);  QR(x3, x4, x9, x14);
    }
    cz__st32le(ks + 0, x0 + st[0]);    cz__st32le(ks + 4, x1 + st[1]);
    cz__st32le(ks + 8, x2 + st[2]);    cz__st32le(ks + 12, x3 + st[3]);
    cz__st32le(ks + 16, x4 + st[4]);   cz__st32le(ks + 20, x5 + st[5]);
    cz__st32le(ks + 24, x6 + st[6]);   cz__st32le(ks + 28, x7 + st[7]);
    cz__st32le(ks + 32, x8 + st[8]);   cz__st32le(ks + 36, x9 + st[9]);
    cz__st32le(ks + 40, x10 + st[10]); cz__st32le(ks + 44, x11 + st[11]);
    cz__st32le(ks + 48, x12 + st[12]); cz__st32le(ks + 52, x13 + st[13]);
    cz__st32le(ks + 56, x14 + st[14]); cz__st32le(ks + 60, x15 + st[15]);
}

#if CZ__HAVE_VEC
typedef cz__v4u32 v4;
#define VROTL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define VQR(a, b, c, d)                     \
    a += b; d ^= a; d = VROTL(d, 16);       \
    c += d; b ^= c; b = VROTL(b, 12);       \
    a += b; d ^= a; d = VROTL(d, 8);        \
    c += d; b ^= c; b = VROTL(b, 7)

static inline v4 vsplat(uint32_t x) { return (v4){ x, x, x, x }; }
static inline v4 vload(const uint8_t *p) { v4 v; __builtin_memcpy(&v, p, 16); return v; }
static inline void vstore(uint8_t *p, v4 v) { __builtin_memcpy(p, &v, 16); }

/* Transpose words (a,b,c,d) of four blocks and XOR/store at out+off. */
static inline void vout4(uint8_t *out, const uint8_t *in, size_t off, v4 a, v4 b, v4 c, v4 d)
{
    v4 t0 = __builtin_shufflevector(a, b, 0, 4, 1, 5);
    v4 t1 = __builtin_shufflevector(a, b, 2, 6, 3, 7);
    v4 t2 = __builtin_shufflevector(c, d, 0, 4, 1, 5);
    v4 t3 = __builtin_shufflevector(c, d, 2, 6, 3, 7);
    v4 o0 = __builtin_shufflevector(t0, t2, 0, 1, 4, 5);
    v4 o1 = __builtin_shufflevector(t0, t2, 2, 3, 6, 7);
    v4 o2 = __builtin_shufflevector(t1, t3, 0, 1, 4, 5);
    v4 o3 = __builtin_shufflevector(t1, t3, 2, 3, 6, 7);
    if (in) {
        o0 ^= vload(in + off);
        o1 ^= vload(in + off + 64);
        o2 ^= vload(in + off + 128);
        o3 ^= vload(in + off + 192);
    }
    vstore(out + off, o0);
    vstore(out + off + 64, o1);
    vstore(out + off + 128, o2);
    vstore(out + off + 192, o3);
}

/* 4 blocks (256 bytes) starting at counter st[12..13]. */
static void chacha_4blocks(uint8_t *out, const uint8_t *in, const uint32_t st[16])
{
    uint64_t c = (uint64_t)st[12] | ((uint64_t)st[13] << 32);
    v4 c12 = { (uint32_t)c, (uint32_t)(c + 1), (uint32_t)(c + 2), (uint32_t)(c + 3) };
    v4 c13 = { (uint32_t)(c >> 32), (uint32_t)((c + 1) >> 32), (uint32_t)((c + 2) >> 32),
               (uint32_t)((c + 3) >> 32) };
    v4 x0 = vsplat(st[0]), x1 = vsplat(st[1]), x2 = vsplat(st[2]), x3 = vsplat(st[3]);
    v4 x4 = vsplat(st[4]), x5 = vsplat(st[5]), x6 = vsplat(st[6]), x7 = vsplat(st[7]);
    v4 x8 = vsplat(st[8]), x9 = vsplat(st[9]), x10 = vsplat(st[10]), x11 = vsplat(st[11]);
    v4 x12 = c12, x13 = c13, x14 = vsplat(st[14]), x15 = vsplat(st[15]);
    for (int i = 0; i < 10; i++) {
        VQR(x0, x4, x8, x12);  VQR(x1, x5, x9, x13);  VQR(x2, x6, x10, x14); VQR(x3, x7, x11, x15);
        VQR(x0, x5, x10, x15); VQR(x1, x6, x11, x12); VQR(x2, x7, x8, x13);  VQR(x3, x4, x9, x14);
    }
    x0 += vsplat(st[0]);   x1 += vsplat(st[1]);   x2 += vsplat(st[2]);   x3 += vsplat(st[3]);
    x4 += vsplat(st[4]);   x5 += vsplat(st[5]);   x6 += vsplat(st[6]);   x7 += vsplat(st[7]);
    x8 += vsplat(st[8]);   x9 += vsplat(st[9]);   x10 += vsplat(st[10]); x11 += vsplat(st[11]);
    x12 += c12;            x13 += c13;            x14 += vsplat(st[14]); x15 += vsplat(st[15]);
    vout4(out, in, 0, x0, x1, x2, x3);
    vout4(out, in, 16, x4, x5, x6, x7);
    vout4(out, in, 32, x8, x9, x10, x11);
    vout4(out, in, 48, x12, x13, x14, x15);
}
#endif

static inline void ctr_add(uint32_t st[16], uint64_t n)
{
    uint64_t c = ((uint64_t)st[12] | ((uint64_t)st[13] << 32)) + n;
    st[12] = (uint32_t)c;
    st[13] = (uint32_t)(c >> 32);
}

/* in may be NULL: out then receives the raw keystream. in == out is fine. */
void cz_chacha20_djb(uint8_t *out, const uint8_t *in, size_t len,
                     const uint8_t key[32], const uint8_t nonce[8], uint64_t counter)
{
    uint32_t st[16];
    uint8_t ks[64];
    chacha_setup(st, key, nonce, counter);
#if CZ__HAVE_VEC
    while (len >= 256) {
        chacha_4blocks(out, in, st);
        ctr_add(st, 4);
        out += 256;
        if (in)
            in += 256;
        len -= 256;
    }
#endif
    while (len) {
        chacha_block(ks, st);
        ctr_add(st, 1);
        size_t n = len < 64 ? len : 64;
        if (in) {
            for (size_t i = 0; i < n; i++)
                out[i] = in[i] ^ ks[i];
            in += n;
        } else {
            memcpy(out, ks, n);
        }
        out += n;
        len -= n;
    }
    cz_secure_zero(ks, sizeof(ks));
    cz_secure_zero(st, sizeof(st));
}
