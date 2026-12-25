/* Known-answer self test of every primitive (portable; run on the target by
 * `crypto test` / CZ_SELFTEST_CRYPTO and by the host test suite).
 * Vectors: FIPS 180-4, RFC 4231, RFC 8439 (DJB layout), RFC 7748, RFC 8032,
 * FIPS-197, SP 800-38A, the GCM paper, RFC 6979, RFC 4648 and an OpenSSH chacha20-poly1305 packet
 * (computed by tests/host/crypto/pyref.py from the OpenSSH spec). */
#include <cz/crypto.h>
#include "crypto_internal.h"

static int hexval(char c)
{
    return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
}

static size_t unhex(uint8_t *out, const char *hex)
{
    size_t n = 0;
    while (hex[0] && hex[1]) {
        out[n++] = (uint8_t)(hexval(hex[0]) << 4 | hexval(hex[1]));
        hex += 2;
    }
    return n;
}

typedef struct {
    int fails;
    char *err;
    size_t errlen;
} kat_t;

static void check(kat_t *k, int ok, const char *name)
{
    if (ok)
        return;
    if (!k->fails && k->err && k->errlen) {
        size_t i = 0;
        for (; name[i] && i + 1 < k->errlen; i++)
            k->err[i] = name[i];
        k->err[i] = 0;
    }
    k->fails++;
}

static int eqhex(const uint8_t *got, const char *hex)
{
    uint8_t want[160];
    size_t n = unhex(want, hex);
    return memcmp(got, want, n) == 0;
}

