/* SHA-512 (FIPS 180-4). Portable C, constant time. */
#include <cz/crypto.h>
#include "crypto_internal.h"

static const uint64_t K512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

#define CH(x, y, z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define S0(x) (cz__rotr64(x, 28) ^ cz__rotr64(x, 34) ^ cz__rotr64(x, 39))
#define S1(x) (cz__rotr64(x, 14) ^ cz__rotr64(x, 18) ^ cz__rotr64(x, 41))
#define s0(x) (cz__rotr64(x, 1) ^ cz__rotr64(x, 8) ^ ((x) >> 7))
#define s1(x) (cz__rotr64(x, 19) ^ cz__rotr64(x, 61) ^ ((x) >> 6))

#define ROUND(a, b, c, d, e, f, g, h, i, w) do {                     \
        uint64_t t1 = h + S1(e) + CH(e, f, g) + K512[i] + (w);       \
        uint64_t t2 = S0(a) + MAJ(a, b, c);                          \
        d += t1; h = t1 + t2;                                        \
    } while (0)

void cz__sha512_blocks(uint64_t st[8], const uint8_t *p, size_t nblocks)
{
    while (nblocks--) {
        uint64_t w[16];
        uint64_t a = st[0], b = st[1], c = st[2], d = st[3];
        uint64_t e = st[4], f = st[5], g = st[6], h = st[7];
        for (int i = 0; i < 16; i++)
            w[i] = cz__ld64be(p + 8 * i);
        for (int i = 0; i < 80; i += 8) {
            if (i >= 16) {
                for (int j = 0; j < 8; j++) {
                    int k = i + j;
                    w[k & 15] += s1(w[(k - 2) & 15]) + w[(k - 7) & 15] + s0(w[(k - 15) & 15]);
                }
            }
            ROUND(a, b, c, d, e, f, g, h, i + 0, w[(i + 0) & 15]);
            ROUND(h, a, b, c, d, e, f, g, i + 1, w[(i + 1) & 15]);
            ROUND(g, h, a, b, c, d, e, f, i + 2, w[(i + 2) & 15]);
            ROUND(f, g, h, a, b, c, d, e, i + 3, w[(i + 3) & 15]);
            ROUND(e, f, g, h, a, b, c, d, i + 4, w[(i + 4) & 15]);
            ROUND(d, e, f, g, h, a, b, c, i + 5, w[(i + 5) & 15]);
            ROUND(c, d, e, f, g, h, a, b, i + 6, w[(i + 6) & 15]);
            ROUND(b, c, d, e, f, g, h, a, i + 7, w[(i + 7) & 15]);
        }
        st[0] += a; st[1] += b; st[2] += c; st[3] += d;
        st[4] += e; st[5] += f; st[6] += g; st[7] += h;
        p += 128;
    }
}

void cz_sha512_init(cz_sha512_ctx *c)
{
    static const uint64_t iv[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
    };
    memcpy(c->h, iv, sizeof(iv));
    c->len_lo = c->len_hi = 0;
    c->n = 0;
}

void cz_sha512_update(cz_sha512_ctx *c, const void *data, size_t len)
{
    const uint8_t *p = data;
    uint64_t lo = c->len_lo + (uint64_t)len;
    c->len_hi += (lo < c->len_lo);
    c->len_lo = lo;
    if (c->n) {
        size_t k = 128 - c->n;
        if (k > len)
            k = len;
        memcpy(c->buf + c->n, p, k);
        c->n += k; p += k; len -= k;
        if (c->n < 128)
            return;
        cz__sha512_blocks(c->h, c->buf, 1);
        c->n = 0;
    }
    if (len >= 128) {
        cz__sha512_blocks(c->h, p, len / 128);
        p += len & ~(size_t)127;
        len &= 127;
    }
    if (len) {
        memcpy(c->buf, p, len);
        c->n = len;
    }
}

void cz_sha512_final(cz_sha512_ctx *c, uint8_t out[64])
{
    /* len_lo/len_hi count bytes; the trailer holds the 128-bit bit count. */
    uint64_t bits_hi = (c->len_hi << 3) | (c->len_lo >> 61);
    uint64_t bits_lo = c->len_lo << 3;
    size_t n = c->n;
    c->buf[n++] = 0x80;
    if (n > 112) {
        memset(c->buf + n, 0, 128 - n);
        cz__sha512_blocks(c->h, c->buf, 1);
        n = 0;
    }
    memset(c->buf + n, 0, 112 - n);
    cz__st64be(c->buf + 112, bits_hi);
    cz__st64be(c->buf + 120, bits_lo);
    cz__sha512_blocks(c->h, c->buf, 1);
    for (int i = 0; i < 8; i++)
        cz__st64be(out + 8 * i, c->h[i]);
    cz_secure_zero(c, sizeof(*c));
}

void cz_sha512(const void *data, size_t len, uint8_t out[64])
{
    cz_sha512_ctx c;
    cz_sha512_init(&c);
    cz_sha512_update(&c, data, len);
    cz_sha512_final(&c, out);
}
