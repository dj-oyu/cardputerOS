/* Host unit tests for lib/crypto.
 *
 *   test_crypto            run all tests (official vectors, differential tests
 *                          against Monocypher, edge cases); exit 0 = pass
 *   test_crypto --emit N   print N random cases per algorithm for xcheck.py
 *   test_crypto --bench    host benchmarks
 * Env: CZ_CRYPTO_SLOW=1 adds the RFC 7748 1,000,000-iteration X25519 test;
 *      CZ_TEST_SEED=<n> fixes the random seed (printed otherwise).        */
#define _POSIX_C_SOURCE 200112L
#include <cz/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "crypto_internal.h"
#include "drbg.h"
#include "monocypher.h"
#include "optional/monocypher-ed25519.h"
#include "vectors_rfc.h"

static int fails, checks;
#define CHECK(cond, ...) do {                                                  \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            fails++;                                                           \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)
#define N(a) (sizeof(a) / sizeof((a)[0]))

/* ---- helpers ------------------------------------------------------------- */
static size_t unhex(uint8_t *out, const char *hex)
{
    size_t n = 0;
    for (; hex[0] && hex[1]; hex += 2) {
        unsigned v;
        sscanf(hex, "%2x", &v);
        out[n++] = (uint8_t)v;
    }
    return n;
}
static uint8_t *unhexa(const char *hex, size_t *n)
{
    uint8_t *p = malloc(strlen(hex) / 2 + 1);
    *n = unhex(p, hex);
    return p;
}
static void phex(const uint8_t *p, size_t n)
{
    if (!n)
        printf("-");
    for (size_t i = 0; i < n; i++)
        printf("%02x", p[i]);
}