static void kat_hash(kat_t *k)
{
    uint8_t h[64];
    cz_sha256("abc", 3, h);
    check(k, eqhex(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha256");
    cz_sha512("abc", 3, h);
    check(k, eqhex(h, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                      "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"), "sha512");
    /* two-block message, streamed in odd pieces */
    static const char m[] = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
                            "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    cz_sha512_ctx c;
    cz_sha512_init(&c);
    cz_sha512_update(&c, m, 3);
    cz_sha512_update(&c, m + 3, 97);
    cz_sha512_update(&c, m + 100, sizeof(m) - 1 - 100);
    cz_sha512_final(&c, h);
    check(k, eqhex(h, "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
                      "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909"), "sha512 stream");
    cz_hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, h);
    check(k, eqhex(h, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"), "hmac-sha256");
}

static void kat_chacha(kat_t *k)
{
    uint8_t key[32], nonce[8], buf[320], ref[320];
    /* RFC 8439 A.1 #4 (key 00ff00.., counter 2) */
    memset(key, 0, 32);
    key[1] = 0xff;
    memset(nonce, 0, 8);
    cz_chacha20_djb(buf, NULL, 64, key, nonce, 2);
    check(k, eqhex(buf, "72d54dfbf12ec44b362692df94137f328fea8da73990265ec1bbbea1ae9af0ca"
                        "13b25aa26cb4a648cb9b9d1be65b2c0924a66c54d545ec1b7374f4872e99f096"), "chacha20 A.1#4");
    /* 4-way SIMD path == scalar path, across a 32-bit counter carry */
    for (int i = 0; i < 32; i++)
        key[i] = (uint8_t)(i * 29 + 1);
    for (int i = 0; i < 8; i++)
        nonce[i] = (uint8_t)(i + 0x40);
    cz_chacha20_djb(buf, NULL, 300, key, nonce, 0xfffffffeULL);
    for (int b = 0; b < 5; b++)
        cz_chacha20_djb(ref + 64 * b, NULL, 64, key, nonce, 0xfffffffeULL + (uint64_t)b);
    check(k, memcmp(buf, ref, 300) == 0, "chacha20 simd/scalar");
    /* RFC 8439 2.5.2 */
    static const char msg[] = "Cryptographic Forum Research Group";
    uint8_t pk[32], tag[16];
    unhex(pk, "85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b");
    cz_poly1305(tag, msg, sizeof(msg) - 1, pk);
    check(k, eqhex(tag, "a8061dc1305136c6c22b8baf0c0127a9"), "poly1305");
}

static void kat_chachapoly(kat_t *k)
{
    uint8_t key[64], pkt[32], buf[48];
    cz_chachapoly_ctx c;
    unhex(key, "070e151c232a31383f464d545b626970777e858c939aa1a8afb6bdc4cbd2d9e0"
               "e7eef5fc030a11181f262d343b424950575e656c737a81888f969da4abb2b9c0");
    unhex(pkt, "0000001c05121f2c394653606d7a8794a1aebbc8d5e2effc091623303d4a5764");
    static const char enc[] = "436b159e9a5f634dba55e4d8750f5b5a5ebe05e997518dd1b502058cf56ea660"
                              "c53e041055eab5454f0d8662cae19186";
    cz_chachapoly_init(&c, key);
    cz_chachapoly_encrypt(&c, 7, buf, pkt, 32);
    check(k, eqhex(buf, enc), "chachapoly encrypt");
    uint32_t len = 0;
    cz_chachapoly_get_length(&c, 7, buf, &len);
    check(k, len == 28, "chachapoly length");
    check(k, cz_chachapoly_decrypt(&c, 7, buf, buf, 32) == 0 && memcmp(buf, pkt, 32) == 0, "chachapoly decrypt");
    cz_chachapoly_encrypt(&c, 7, buf, pkt, 32);
    buf[40] ^= 1;
    check(k, cz_chachapoly_decrypt(&c, 7, buf, buf, 32) == -1, "chachapoly tamper");
    cz_secure_zero(&c, sizeof(c));
}

static void kat_aead(kat_t *k)
{
    /* RFC 8439 2.8.2, and the same message in draft-irtf-cfrg-xchacha A.3.1 */
    static const char pt[] = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    enum { PT = sizeof(pt) - 1 };
    uint8_t key[32], ad[12], n[24], buf[PT + 16];
    for (int i = 0; i < 32; i++)
        key[i] = (uint8_t)(0x80 + i);
    unhex(ad, "50515253c0c1c2c3c4c5c6c7");
    unhex(n, "070000004041424344454647");
    cz_chacha20poly1305_encrypt(buf, (const uint8_t *)pt, PT, ad, 12, n, key);
    check(k, eqhex(buf, "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e"
                         "8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c"
                         "9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576d265"
                         "86cec64b61161ae10b594f09e26a7e902ecbd0600691"), "aead encrypt");
    check(k, cz_chacha20poly1305_decrypt(buf, buf, PT, ad, 12, n, key) == 0 && !memcmp(buf, pt, PT), "aead decrypt");
    for (int i = 0; i < 24; i++)
        n[i] = (uint8_t)(0x40 + i);
    cz_xchacha20poly1305_encrypt(buf, (const uint8_t *)pt, PT, ad, 12, n, key);
    check(k, eqhex(buf, "bd6d179d3e83d43b9576579493c0e939572a1700252bfaccbed2902c21396cbb731c7f1b"
                         "0b4aa6440bf3a82f4eda7e39ae64c6708c54c216cb96b72e1213b4522f8c9ba40db5d945"
                         "b11b69b982c1bb9e3f3fac2bc369488f76b2383565d3fff921f9664c97637da9768812f6"
                         "15c68b13b52ec0875924c1c7987947deafd8780acf49"), "xaead encrypt");
    buf[PT] ^= 1;
    check(k, cz_xchacha20poly1305_decrypt(buf, buf, PT, ad, 12, n, key) == -1, "xaead tamper");
    buf[PT] ^= 1;
    check(k, cz_xchacha20poly1305_decrypt(buf, buf, PT, ad, 12, n, key) == 0 && !memcmp(buf, pt, PT), "xaead decrypt");
}

static void kat_curve(kat_t *k)
{
    uint8_t s[32], u[32], out[32], seed[32], pub[32], sig[64];
    unhex(s, "a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4");
    unhex(u, "e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c");
    check(k, cz_x25519(out, s, u) == 0 &&
             eqhex(out, "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552"), "x25519");
    unhex(s, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    cz_x25519_public(out, s);
    check(k, eqhex(out, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a"), "x25519 public");
    memset(u, 0, 32);
    check(k, cz_x25519(out, s, u) == -1, "x25519 low order");

    unhex(seed, "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb");
    cz_ed25519_public(pub, seed);
    check(k, eqhex(pub, "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"), "ed25519 public");
    static const uint8_t m[1] = { 0x72 };
    cz_ed25519_sign(sig, seed, pub, m, 1);
    check(k, eqhex(sig, "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
                        "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"), "ed25519 sign");
    check(k, cz_ed25519_verify(sig, pub, m, 1) == 0, "ed25519 verify");
    sig[63] ^= 0x10;
    check(k, cz_ed25519_verify(sig, pub, m, 1) != 0, "ed25519 reject");
}

static void kat_aes(kat_t *k)
{
    uint8_t key[32], in[64], out[64], ctr[16];
    cz_aes_ctx c;
    for (int i = 0; i < 32; i++)
        key[i] = (uint8_t)i;
    unhex(in, "00112233445566778899aabbccddeeff");
    cz_aes_init(&c, key, 16);
    cz_aes_encrypt_block(&c, in, out);
    check(k, eqhex(out, "69c4e0d86a7b0430d8cdb78070b4c55a"), "aes128");
    cz_aes_init(&c, key, 24);
    cz_aes_encrypt_block(&c, in, out);
    check(k, eqhex(out, "dda97ca4864cdfe06eaf70a0ec0d7191"), "aes192");
    cz_aes_init(&c, key, 32);
    cz_aes_encrypt_block(&c, in, out);
    check(k, eqhex(out, "8ea2b7ca516745bfeafc49904b496089"), "aes256");
    unhex(key, "2b7e151628aed2a6abf7158809cf4f3c");
    unhex(ctr, "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    unhex(in, "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
              "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
    cz_aes_init(&c, key, 16);
    cz_aes_ctr(&c, ctr, out, in, 64);
    check(k, eqhex(out, "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"
                        "5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee") &&
             eqhex(ctr, "f0f1f2f3f4f5f6f7f8f9fafbfcfdff03"), "aes128-ctr");
    /* SP 800-38A F.2.2: CBC-AES128 decryption (first block) */
    unhex(ctr, "000102030405060708090a0b0c0d0e0f");
    unhex(out, "7649abac8119b246cee98e9b12e9197d");
    cz_aes_cbc_decrypt(&c, ctr, out, out, 16);
    check(k, eqhex(out, "6bc1bee22e409f96e93d7e117393172a"), "aes128-cbc-dec");
    /* GCM test case 2 (McGrew & Viega): zero key and IV, one zero block */
    uint8_t tag[16];
    memset(key, 0, 16);
    memset(in, 0, 16);
    check(k, cz_aes_gcm_encrypt(key, 16, key, 12, NULL, 0, in, 16, tag) == 0 &&
             eqhex(in, "0388dace60b6a392f328c2b971b2fe78") && eqhex(tag, "ab6e47d42cec13bdf53a67b21257bddf"),
          "aes128-gcm");
    cz_secure_zero(&c, sizeof(c));
}

/* SHA-1, SHA-384 and an RFC 6979 P-256 signature (legacy.c, BearSSL) */
static void kat_legacy(kat_t *k)
{
    uint8_t h[48], x[32], sig[CZ_EC_MAX_SIG];
    cz_sha1("abc", 3, h);
    check(k, eqhex(h, "a9993e364706816aba3e25717850c26c9cd0d89d"), "sha1");
    cz_sha384("abc", 3, h);
    check(k, eqhex(h, "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                      "8086072ba1e7cc2358baeca134c825a7"), "sha384");
    unhex(x, "c9afa9d845ba75166b5c215767b1d6934e50c3db36e89b127b8a622b120f6721");
    cz_sha256("sample", 6, h);
    check(k, cz_ecdsa_sign(CZ_EC_P256, x, 32, CZ_HASH_SHA256, h, sig, false) == 64 &&
             eqhex(sig, "efd48b2aacb6a8fd1140dd9cd45e81d69d2c877b56aaf991c34d0ea84eaf3716"
                        "f7cb1c942d657c41d436c7a1b6e29f65f3e900dbb9aff4064dc4ab2f843acda8"), "ecdsa-p256");
    cz_secure_zero(x, sizeof(x));
}

static void kat_misc(kat_t *k)
{
    char b64[16];
    uint8_t raw[8];
    check(k, cz_base64_encode(b64, sizeof(b64), "foobar", 6) == 8 && memcmp(b64, "Zm9vYmFy", 9) == 0, "base64 enc");
    check(k, cz_base64_decode(raw, sizeof(raw), "Zm9vYg==", 8) == 4 && memcmp(raw, "foob", 4) == 0, "base64 dec");
    check(k, cz_base64_decode(raw, sizeof(raw), "Zm9v!", 5) == -1, "base64 reject");
    check(k, cz_ct_memeq("abcd", "abcd", 4) == 1 && cz_ct_memeq("abcd", "abce", 4) == 0, "ct_memeq");
}

int cz_crypto_selftest(char *err, size_t errlen)
{
    kat_t k = { 0, err, errlen };
    if (err && errlen)
        err[0] = 0;
    kat_hash(&k);
    kat_chacha(&k);
    kat_chachapoly(&k);
    kat_aead(&k);
    kat_curve(&k);
    kat_aes(&k);
    kat_legacy(&k);
    kat_misc(&k);
    return k.fails;
}