static uint64_t rs;
static uint64_t rnd64(void)
{
    uint64_t z = (rs += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}
static void rndb(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        p[i] = (uint8_t)rnd64();
}
static size_t rndn(size_t max) { return (size_t)(rnd64() % (max + 1)); }

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* ---- SHA-2 / HMAC ------------------------------------------------------- */
static void test_sha(void)
{
    uint8_t h[64], w[64];
    for (size_t i = 0; i < N(vec_sha); i++) {
        size_t n;
        uint8_t *m = unhexa(vec_sha[i].msg, &n);
        cz_sha256(m, n, h);
        unhex(w, vec_sha[i].sha256);
        CHECK(!memcmp(h, w, 32), "sha256 %s", vec_sha[i].name);
        cz_sha512(m, n, h);
        unhex(w, vec_sha[i].sha512);
        CHECK(!memcmp(h, w, 64), "sha512 %s", vec_sha[i].name);
        free(m);
    }
    /* one million 'a' in 1000-byte pieces */
    uint8_t a[1000];
    memset(a, 'a', sizeof(a));
    cz_sha256_ctx c2;
    cz_sha512_ctx c5;
    cz_sha256_init(&c2);
    cz_sha512_init(&c5);
    for (int i = 0; i < 1000; i++) {
        cz_sha256_update(&c2, a, 1000);
        cz_sha512_update(&c5, a, 1000);
    }
    cz_sha256_final(&c2, h);
    unhex(w, vec_sha256_million_a);
    CHECK(!memcmp(h, w, 32), "sha256 million a");
    cz_sha512_final(&c5, h);
    unhex(w, vec_sha512_million_a);
    CHECK(!memcmp(h, w, 64), "sha512 million a");

    /* random split streaming == one shot; SHA-512 vs Monocypher */
    static uint8_t buf[1200];
    for (int t = 0; t < 600; t++) {
        size_t len = t < 300 ? (size_t)t : rndn(sizeof(buf));
        rndb(buf, len);
        uint8_t o1[64], o2[64], o3[64];
        cz_sha256(buf, len, o1);
        cz_sha256_init(&c2);
        for (size_t off = 0; off < len;) {
            size_t k = rndn(len - off);
            cz_sha256_update(&c2, buf + off, k);
            off += k;
        }
        cz_sha256_final(&c2, o2);
        CHECK(!memcmp(o1, o2, 32), "sha256 stream len %zu", len);
        cz_sha512(buf, len, o1);
        cz_sha512_init(&c5);
        for (size_t off = 0; off < len;) {
            size_t k = rndn(len - off);
            cz_sha512_update(&c5, buf + off, k);
            off += k;
        }
        cz_sha512_final(&c5, o2);
        crypto_sha512(o3, buf, len);
        CHECK(!memcmp(o1, o2, 64) && !memcmp(o1, o3, 64), "sha512 stream/monocypher len %zu", len);
    }
}

static void test_hmac(void)
{
    for (size_t i = 0; i < N(vec_hmac); i++) {
        size_t kl, dl, ml;
        uint8_t *k = unhexa(vec_hmac[i].key, &kl), *d = unhexa(vec_hmac[i].data, &dl);
        uint8_t *m = unhexa(vec_hmac[i].mac, &ml), out[32];
        cz_hmac_sha256(k, kl, d, dl, out);
        CHECK(!memcmp(out, m, ml), "hmac %s", vec_hmac[i].name);
        /* streaming byte by byte, and a copied precomputed context */
        cz_hmac_sha256_ctx c, c2;
        cz_hmac_sha256_init(&c, k, kl);
        c2 = c;
        for (size_t j = 0; j < dl; j++)
            cz_hmac_sha256_update(&c, d + j, 1);
        cz_hmac_sha256_final(&c, out);
        CHECK(!memcmp(out, m, ml), "hmac stream %s", vec_hmac[i].name);
        cz_hmac_sha256_update(&c2, d, dl);
        cz_hmac_sha256_final(&c2, out);
        CHECK(!memcmp(out, m, ml), "hmac ctx copy %s", vec_hmac[i].name);
        free(k); free(d); free(m);
    }
}

/* ---- ChaCha20 / Poly1305 -------------------------------------------------- */
static void test_chacha(void)
{
    for (size_t i = 0; i < N(vec_chacha); i++) {
        const vec_chacha_t *v = &vec_chacha[i];
        size_t n, cn;
        uint8_t key[32], nonce[8];
        unhex(key, v->key);
        unhex(nonce, v->nonce8);
        uint8_t *pt = unhexa(v->pt, &n), *ct = unhexa(v->ct, &cn);
        uint8_t *out = malloc(n + 1);
        cz_chacha20_djb(out, pt, n, key, nonce, v->counter);
        CHECK(n == cn && !memcmp(out, ct, n), "chacha %s", v->name);
        memcpy(out, pt, n);
        cz_chacha20_djb(out, out, n, key, nonce, v->counter);
        CHECK(!memcmp(out, ct, n), "chacha in-place %s", v->name);
        free(pt); free(ct); free(out);
    }
    /* differential vs Monocypher: lengths across the 4-way SIMD path and
     * tails, counters across the 32-bit carry and the 64-bit wrap. */
    static const uint64_t ctrs[] = { 0, 1, 0xfffffffdULL, 0xffffffffULL, 0x1fffffffeULL,
                                     0xfffffffffffffffeULL, 0xffffffffffffffffULL };
    static uint8_t in[1500], o1[1500], o2[1500];
    for (int t = 0; t < 700; t++) {
        uint8_t key[32], nonce[8];
        rndb(key, 32);
        rndb(nonce, 8);
        size_t len = t < 520 ? (size_t)t : rndn(sizeof(in));
        uint64_t ctr = t % 3 ? ctrs[rnd64() % N(ctrs)] : rnd64();
        rndb(in, len);
        cz_chacha20_djb(o1, in, len, key, nonce, ctr);
        crypto_chacha20_djb(o2, in, len, key, nonce, ctr);
        CHECK(!memcmp(o1, o2, len), "chacha vs monocypher len %zu ctr %llx", len, (unsigned long long)ctr);
        cz_chacha20_djb(o1, NULL, len, key, nonce, ctr);
        crypto_chacha20_djb(o2, NULL, len, key, nonce, ctr);
        CHECK(!memcmp(o1, o2, len), "chacha keystream vs monocypher len %zu", len);
    }
}

static void test_poly(void)
{
    for (size_t i = 0; i < N(vec_poly); i++) {
        size_t n;
        uint8_t key[32], tag[16], want[16];
        unhex(key, vec_poly[i].key);
        unhex(want, vec_poly[i].tag);
        uint8_t *m = unhexa(vec_poly[i].msg, &n);
        cz_poly1305(tag, m, n, key);
        CHECK(!memcmp(tag, want, 16), "poly1305 %s", vec_poly[i].name);
        free(m);
    }
    static uint8_t buf[1100];
    for (int t = 0; t < 800; t++) {
        uint8_t key[32], t1[16], t2[16], t3[16];
        size_t len = t < 300 ? (size_t)t : rndn(sizeof(buf));
        rndb(key, 32);
        if (t % 5 == 0)
            memset(buf, 0xff, len);           /* stress carries */
        else
            rndb(buf, len);
        if (t % 7 == 0)
            memset(key, 0xff, 32);
        cz_poly1305(t1, buf, len, key);
        crypto_poly1305(t2, buf, len, key);
        cz__poly1305_ctx c;
        cz__poly1305_init(&c, key);
        for (size_t off = 0; off < len;) {
            size_t k = rndn(len - off);
            cz__poly1305_update(&c, buf + off, k);
            off += k;
        }
        cz__poly1305_final(&c, t3);
        CHECK(!memcmp(t1, t2, 16) && !memcmp(t1, t3, 16), "poly1305 vs monocypher/stream len %zu", len);
    }
}

/* Reference chacha20-poly1305@openssh.com assembled from Monocypher pieces. */
static void ref_chachapoly(const uint8_t key[64], uint32_t seq, uint8_t *out, const uint8_t *in, size_t len)
{
    uint8_t nonce[8], pk[32];
    for (int i = 0; i < 8; i++)
        nonce[i] = (uint8_t)((uint64_t)seq >> (56 - 8 * i));
    crypto_chacha20_djb(pk, NULL, 32, key, nonce, 0);
    crypto_chacha20_djb(out, in, 4, key + 32, nonce, 0);
    crypto_chacha20_djb(out + 4, in + 4, len - 4, key, nonce, 1);
    crypto_poly1305(out + len, out, len, pk);
}

static void test_chachapoly(void)
{
    for (size_t i = 0; i < N(vec_ssh); i++) {
        const vec_ssh_t *v = &vec_ssh[i];
        uint8_t key[64];
        size_t n, en;
        unhex(key, v->key);
        uint8_t *pkt = unhexa(v->pkt, &n), *enc = unhexa(v->enc, &en);
        uint8_t *out = malloc(n + 16), *dec = malloc(n + 16);
        cz_chachapoly_ctx c;
        cz_chachapoly_init(&c, key);
        cz_chachapoly_encrypt(&c, v->seqnr, out, pkt, n);
        CHECK(en == n + 16 && !memcmp(out, enc, en), "chachapoly %s", v->name);
        uint32_t plen = 0;
        cz_chachapoly_get_length(&c, v->seqnr, enc, &plen);
        CHECK(plen == n - 4, "chachapoly length %s", v->name);
        CHECK(cz_chachapoly_decrypt(&c, v->seqnr, dec, enc, n) == 0 && !memcmp(dec, pkt, n),
              "chachapoly decrypt %s", v->name);
        CHECK(cz_chachapoly_decrypt(&c, v->seqnr + 1, dec, enc, n) == -1, "chachapoly wrong seq %s", v->name);
        /* every single-bit flip of ciphertext or tag must be rejected, and
         * the output buffer must stay untouched */
        int bad = 0;
        for (size_t b = 0; b < (n + 16) * 8; b += (n > 64 ? 7 : 1)) {
            enc[b / 8] ^= (uint8_t)(1 << (b % 8));
            memset(dec, 0xAA, n);
            int r = cz_chachapoly_decrypt(&c, v->seqnr, dec, enc, n);
            enc[b / 8] ^= (uint8_t)(1 << (b % 8));
            if (r != -1 || dec[0] != 0xAA || dec[n - 1] != 0xAA)
                bad++;
        }
        CHECK(!bad, "chachapoly tamper %s (%d accepted)", v->name, bad);
        /* in place */
        memcpy(out, pkt, n);
        cz_chachapoly_encrypt(&c, v->seqnr, out, out, n);
        CHECK(!memcmp(out, enc, en), "chachapoly in-place enc %s", v->name);
        CHECK(cz_chachapoly_decrypt(&c, v->seqnr, out, out, n) == 0 && !memcmp(out, pkt, n),
              "chachapoly in-place dec %s", v->name);
        free(pkt); free(enc); free(out); free(dec);
    }
    static uint8_t in[2100], o1[2200], o2[2200];
    for (int t = 0; t < 300; t++) {
        uint8_t key[64];
        rndb(key, 64);
        uint32_t seq = t < 4 ? (uint32_t)(0xFFFFFFFFu - t) : (uint32_t)rnd64();
        size_t len = 4 + (t < 280 ? (size_t)t : rndn(2048));
        rndb(in, len);
        cz_chachapoly_ctx c;
        cz_chachapoly_init(&c, key);
        cz_chachapoly_encrypt(&c, seq, o1, in, len);
        ref_chachapoly(key, seq, o2, in, len);
        CHECK(!memcmp(o1, o2, len + 16), "chachapoly vs ref len %zu seq %u", len, seq);
        uint32_t pl;
        cz_chachapoly_get_length(&c, seq, o1, &pl);
        CHECK(pl == cz__ld32be(in), "chachapoly get_length");
        CHECK(cz_chachapoly_decrypt(&c, seq, o2, o1, len) == 0 && !memcmp(o2, in, len), "chachapoly roundtrip");
    }
}

/* ---- curve25519 ------------------------------------------------------------ */
static void test_x25519(void)
{
    uint8_t s[32], u[32], out[32], want[32];
    for (size_t i = 0; i < N(vec_x25519); i++) {
        unhex(s, vec_x25519[i].scalar);
        unhex(u, vec_x25519[i].u);
        unhex(want, vec_x25519[i].out);
        CHECK(cz_x25519(out, s, u) == 0 && !memcmp(out, want, 32), "x25519 %s", vec_x25519[i].name);
        if (u[0] == 9) {
            cz_x25519_public(out, s);
            CHECK(!memcmp(out, want, 32), "x25519_public %s", vec_x25519[i].name);
        }
    }
    /* RFC 7748 5.2 iteration test */
    uint8_t k[32] = { 9 }, uu[32] = { 9 }, r[32];
    long iters = getenv("CZ_CRYPTO_SLOW") ? 1000000 : 1000;
    double t0 = now_s();
    for (long i = 1; i <= iters; i++) {
        cz_x25519(r, k, uu);
        memcpy(uu, k, 32);
        memcpy(k, r, 32);
        if (i == 1) {
            unhex(want, vec_x25519_iter1);
            CHECK(!memcmp(k, want, 32), "x25519 1 iteration");
        } else if (i == 1000) {
            unhex(want, vec_x25519_iter1000);
            CHECK(!memcmp(k, want, 32), "x25519 1000 iterations");
        } else if (i == 1000000) {
            unhex(want, vec_x25519_iter1000000);
            CHECK(!memcmp(k, want, 32), "x25519 1000000 iterations");
        }
    }
    printf("  x25519 %ld iterations: %.2f s\n", iters, now_s() - t0);

    /* small-order points: shared secret is zero -> must be rejected */
    static const char *low[] = {
        "0000000000000000000000000000000000000000000000000000000000000000",
        "0100000000000000000000000000000000000000000000000000000000000000",
        "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800",
        "5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f1157",
        "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
        "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
        "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
    };
    for (size_t i = 0; i < N(low); i++) {
        rndb(s, 32);
        unhex(u, low[i]);
        CHECK(cz_x25519(out, s, u) == -1, "x25519 low order %zu accepted", i);
    }
    /* DH agreement */
    for (int t = 0; t < 50; t++) {
        uint8_t a[32], b[32], pa[32], pb[32], k1[32], k2[32];
        rndb(a, 32);
        rndb(b, 32);
        cz_x25519_public(pa, a);
        cz_x25519_public(pb, b);
        CHECK(cz_x25519(k1, a, pb) == 0 && cz_x25519(k2, b, pa) == 0 && !memcmp(k1, k2, 32), "x25519 DH");
    }
}

static void add_L(uint8_t s[32])
{
    static const uint8_t L[32] = { 0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7,
                                   0xa2, 0xde, 0xf9, 0xde, 0x14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                   0, 0, 0, 0, 0x10 };
    unsigned c = 0;
    for (int i = 0; i < 32; i++) {
        c += s[i] + L[i];
        s[i] = (uint8_t)c;
        c >>= 8;
    }
}

static void test_ed25519(void)
{
    for (size_t i = 0; i < N(vec_ed25519); i++) {
        const vec_ed25519_t *v = &vec_ed25519[i];
        uint8_t sk[32], pk[32], want[64], sig[64], pub[32], other[32];
        size_t n;
        unhex(sk, v->sk);
        unhex(pk, v->pk);
        unhex(want, v->sig);
        uint8_t *m = unhexa(v->msg, &n);
        cz_ed25519_public(pub, sk);
        CHECK(!memcmp(pub, pk, 32), "ed25519 public %s", v->name);
        cz_ed25519_sign(sig, sk, pk, m, n);
        CHECK(!memcmp(sig, want, 64), "ed25519 sign %s", v->name);
        /* a wrong public key hint must not change the signature */
        memset(other, 0x42, 32);
        cz_ed25519_sign(sig, sk, other, m, n);
        CHECK(!memcmp(sig, want, 64), "ed25519 sign ignores bad pub %s", v->name);
        CHECK(cz_ed25519_verify(want, pk, m, n) == 0, "ed25519 verify %s", v->name);
        sig[0] ^= 1;
        CHECK(cz_ed25519_verify(sig, pk, m, n) != 0, "ed25519 bad R %s", v->name);
        sig[0] ^= 1;
        sig[40] ^= 1;
        CHECK(cz_ed25519_verify(sig, pk, m, n) != 0, "ed25519 bad S %s", v->name);
        sig[40] ^= 1;
        if (n) {
            m[n / 2] ^= 0x80;
            CHECK(cz_ed25519_verify(sig, pk, m, n) != 0, "ed25519 bad msg %s", v->name);
            m[n / 2] ^= 0x80;
        }
        pk[5] ^= 4;
        CHECK(cz_ed25519_verify(sig, pk, m, n) != 0, "ed25519 bad key %s", v->name);
        pk[5] ^= 4;
        /* non-canonical S (S + L) must be rejected (RFC 8032 5.1.7) */
        memcpy(sig, want, 64);
        add_L(sig + 32);
        CHECK(cz_ed25519_verify(sig, pk, m, n) != 0, "ed25519 S+L accepted %s", v->name);
        free(m);
    }
    for (int t = 0; t < 40; t++) {
        uint8_t seed[32], pub[32], sig[64], msg[300];
        size_t len = rndn(sizeof(msg));
        rndb(seed, 32);
        rndb(msg, len);
        cz_ed25519_public(pub, seed);
        cz_ed25519_sign(sig, seed, pub, msg, len);
        CHECK(cz_ed25519_verify(sig, pub, msg, len) == 0, "ed25519 random roundtrip");
    }
}

/* ---- AES -------------------------------------------------------------------- */
static void ctr_inc(uint8_t c[16])
{
    for (int i = 15; i >= 0 && ++c[i] == 0; i--)
        ;
}

static void test_aes(void)
{
    cz_aes_ctx c;
    for (size_t i = 0; i < N(vec_aes); i++) {
        uint8_t key[32], pt[16], ct[16], out[16];
        size_t kl = unhex(key, vec_aes[i].key);
        unhex(pt, vec_aes[i].pt);
        unhex(ct, vec_aes[i].ct);
        cz_aes_init(&c, key, kl);
        cz_aes_encrypt_block(&c, pt, out);
        CHECK(!memcmp(out, ct, 16) && c.rounds == (int)kl / 4 + 6, "aes %s", vec_aes[i].name);
    }
    for (size_t i = 0; i < N(vec_aes_ctr); i++) {
        const vec_aes_ctr_t *v = &vec_aes_ctr[i];
        uint8_t key[32], ctr[16], ctr2[16], pt[64], ct[64], out[64];
        size_t kl = unhex(key, v->key);
        unhex(ctr, v->ctr);
        memcpy(ctr2, ctr, 16);
        unhex(pt, v->pt);
        unhex(ct, v->ct);
        cz_aes_init(&c, key, kl);
        cz_aes_ctr(&c, ctr, out, pt, 64);
        CHECK(!memcmp(out, ct, 64), "aes-ctr %s", v->name);
        for (int b = 0; b < 4; b++)              /* block by block, in place */
            cz_aes_ctr(&c, ctr2, pt + 16 * b, pt + 16 * b, 16);
        CHECK(!memcmp(pt, ct, 64) && !memcmp(ctr, ctr2, 16), "aes-ctr split %s", v->name);
    }
    uint8_t key[32];
    cz_aes_init(&c, key, 20);
    CHECK(c.rounds == 0, "aes bad key length");
    /* CTR vs block-by-block encryption with an independent counter, across
     * the 128-bit wrap and byte carries. */
    static uint8_t in[700], o1[700], o2[700];
    for (int t = 0; t < 200; t++) {
        uint8_t ctr[16], c2[16], ks[16];
        size_t kl = 16 + 8 * (t % 3);
        rndb(key, kl);
        rndb(ctr, 16);
        if (t % 4 == 0)
            memset(ctr + 8, 0xff, 8);
        if (t % 8 == 0)
            memset(ctr, 0xff, 16);
        ctr[15] = (uint8_t)(0xfc + (t & 3));
        memcpy(c2, ctr, 16);
        size_t len = rndn(sizeof(in));
        rndb(in, len);
        cz_aes_init(&c, key, kl);
        cz_aes_ctr(&c, ctr, o1, in, len);
        for (size_t off = 0; off < len; off += 16) {
            cz_aes_encrypt_block(&c, c2, ks);
            ctr_inc(c2);
            for (size_t j = 0; j < 16 && off + j < len; j++)
                o2[off + j] = in[off + j] ^ ks[j];
        }
        CHECK(!memcmp(o1, o2, len) && !memcmp(ctr, c2, 16), "aes-ctr vs blocks len %zu", len);
    }
}

/* ---- base64 / misc ---------------------------------------------------------- */
static void test_base64(void)
{
    static const char *raw[] = { "", "f", "fo", "foo", "foob", "fooba", "foobar" };
    static const char *enc[] = { "", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy" };
    char out[64];
    uint8_t dec[64];
    for (size_t i = 0; i < N(raw); i++) {
        size_t n = strlen(raw[i]);
        CHECK(cz_base64_encode(out, sizeof(out), raw[i], n) == strlen(enc[i]) && !strcmp(out, enc[i]),
              "base64 enc '%s'", raw[i]);
        CHECK(cz_base64_decode(dec, sizeof(dec), enc[i], strlen(enc[i])) == (int)n && !memcmp(dec, raw[i], n),
              "base64 dec '%s'", enc[i]);
    }
    /* every byte value as the first character of a quartet */
    static const char alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int bad = 0;
    for (int ch = 1; ch < 256; ch++) {
        char q[5] = { (char)ch, 'A', 'A', 'A', 0 };
        int r = cz_base64_decode(dec, sizeof(dec), q, 4);
        const char *p = strchr(alpha, ch);
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (r != 2)               /* skipped: "AAA" = 18 bits = 2 bytes */
                bad++;
        } else if (ch == '=') {
            if (r != -1)
                bad++;
        } else if (p) {
            if (r != 3 || dec[0] != (uint8_t)((p - alpha) << 2))
                bad++;
        } else if (r != -1) {
            bad++;
        }
    }
    CHECK(!bad, "base64 alphabet (%d wrong)", bad);
    CHECK(cz_base64_decode(dec, sizeof(dec), "Zg", 2) == 1 && dec[0] == 'f', "base64 unpadded");
    CHECK(cz_base64_decode(dec, sizeof(dec), "Zm9v\nYmFy\r\n", 12) == 6, "base64 whitespace");
    CHECK(cz_base64_decode(dec, sizeof(dec), "Zm9vYmFy\0garbage", 16) == 6, "base64 stops at NUL");
    CHECK(cz_base64_decode(dec, sizeof(dec), "Z", 1) == -1, "base64 dangling");
    CHECK(cz_base64_decode(dec, sizeof(dec), "Zg=", 3) == -1, "base64 short pad");
    CHECK(cz_base64_decode(dec, sizeof(dec), "Zg===", 5) == -1, "base64 long pad");
    CHECK(cz_base64_decode(dec, sizeof(dec), "Zg==Zg==", 8) == -1, "base64 data after pad");
    CHECK(cz_base64_decode(dec, 5, "Zm9vYmFy", 8) == -1, "base64 small out");
    CHECK(cz_base64_encode(out, 8, "foobar", 6) == 0 && cz_base64_encode(out, 9, "foobar", 6) == 8,
          "base64 enc outlen");
    for (int t = 0; t < 300; t++) {
        uint8_t in[200];
        char e[300];
        size_t len = rndn(sizeof(in));
        rndb(in, len);
        size_t el = cz_base64_encode(e, sizeof(e), in, len);
        CHECK(el == CZ_BASE64_ENCODED_LEN(len), "base64 len");
        uint8_t d[200];
        CHECK(cz_base64_decode(d, sizeof(d), e, el) == (int)len && !memcmp(d, in, len), "base64 roundtrip %zu", len);
    }
}

static void test_misc(void)
{
    uint8_t a[100], b[100];
    rndb(a, 100);
    memcpy(b, a, 100);
    CHECK(cz_ct_memeq(a, b, 100) == 1 && cz_ct_memeq(a, b, 0) == 1, "ct_memeq equal");
    for (int i = 0; i < 100; i++) {
        b[i] ^= (uint8_t)(1 << (i % 8));
        CHECK(cz_ct_memeq(a, b, 100) == 0, "ct_memeq diff at %d", i);
        b[i] = a[i];
    }
    cz_secure_zero(a, 100);
    int nz = 0;
    for (int i = 0; i < 100; i++)
        nz |= a[i];
    CHECK(!nz, "secure_zero");
    char err[64];
    int f = cz_crypto_selftest(err, sizeof(err));
    CHECK(f == 0, "cz_crypto_selftest: %d failures, first: %s", f, err);
}

/* DRBG core: compare with the construction documented in drbg.h. */
static void test_drbg(void)
{
    cz__drbg_t d;
    memset(&d, 0, sizeof(d));
    cz__drbg_mix(&d, "seed", 4);
    uint8_t k0[32], ks[256], h[64], zero8[8] = { 0 };
    cz_sha512_ctx c;
    uint8_t zkey[32] = { 0 };
    cz_sha512_init(&c);
    cz_sha512_update(&c, "cz-drbg", 7);
    cz_sha512_update(&c, zkey, 32);
    cz_sha512_update(&c, "seed", 4);
    cz_sha512_final(&c, h);
    memcpy(k0, h, 32);
    CHECK(!memcmp(d.key, k0, 32), "drbg mix");
    uint8_t out[40];
    cz__drbg_generate(&d, out, 16);
    cz_chacha20_djb(ks, NULL, 256, k0, zero8, 0);
    CHECK(!memcmp(out, ks + 32, 16) && !memcmp(d.key, ks, 32), "drbg small");
    int nz = 0;
    for (int i = 0; i < 16; i++)
        nz |= d.buf[i];
    CHECK(!nz && d.avail == CZ__DRBG_BUF - 16, "drbg served bytes wiped");
    cz__drbg_generate(&d, out, 20);
    CHECK(!memcmp(out, ks + 48, 20), "drbg small 2");
    /* large path */
    uint8_t k1[32], big[1000], ref[1064];
    memcpy(k1, d.key, 32);
    cz__drbg_generate(&d, big, sizeof(big));
    cz_chacha20_djb(ref, NULL, sizeof(ref), k1, zero8, 0);
    CHECK(!memcmp(big, ref + 64, sizeof(big)) && !memcmp(d.key, ref, 32), "drbg large");
    /* buffered bytes still pending are unaffected by the large path */
    cz__drbg_generate(&d, out, 8);
    CHECK(!memcmp(out, ks + 68, 8), "drbg buffer continuity");
    cz__drbg_mix(&d, "x", 1);
    CHECK(d.avail == 0, "drbg mix drops buffer");
}

/* ---- cross-check emission for xcheck.py ------------------------------------- */
static void emit(int n)
{
    static uint8_t a[2200], b[2200];
    for (int t = 0; t < n; t++) {
        size_t len = t < 140 ? (size_t)t : rndn(1000);
        uint8_t key[64], out[64];
        rndb(a, len);
        cz_sha256(a, len, out);
        printf("sha256 "); phex(a, len); printf(" "); phex(out, 32); printf("\n");
        cz_sha512(a, len, out);
        printf("sha512 "); phex(a, len); printf(" "); phex(out, 64); printf("\n");
        uint8_t kb[150];
        size_t kl = rndn(sizeof(kb));
        rndb(kb, kl);
        cz_hmac_sha256(kb, kl, a, len, out);
        printf("hmac "); phex(kb, kl); printf(" "); phex(a, len); printf(" "); phex(out, 32); printf("\n");

        uint8_t nonce[8];
        rndb(key, 32);
        rndb(nonce, 8);
        uint64_t ctr = t % 4 == 0 ? 0xfffffffeULL : t % 4 == 1 ? rnd64() : (uint64_t)t;
        size_t cl = t < 70 ? (size_t)t * 9 : rndn(1200);
        rndb(a, cl);
        cz_chacha20_djb(b, a, cl, key, nonce, ctr);
        printf("chacha "); phex(key, 32); printf(" "); phex(nonce, 8);
        printf(" %llu ", (unsigned long long)ctr); phex(a, cl); printf(" "); phex(b, cl); printf("\n");

        rndb(key, 32);
        cz_poly1305(out, a, len, key);
        printf("poly "); phex(key, 32); printf(" "); phex(a, len); printf(" "); phex(out, 16); printf("\n");

        rndb(key, 64);
        uint32_t seq = t < 3 ? 0xFFFFFFFFu - t : (uint32_t)rnd64();
        size_t pl = (t < 100 ? (size_t)t : rndn(2000)) + 4;
        rndb(a, pl);
        cz__st32be(a, (uint32_t)(pl - 4));
        cz_chachapoly_ctx cc;
        cz_chachapoly_init(&cc, key);
        cz_chachapoly_encrypt(&cc, seq, b, a, pl);
        printf("ssh "); phex(key, 64); printf(" %u ", seq); phex(a, pl); printf(" "); phex(b, pl + 16); printf("\n");

        if (t % 4 == 0) {
            uint8_t s[32], u[32], r[32];
            rndb(s, 32);
            rndb(u, 32);
            cz_x25519(r, s, u);
            printf("x25519 "); phex(s, 32); printf(" "); phex(u, 32); printf(" "); phex(r, 32); printf("\n");
            uint8_t pub[32], sig[64];
            size_t ml = rndn(200);
            cz_ed25519_public(pub, s);
            cz_ed25519_sign(sig, s, pub, a, ml);
            printf("ed25519 "); phex(s, 32); printf(" "); phex(pub, 32); printf(" "); phex(a, ml);
            printf(" "); phex(sig, 64); printf("\n");
        }
        if (t % 2 == 0) {
            uint8_t c0[16], c1[16];
            size_t kl2 = 16 + 8 * (t % 3);
            rndb(key, kl2);
            rndb(c0, 16);
            if (t % 6 == 0)
                memset(c0 + 4, 0xff, 12);
            memcpy(c1, c0, 16);
            size_t al = rndn(200);
            rndb(a, al);
            cz_aes_ctx ac;
            cz_aes_init(&ac, key, kl2);
            cz_aes_ctr(&ac, c1, b, a, al);
            printf("aesctr "); phex(key, kl2); printf(" "); phex(c0, 16); printf(" "); phex(a, al);
            printf(" "); phex(b, al); printf(" "); phex(c1, 16); printf("\n");
        }
        char e[300];
        size_t bl = rndn(150);
        rndb(a, bl);
        cz_base64_encode(e, sizeof(e), a, bl);
        printf("b64 "); phex(a, bl); printf(" %s\n", bl ? e : "-");
    }
}

/* ---- host benchmarks ------------------------------------------------------------ */
static void bench(void)
{
    static uint8_t buf[1 << 16];
    uint8_t key[64], out[64], pub[32], sig[64], nonce[8] = { 0 };
    rndb(key, 64);
    double t0;
    int n;
#define OPS(name, body) do { t0 = now_s(); n = 0; do { body; n++; } while (now_s() - t0 < 0.3); \
        printf("  %-24s %9.1f us/op\n", name, (now_s() - t0) / n * 1e6); } while (0)
#define RATE(name, body) do { t0 = now_s(); n = 0; do { body; n++; } while (now_s() - t0 < 0.3); \
        printf("  %-24s %9.1f MB/s\n", name, (double)n * sizeof(buf) / (now_s() - t0) / 1048576); } while (0)
    OPS("x25519", cz_x25519(out, key, key + 32));
    cz_ed25519_public(pub, key);
    OPS("ed25519 sign", cz_ed25519_sign(sig, key, pub, buf, 64));
    OPS("ed25519 verify", cz_ed25519_verify(sig, pub, buf, 64));
    RATE("chacha20", cz_chacha20_djb(buf, buf, sizeof(buf), key, nonce, 0));
    RATE("chacha20 (monocypher)", crypto_chacha20_djb(buf, buf, sizeof(buf), key, nonce, 0));
    RATE("poly1305", cz_poly1305(out, buf, sizeof(buf), key));
    cz_chachapoly_ctx cc;
    cz_chachapoly_init(&cc, key);
    RATE("chachapoly@openssh", cz_chachapoly_encrypt(&cc, 1, buf, buf, sizeof(buf) - 16));
    RATE("sha256", cz_sha256(buf, sizeof(buf), out));
    RATE("sha512", cz_sha512(buf, sizeof(buf), out));
    cz_aes_ctx ac;
    uint8_t ctr[16] = { 0 };
    cz_aes_init(&ac, key, 16);
    RATE("aes128-ctr", cz_aes_ctr(&ac, ctr, buf, buf, sizeof(buf)));
}

int main(int argc, char **argv)
{
    const char *s = getenv("CZ_TEST_SEED");
    rs = s ? strtoull(s, NULL, 0) : (uint64_t)time(NULL);
    if (argc > 2 && !strcmp(argv[1], "--emit")) {
        rs = 12345 + (uint64_t)atoi(argv[2]);
        emit(atoi(argv[2]));
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "--bench")) {
        bench();
        return 0;
    }
    printf("lib/crypto host tests (seed %llu)\n", (unsigned long long)rs);
    struct { const char *name; void (*fn)(void); } tests[] = {
        { "sha", test_sha }, { "hmac", test_hmac }, { "chacha20", test_chacha }, { "poly1305", test_poly },
        { "chachapoly", test_chachapoly }, { "x25519", test_x25519 }, { "ed25519", test_ed25519 },
        { "aes", test_aes }, { "base64", test_base64 }, { "misc", test_misc }, { "drbg", test_drbg },
    };
    for (size_t i = 0; i < N(tests); i++) {
        int f0 = fails, c0 = checks;
        tests[i].fn();
        printf("  %-12s %5d checks %s\n", tests[i].name, checks - c0, fails == f0 ? "ok" : "FAILED");
    }
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
