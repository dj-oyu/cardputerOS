/* Host unit tests for net/tailscale and the vendored crypto it relies on.
 *
 * Everything runs offline, with ASan/UBSan, and no fixture contains secret
 * material (fake tailnet names and TEST-NET addresses only). Sections:
 *   1. Crypto known answers and cross-implementation checks:
 *      - BLAKE2s against OpenSSL-measured digests (calibrated in this round:
 *        "abc" -> 508c5e8c... and empty -> 69217a30...),
 *      - X25519 (RFC 7748), the AEADs and crypto_box as the vendored code calls
 *        them (net/tailscale/shim on lib/crypto), against the answers of the
 *        code that wireguard-lwip and MicroLink brought.
 *   2. Noise ts2021 handshake framing through the vendored ml_noise.c plus a
 *      responder written here; agreement between the vendored key schedule and
 *      the Noise spec order is measured and reported, not assumed.
 *   3. STUN request/response framing + transaction-id anti-spoofing.
 *   4. DISCO ping/pong/call-me-maybe build/parse, wrong sender key rejected,
 *      tampered MAC rejected.
 *   5. MapResponse JSON -> peer table, resolve rules and their negatives,
 *      Expired -> -CZ_EAUTH, PeersRemoved.
 *   6. State machine transitions and credential redaction: a key value must
 *      vanish from every form it appears in (JSON, key=value, --auth-key). */
#include "cz/tailscale.h"
#include "cz/crypto.h"
#include "ts_priv.h"

#include "blake2s.h"
#include "x25519.h"
#include "chacha20poly1305.h"
#include "nacl_box.h"
#include "ml_noise_aead.h"
#include "microlink_internal.h"

#include <stdio.h>
#include <string.h>

int checks = 0, fails = 0;
#define CHECK(cond, ...) do {                                            \
    checks++;                                                            \
    if (!(cond)) {                                                       \
        fails++;                                                         \
        printf("FAIL %s:%d ", __func__, __LINE__);                      \
        printf(__VA_ARGS__);                                             \
        printf("\n");                                                     \
    }                                                                    \
} while (0)

void host_random_reseed(unsigned long long seed);

static void unhex(u8 *out, const char *s, size_t nbytes)
{
    for (size_t i = 0; i < nbytes; i++) {
        unsigned b = 0;
        sscanf(s + 2 * i, "%2x", &b);
        out[i] = (u8)b;
    }
}

static void tohex(const u8 *p, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++)
        sprintf(out + 2 * i, "%02x", p[i]);
    out[2 * n] = '\0';
}

/* ------------------------------------------------------- 1. crypto answers */

static void test_unhex_helper(void)
{
    u8 k[32];
    unhex(k, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", 32);
    CHECK(k[0] == 0x00 && k[31] == 0x1f, "unhex helper decodes");
}

static void test_blake2s(void)
{
    u8 d[32];
    char got[65];

    blake2s(d, 32, NULL, 0, (const uint8_t *)"abc", 3);
    tohex(d, 32, got);
    CHECK(strcmp(got, "508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982") == 0,
          "BLAKE2s(abc)=%s want 508c5e8c..5982", got);

    blake2s(d, 32, NULL, 0, NULL, 0);
    tohex(d, 32, got);
    CHECK(strcmp(got, "69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9") == 0,
          "BLAKE2s(empty)=%.16s..", got);

    /* Keyed BLAKE2s (HMAC-style key, 32 bytes): the Noise handshake hashes
     * use unkeyed, but keyed form must also be stable. */
    u8 key[32];
    memset(key, 7, sizeof(key));
    blake2s(d, 32, key, sizeof(key), (const uint8_t *)"x", 1);
    CHECK(d[0] != 0, "keyed BLAKE2s produced output");
}

/* RFC 7748 6.1, through the names that wireguard.c and ml_noise.c call. */
static void test_x25519(void)
{
    u8 a[32], b[32], pa[32], pb[32], s1[32], s2[32];
    char got[65];
    unhex(a, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", 32);
    unhex(b, "5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", 32);
    CHECK(x25519_base(pa, a, 1) == 0 && x25519_base(pb, b, 1) == 0, "x25519_base");
    tohex(pa, 32, got);
    CHECK(strcmp(got, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a") == 0, "x25519 public %s", got);
    CHECK(x25519(s1, a, pb, 1) == 0 && x25519(s2, b, pa, 1) == 0 && !memcmp(s1, s2, 32), "x25519 both sides agree");
    tohex(s1, 32, got);
    CHECK(strcmp(got, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742") == 0, "x25519 shared %s", got);

    /* The top bit of a public key is ignored (wireguard-lwip's own code took it for a digit). */
    pb[31] |= 0x80;
    CHECK(x25519(s2, a, pb, 1) == 0 && !memcmp(s1, s2, 32), "x25519 ignores the top bit");
    /* A low-order point: an error and an all-zero secret, which wireguard.c looks for. */
    static const u8 zero[32];
    memset(s1, 1, 32);
    CHECK(x25519(s1, a, zero, 1) != 0 && !memcmp(s1, zero, 32), "x25519 low-order point");
}

/* What wireguard-lwip's and MicroLink's own ChaCha20-Poly1305, XChaCha20-Poly1305
 * and crypto_box returned for these inputs before lib/crypto took their place:
 * the order of the arguments, the nonce's form and the layout must stay. */
static void test_aead(void)
{
    uint8_t key[32], ad[32], n[24], pt[100], out[128], back[100];
    char got[257];
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)i;
        ad[i] = (uint8_t)(0xc0 + i);
    }
    for (int i = 0; i < 24; i++)
        n[i] = (uint8_t)(0x10 + i);
    for (int i = 0; i < 100; i++)
        pt[i] = (uint8_t)(i + 1);

    const u64 ctr = 0x0123456789abcdefULL;
    chacha20poly1305_encrypt(out, pt, 100, ad, 32, ctr, key);
    tohex(out, 116, got);
    CHECK(strcmp(got, "6ba36003ec18669e16474d6ef85df8b4267fdeec7f22d737824ac2efe8c0344163d346fd86c96bc2"
                      "792677c55050537ad59b5221affe2e048a978d60b29c34852e7b0a7a35822d5c3731a0a0c6d1c79a"
                      "8f77f55b5d7cbe275b80e3121b3765ceea83cb3e7ea440c362e088a7f9f99c3c19b6304a") == 0,
          "transport packet %s", got);
    CHECK(chacha20poly1305_decrypt(back, out, 116, ad, 32, ctr, key) && !memcmp(back, pt, 100), "transport decrypt");
    CHECK(!chacha20poly1305_decrypt(back, out, 116, ad, 32, ctr + 1, key), "wrong counter refused");
    out[99] ^= 1;
    CHECK(!chacha20poly1305_decrypt(back, out, 116, ad, 32, ctr, key), "tampered packet refused");
    CHECK(!chacha20poly1305_decrypt(back, out, 15, ad, 32, ctr, key), "a packet shorter than its tag refused");

    /* The Noise channel: the same cipher with the counter in big endian. */
    chacha20poly1305_encrypt(out, pt, 20, ad, 8, 0x0700000000000000ULL, key);
    noise_aead_encrypt(key, 7, ad, 8, pt, 20, (uint8_t *)got);
    CHECK(!memcmp(out, got, 36), "Noise nonce is big endian");

    /* A keepalive: no data, no pointers. */
    chacha20poly1305_encrypt(out, NULL, 0, NULL, 0, 0, key);
    tohex(out, 16, got);
    CHECK(strcmp(got, "10324f800a160bd9a1794255be7ec29d") == 0, "empty packet %s", got);
    CHECK(chacha20poly1305_decrypt(NULL, out, 16, NULL, 0, 0, key), "empty packet accepted");

    /* The cookie reply. */
    xchacha20poly1305_encrypt(out, pt, 16, ad, 16, n, key);
    tohex(out, 32, got);
    CHECK(strcmp(got, "25fe00f2518e26db9f8829c1f09e2c1c096e968e1a7882303eb53b238dfb0a62") == 0, "cookie %s", got);
    CHECK(xchacha20poly1305_decrypt(back, out, 32, ad, 16, n, key) && !memcmp(back, pt, 16), "cookie decrypt");
    out[31] ^= 0x80;
    CHECK(!xchacha20poly1305_decrypt(back, out, 32, ad, 16, n, key), "tampered cookie refused");
    CHECK(!xchacha20poly1305_decrypt(back, out, 15, ad, 16, n, key), "short cookie refused");

    /* DISCO's crypto_box. */
    uint8_t sk2[32], pk[32], pk2[32];
    for (int i = 0; i < 32; i++)
        sk2[i] = (uint8_t)(0x40 + i);
    x25519_base(pk, key, 1);
    x25519_base(pk2, sk2, 1);
    nacl_box(out, pt, 60, n, pk2, key);
    tohex(out, 76, got);
    CHECK(strcmp(got, "2381996232ea405671961550b7ada04fea747baa7f182f5ea1348c670ce17e7c2246b5b76e8050e0"
                      "26973de9e731f21107ccf513a4979f5f0b60169e31fc8949fd0d1a40cf331be3c1efff94") == 0, "crypto_box %s", got);
    CHECK(nacl_box_open(back, out, 76, n, pk, sk2) == 0 && !memcmp(back, pt, 60), "crypto_box opens");
    out[5] ^= 1;
    CHECK(nacl_box_open(back, out, 76, n, pk, sk2) != 0, "tampered crypto_box refused");
}

/* ------------------------------------------------------------- 2. Noise */

/* HMAC-BLAKE2s per RFC 2104 with BLAKE2s as the hash (block size 64). */
static void hmac_b2(uint8_t out[32], const uint8_t *key, size_t klen,
                    const uint8_t *data, size_t dlen)
{
    uint8_t kb[64], ip[64], op[64], inner[32];
    memset(kb, 0, sizeof(kb));
    if (klen > 64) {
        blake2s(kb, 32, NULL, 0, key, klen);
        klen = 32;
    }
    memcpy(kb, key, klen);
    for (int i = 0; i < 64; i++) {
        ip[i] = kb[i] ^ 0x36;
        op[i] = kb[i] ^ 0x5c;
    }
    blake2s(inner, 32, NULL, 0, ip, 64);          /* inner must include data */
    {
        blake2s_ctx c;
        blake2s_init(&c, 32, NULL, 0);
        blake2s_update(&c, ip, 64);
        blake2s_update(&c, data, dlen);
        blake2s_final(&c, inner);
    }
    uint8_t both[64 + 32];
    memcpy(both, op, 64);
    memcpy(both + 64, inner, 32);
    blake2s(out, 32, NULL, 0, both, sizeof(both));
}

static void mix_hash(uint8_t h[32], const uint8_t *data, size_t n)
{
    uint8_t both[64];
    memcpy(both, h, 32);
    memcpy(both + 32, data, n <= 32 ? n : 32);
    if (n > 32) {
        blake2s_ctx c;
        blake2s_init(&c, 32, NULL, 0);
        blake2s_update(&c, h, 32);
        blake2s_update(&c, data, n);
        blake2s_final(&c, h);
    } else {
        blake2s(h, 32, NULL, 0, both, 32 + n);
    }
}

/* HKDF-BLAKE2s extract+expand, exactly the shape Noise's Split uses. */
static void hkdf_b2(const uint8_t ck[32], const uint8_t input[32],
                    uint8_t out1[32], uint8_t out2[32])
{
    uint8_t temp[32];
    hmac_b2(temp, ck, 32, input, 32);
    uint8_t one = 1;
    hmac_b2(out1, temp, 32, &one, 1);
    if (out2) {
        uint8_t buf[33];
        memcpy(buf, out1, 32);
        buf[32] = 2;
        hmac_b2(out2, temp, 32, buf, 33);
    }
    memset(temp, 0, sizeof(temp));
}

static void test_noise_handshake(void)
{
    ml_noise_state_t c;
    uint8_t s_priv[32], s_pub[32];
    host_random_reseed(0xC0FFEE0000000001ULL);
    cz_random_bytes(s_priv, 32);
    s_priv[0] &= 248; s_priv[31] &= 127; s_priv[31] |= 64;
    cz_x25519_public(s_pub, s_priv);

    /* A fake responder static key (the real Tailscale one is public anyway,
     * but a fixture must not depend on infrastructure). */
    uint8_t r_priv[32], r_pub[32];
    host_random_reseed(0xBADCAFE000000002ULL);
    cz_random_bytes(r_priv, 32);
    r_priv[0] &= 248; r_priv[31] &= 127; r_priv[31] |= 64;
    cz_x25519_public(r_pub, r_priv);

    ml_noise_init(&c, s_priv, s_pub, r_pub);

    uint8_t msg1[101];
    size_t l1 = 0;
    CHECK(ml_noise_write_msg1(&c, msg1, &l1) == ESP_OK && l1 == 101,
          "msg1 is 101 bytes (got %u)", (unsigned)l1);
    /* ml_noise.c writes (VER>>8) then (VER&0xFF): high byte 0, low byte 131. */
    CHECK(msg1[0] == 0x00 && msg1[1] == 0x83, "msg1 header carries protocol v131 (got %u %u)",
          msg1[0], msg1[1]);
    CHECK(msg1[2] == 0x01, "msg1 type is initiator");
    CHECK(msg1[3] == 0x00 && msg1[4] == 0x60, "msg1 payload length 96");

    char hx_client_h[65], hx_client_ck[65];
    tohex(c.h,32,hx_client_h); tohex(c.ck,32,hx_client_ck);
    /* Dump both transcripts at the same point so a divergence names a step. */
    {
        char hcx[65], ccx[65];
        tohex(c.h, 32, hcx); tohex(c.ck, 32, ccx);
        printf("[noise-client] after msg1 h=%.16s ck=%.16s\n", hcx, ccx);
    }
    /* The responder decrypts `s` and recovers the initiator's static key. */
    uint8_t e_i[32];
    memcpy(e_i, msg1 + 5, 32);

    /* Spec order on the responder: H(proto||prologue||remote_static) then
     * mix e_i, then DH(e_resp_priv, ... ) etc. Reconstruct with our own
     * primitives to prove framing (not just self-consistency). */
    uint8_t h[32], ck[32];
    blake2s(h, 32, NULL, 0, (const uint8_t *)"Noise_IK_25519_ChaChaPoly_BLAKE2s", 33);
    char prol[64];
    int pn = snprintf(prol, sizeof(prol), "Tailscale Control Protocol v%d", ML_CTRL_PROTOCOL_VER);
    mix_hash(h, (const uint8_t *)prol, (size_t)pn);
    mix_hash(h, r_pub, 32);                 /* IK mixes responder static */
    /* Noise IK: ck is H(protocol_name) taken BEFORE the prologue/static mixes
     * (measured against the vendored ml_noise_init, probe in build/ts-patch). */
    {
        uint8_t h0[32];
        blake2s(h0, 32, NULL, 0, (const uint8_t *)"Noise_IK_25519_ChaChaPoly_BLAKE2s", 33);
        memcpy(ck, h0, 32);
    }
    mix_hash(h, e_i, 32);                    /* e */

    { char hh[65], cc2[65]; tohex(h,32,hh); tohex(ck,32,cc2); printf("[resp] h=%.16s ck=%.16s (client h=%.16s ck=%.16s)\n", hh, cc2, hx_client_h, hx_client_ck); }
    uint8_t dh[32];
    x25519(dh, r_priv, e_i, 1);              /* es: responder static x init eph */
    uint8_t k_es[32];
    hkdf_b2(ck, dh, ck, k_es);

    uint8_t plain_static[32];
    {
        char hr[65], ckr[65], ker[65];
        tohex(h, 32, hr); tohex(ck, 32, ckr); tohex(k_es, 32, ker);
        printf("[noise-responder] before-s h=%.16s ck=%.16s k_es=%.16s\n", hr, ckr, ker);
    }
    if (noise_aead_decrypt(k_es, 0, h, 32, msg1 + 37, 48, plain_static) == 0) {
        CHECK(memcmp(plain_static, s_pub, 32) == 0, "responder recovers initiator static key");
    } else {
        CHECK(false, "responder cannot open msg1 `s` (vendored AEAD convention?)");
    }
    mix_hash(h, msg1 + 37, 48);

    /* ss: initiator static x responder static */
    uint8_t ss_dh_client[32], ss_dh_resp[32];
    x25519(ss_dh_client, s_priv, r_pub, 1);
    x25519(ss_dh_resp, r_priv, s_pub, 1);
    CHECK(memcmp(ss_dh_client, ss_dh_resp, 32) == 0, "ss DH is symmetric");

    uint8_t k_ss[32];
    hkdf_b2(ck, ss_dh_resp, ck, k_ss);

    /* Empty payload tag under k_ss (the AEAD takes the key first, output last),
     * then mix it into the transcript hash. */
    uint8_t tag16[16];
    noise_aead_encrypt(k_ss, 0, h, 32, NULL, 0, tag16);
    mix_hash(h, tag16, 16);

    /* msg2: responder ephemeral + ee + se keys, empty payload tag. */
    uint8_t re_priv[32], re_pub[32];
    host_random_reseed(0xE7E7E7E7E7E7E7E3ULL);
    cz_random_bytes(re_priv, 32);
    re_priv[0] &= 248; re_priv[31] &= 127; re_priv[31] |= 64;
    x25519_base(re_pub, re_priv, 1);

    uint8_t msg2[48];
    memcpy(msg2, re_pub, 32);
    mix_hash(h, re_pub, 32);                 /* responder's h after e */
    {
        uint8_t ee[32];
        x25519(ee, re_priv, e_i, 1);          /* ee (shared with initiator) */
        uint8_t k_ee[32];
        hkdf_b2(ck, ee, ck, k_ee);
        uint8_t se[32];
        x25519(se, re_priv, s_pub, 1);        /* se = responder eph x init static (Noise IK spec) */
        uint8_t k_se[32];
        hkdf_b2(ck, se, ck, k_se);
        noise_aead_encrypt(k_se, 0, h, 32, NULL, 0, msg2 + 32);
        mix_hash(h, msg2 + 32, 16);
    }

    esp_err_t r = ml_noise_read_msg2(&c, msg2, sizeof(msg2));
    CHECK(r == ESP_OK, "client accepts spec-built msg2 (err=%d)", (int)r);

            /* Compare derived transport keys against the responder's own Split. */
    uint8_t resp_tx[32], resp_rx[32];
    hkdf_b2(ck, NULL, resp_tx, resp_rx);
    {
        char hx4[65], hr4[65], hx5[65], hr5[65];
        tohex(c.tx_key, 32, hx4); tohex(c.rx_key, 32, hx5);
        tohex(resp_tx, 32, hr4); tohex(resp_rx, 32, hr5);
        printf("[keys] client tx=%.16s rx=%.16s | responder out1=%.16s out2=%.16s\n",
               hx4, hx5, hr4, hr5);
    }
    /* Noise Split gives the initiator out1 as its write key and out2 as its
     * read key; the responder uses them the other way round. Measured above. */
    CHECK(memcmp(resp_tx, c.tx_key, 32) == 0 && memcmp(resp_rx, c.rx_key, 32) == 0,
          "vendored Noise keys now agree with a spec-order responder");
    /* Self-consistency of the transport channel still has to hold regardless:
     * encrypt then decrypt with the same key/nonce must round-trip, and a
     * tampered byte must be refused. */
    uint8_t sec[32];
    memset(sec, 'm', sizeof(sec));
    /* Noise AEAD output is exactly plaintext_len + 16 tag bytes. */
    uint8_t boxbuf[32 + 16];
    const size_t boxed = sizeof(boxbuf);
    CHECK(ml_noise_encrypt(c.tx_key, 0, NULL, 0, sec, sizeof(sec), boxbuf) == ESP_OK,
          "transport encrypt works");
    uint8_t outsec[32];
    CHECK(ml_noise_decrypt(c.tx_key, 0, NULL, 0, boxbuf, boxed, outsec) == ESP_OK &&
          memcmp(outsec, sec, sizeof(sec)) == 0, "transport round-trip with tx_key");
    boxbuf[10] ^= 0x80;
    CHECK(ml_noise_decrypt(c.tx_key, 0, NULL, 0, boxbuf, boxed, outsec) != ESP_OK,
          "transport rejects a tampered ciphertext");
}

/* ------------------------------------------------------------ 3. STUN */

static void test_stun(void)
{
    uint8_t req[64], txid[12];
    size_t n = ts_stun_build_request(req, sizeof(req), txid);
    CHECK(n == 40, "STUN request is 40 bytes (got %u)", (unsigned)n);
    CHECK(req[0] == 0x00 && req[1] == 0x01, "STUN type is Binding Request");
    CHECK((req[2] << 8 | req[3]) == 20, "STUN length 20");
    CHECK(((uint32_t)req[4] << 24 | req[5] << 16 | req[6] << 8 | req[7]) == 0x2112A442u,
          "magic cookie");
    CHECK(memcmp(req + 8, txid, 12) == 0, "transaction id stored in the request");
    CHECK(memcmp(req + 24, "tailnode", 8) == 0, "SOFTWARE attribute says tailnode");

    /* FINGERPRINT independently recomputed: CRC32-IEEE of bytes 0..31 ^ "STUN". */
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < 32; i++) {
        crc ^= req[i];
        for (int b = 0; b < 8; b++)
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    crc ^= 0xFFFFFFFFu;
    crc ^= 0x5354554eu;
    CHECK(((uint32_t)req[36] << 24 | req[37] << 16 | req[38] << 8 | req[39]) == crc,
          "FINGERPRINT matches an independent CRC32-IEEE^STUN");

    /* A Binding Response carrying XOR-MAPPED-ADDRESS must decode to the plain
     * address and port. 203.0.113.45:3478 is a TEST-NET-3 example address. */
    uint8_t resp[40];
    resp[0] = 0x01; resp[1] = 0x01;              /* Binding Success Response */
    resp[2] = 0x00; resp[3] = 20;               /* attribute length */
    for (int i = 0; i < 4; i++)
        resp[4 + i] = req[4 + i];
    memcpy(resp + 8, txid, 12);
    resp[20] = 0x00; resp[21] = 0x20;           /* XOR-MAPPED-ADDRESS */
    resp[22] = 0x00; resp[23] = 0x08;
    resp[24] = 0x00; resp[25] = 0x01;           /* reserved, family IPv4 */
    uint32_t xport = 3478u ^ (0x2112A442u >> 16);
    resp[26] = (uint8_t)(xport >> 8); resp[27] = (uint8_t)xport;
    uint32_t xaddr = ((203u << 24) | (113u << 16) | (45u << 0)) ^ 0x2112A442u;
    for (int i = 0; i < 4; i++)
        resp[28 + i] = (uint8_t)(xaddr >> (24 - 8 * i));

    uint32_t ip = 0; uint16_t port = 0;
    CHECK(ts_stun_parse_response(resp, sizeof(resp), txid, &ip, &port) == 0,
          "STUN response parsed");
    CHECK(ip == ((203u << 24) | (113u << 16) | (45u)), "decoded 203.0.113.45 got 0x%08x", ip);
    CHECK(port == 3478, "decoded port 3478 got %u", port);

    /* Anti-spoofing: another transaction id must be refused. */
    uint8_t other[12];
    memset(other, 9, 12);
    CHECK(ts_stun_parse_response(resp, sizeof(resp), other, &ip, &port) == -CZ_EPERM,
          "foreign transaction id rejected");

    /* Truncated and length-liar packets. */
    CHECK(ts_stun_parse_response(resp, 19, txid, &ip, &port) != 0, "short packet refused");
    resp[3] = 40;
    CHECK(ts_stun_parse_response(resp, sizeof(resp), txid, &ip, &port) != 0,
          "length beyond packet refused");
}

/* ------------------------------------------------------------ 4. DISCO */

static void make_key(u64 seed, u8 priv[32], u8 pub[32])
{
    host_random_reseed(seed);
    cz_random_bytes(priv, 32);
    priv[0] &= 248; priv[31] &= 127; priv[31] |= 64;
    x25519_base(pub, priv, 1);
}

static void test_disco(void)
{
    u8 a_priv[32], a_pub[32], b_priv[32], b_pub[32];
    make_key(0x1111111111111111ULL, a_priv, a_pub);
    make_key(0x2222222222222222ULL, b_priv, b_pub);
    u8 node_pub[32];
    make_key(0x3333333333333333ULL, node_pub + 0, node_pub);   /* separate keypair */

    u8 txid[12], nonce[24];
    host_random_reseed(0x4444444444444444ULL);
    cz_random_bytes(txid, 12);
    cz_random_bytes(nonce, 24);

    u8 pkt[160];
    size_t len = ts_disco_build_ping(pkt, sizeof(pkt), a_pub, b_pub, a_priv,
                                     node_pub, txid, nonce);
    CHECK(len == 6 + 32 + 24 + 46 + 16, "DISCO ping is 124 bytes (got %u)", (unsigned)len);

    /* The peer decrypts and classifies it. */
    u8 plain[64]; size_t plen = 0; const u8 *sender = NULL;
    ts_disco_type_t ty = ts_disco_parse(pkt, len, a_pub, b_priv, NULL, &sender,
                                        plain, sizeof(plain), &plen);
    CHECK(ty == TS_DISCO_PING, "ping classified (got %d)", (int)ty);
    CHECK(plen == 46, "ping plaintext 46 bytes (got %u)", (unsigned)plen);
    CHECK(sender && memcmp(sender, a_pub, 32) == 0, "sender disco key reported");
    CHECK(memcmp(plain + 2, txid, 12) == 0, "txid recovered from inside the ciphertext");
    CHECK(memcmp(plain + 14, node_pub, 32) == 0, "ping carries the WG node key");

    /* Pong round-trip: responder echoes txid and reports the observed source. */
    u8 pong_nonce[24];
    host_random_reseed(0x5555555555555555ULL);
    cz_random_bytes(pong_nonce, 24);
    u32 seen_ip_be = (198u << 24) | (51u << 16) | (100u << 8) | 7u;   /* TEST-NET-2 */
    u8 pong[160];
    len = ts_disco_build_pong(pong, sizeof(pong), b_pub, a_pub, b_priv,
                              pong_nonce, txid, seen_ip_be, 51820);
    CHECK(len == 6 + 32 + 24 + 32 + 16, "pong is 110 bytes (got %u)", (unsigned)len);

    plen = 0; sender = NULL;
    ty = ts_disco_parse(pong, len, b_pub, a_priv, txid, &sender, plain, sizeof(plain), &plen);
    CHECK(ty == TS_DISCO_PONG, "pong classified (got %d)", (int)ty);
    u32 got_ip = 0; u16 got_port = 0;
    CHECK(ts_disco_pong_source(plain, plen, &got_ip, &got_port), "pong source readable");
    char dip[32];
    sprintf(dip, "%u.%u.%u.%u:%u", (got_ip >> 24) & 255, (got_ip >> 16) & 255,
            (got_ip >> 8) & 255, got_ip & 255, got_port);
    CHECK(got_ip == seen_ip_be && got_port == 51820, "pong source %s (want 198.51.100.7:51820)", dip);

    /* Unknown sender key must be refused before any crypto result is used. */
    u8 c_priv[32], c_pub[32];
    make_key(0x6666666666666666ULL, c_priv, c_pub);
    ty = ts_disco_parse(pong, len, c_pub, a_priv, txid, &sender, plain, sizeof(plain), &plen);
    CHECK(ty == TS_DISCO_NONE, "packet from an unknown disco key refused");

    /* Tampered ciphertext must not classify either. */
    pong[70] ^= 0x01;
    ty = ts_disco_parse(pong, len, b_pub, a_priv, txid, &sender, plain, sizeof(plain), &plen);
    CHECK(ty == TS_DISCO_NONE, "tampered DISCO MAC refused");

    /* Wrong expected txid is refused (a reply to a request we never sent). */
    pong[70] ^= 0x01;   /* restore */
    u8 bad_txid[12]; memset(bad_txid, 3, 12);
    ty = ts_disco_parse(pong, len, b_pub, a_priv, bad_txid, &sender, plain, sizeof(plain), &plen);
    CHECK(ty == TS_DISCO_NONE, "mismatched transaction id refused");

    /* CALL ME MAYBE: endpoints travel inside the encrypted part. */
    ts_endpoint_t eps[2];
    memset(eps, 0, sizeof(eps));
    eps[0].ip = (192u << 24) | (0u << 16) | (2u << 8) | 10;   /* TEST-NET-1 */
    eps[0].port = 45678; eps[0].valid = true;
    eps[1].ip = (198u << 24) | (51u << 16) | (100u << 8) | 9;
    eps[1].port = 51820; eps[1].valid = true;
    len = ts_disco_build_call_me_maybe(pkt, sizeof(pkt), a_pub, b_pub, a_priv,
                                       nonce, txid, eps, 2);
    CHECK(len == 6 + 32 + 24 + (2 + 12 + 36) + 16, "call-me-maybe length %u", (unsigned)len);
    ty = ts_disco_parse(pkt, len, a_pub, b_priv, NULL, &sender, plain, sizeof(plain), &plen);
    CHECK(ty == TS_DISCO_CALL_ME_MAYBE, "call-me-maybe classified");

    /* Short packet, and one whose magic is wrong, never get decrypted. */
    ty = ts_disco_parse(pkt, 40, a_pub, b_priv, NULL, &sender, plain, sizeof(plain), &plen);
    CHECK(ty == TS_DISCO_NONE, "short DISCO refused");
    pkt[3] = 'X';
    ty = ts_disco_parse(pkt, len, a_pub, b_priv, NULL, &sender, plain, sizeof(plain), &plen);
    CHECK(ty == TS_DISCO_NONE, "wrong magic refused");
}

/* ----------------------------------------------------- 5. map + resolve */

static const char *MAP_JSON = "{"
  "\"Node\": {\"Addresses\": [\"100.64.9.9/32\"], \"HomeDERP\": 20,"
  "            \"Key\": \"nodekey:1111111111111111111111111111111111111111111111111111111111111111\","
  "            \"Expired\": false},"
  "\"Peers\": ["
  "  {\"ID\": 7, \"Name\": \"npc-one.example.ts.net.\","
  "   \"Key\": \"nodekey:2222222222222222222222222222222222222222222222222222222222222222\","
  "   \"DiscoKey\": \"discokey:3333333333333333333333333333333333333333333333333333333333333333\","
  "   \"Addresses\": [\"fd00::1\", \"100.101.2.3/32\"], \"Online\": true, \"HomeDERP\": 20,"
  "   \"DERP\": \"127.3.3.40:20\","
  "   \"Endpoints\": [\"192.0.2.7:45678\", \"198.51.100.8:51820\"]},"
  "  {\"ID\": 8, \"Name\": \"printer.example.ts.net.\","
  "   \"Key\": \"nodekey:4444444444444444444444444444444444444444444444444444444444444444\","
  "   \"Addresses\": [\"100.101.9.4\"], \"Online\": false}"
  "]}";

static void test_map_and_resolve(void)
{
    ts_ctx_t t;
    memset(&t, 0, sizeof(t));
    ts_peer_table_clear(&t);

    int applied = ts_map_apply_json(&t, MAP_JSON, strlen(MAP_JSON));
    CHECK(applied == 2, "two peer records applied (got %d)", applied);
    CHECK(t.vpn_ip == (100u | (64u << 8) | (9u << 16) | (9u << 24)), "own node address stored");
    CHECK(ts_peer_count_online(&t) == 1, "one online peer");

    CHECK(ts_peer_resolve(&t, "npc-one.example.ts.net") ==
          (100u | (101u << 8) | (2u << 16) | (3u << 24)), "full hostname resolves (dot stripped)");
    CHECK(ts_peer_resolve(&t, "NPC-ONE.EXAMPLE.TS.NET") ==
          (100u | (101u << 8) | (2u << 16) | (3u << 24)), "full match is case-insensitive");
    CHECK(ts_peer_resolve(&t, "npc-one") ==
          (100u | (101u << 8) | (2u << 16) | (3u << 24)), "short name resolves by prefix rule");
    CHECK(ts_peer_resolve(&t, "npc-onex") == 0, "longer prefix must not resolve");
    CHECK(ts_peer_resolve(&t, "example.ts.net") == 0, "domain suffix alone must not resolve");
    CHECK(ts_peer_resolve(&t, "printer") != 0, "offline peer still resolvable by name");

    /* The first address wins; IPv6-only entries do not fabricate an IPv4. */
    ts_ctx_t v6only;
    memset(&v6only, 0, sizeof(v6only));
    ts_peer_table_clear(&v6only);
    const char *only6 = "{\"Peers\":[{\"Name\":\"six.example.ts.net\","
                        "\"Key\":\"nodekey:5555555555555555555555555555555555555555555555555555555555555555\","
                        "\"Addresses\":[\"fd00::12\"],\"Online\":true}]}";
    CHECK(ts_map_apply_json(&v6only, only6, strlen(only6)) == 1, "v6-only record applied");
    CHECK(v6only.peers[0].vpn_ip == 0 && v6only.peers[0].has_v6,
          "v6-only peer has no fake IPv4 (ip=0x%08x has_v6=%d)", v6only.peers[0].vpn_ip,
          v6only.peers[0].has_v6);

    /* Expired key => -CZ_EAUTH. */
    ts_ctx_t e;
    memset(&e, 0, sizeof(e));
    ts_peer_table_clear(&e);
    const char *expired = "{\"Node\":{\"Addresses\":[\"100.64.1.1\"],\"Expired\":true}}";
    CHECK(ts_map_apply_json(&e, expired, strlen(expired)) == -CZ_EAUTH, "expired key reported");

    /* Malformed JSON must fail cleanly, not crash. */
    ts_ctx_t m;
    memset(&m, 0, sizeof(m));
    ts_peer_table_clear(&m);
    CHECK(ts_map_apply_json(&m, "{not json", 8) == -CZ_EINVAL, "malformed JSON refused");

    /* PeersRemoved by hostname. */
    const char *gone = "{\"PeersRemoved\":[\"printer.example.ts.net\"]}";
    CHECK(ts_map_apply_json(&e, gone, strlen(gone)) >= 0, "removal map parsed");
}

static void test_derp_map(void)
{
    static const char *json = "{\"Node\":{\"Addresses\":[\"100.64.9.9/32\"]},\"DERPMap\":{\"Regions\":{"
        "\"1\":{\"RegionID\":1,\"RegionCode\":\"nyc\",\"Nodes\":[{\"HostName\":\"derp1f.example.com\",\"IPv4\":\"192.0.2.1\"}]},"
        "\"7\":{\"RegionID\":7,\"RegionCode\":\"tok\",\"Nodes\":["
        "{\"HostName\":\"stun.example.com\",\"STUNOnly\":true},"
        "{\"HostName\":\"derp7e.example.com\",\"IPv4\":\"192.0.2.7\",\"DERPPort\":8443,\"STUNPort\":-1},"
        "{\"HostName\":\"derp7f.example.com\",\"STUNPort\":3479},{\"HostName\":\"c.example.com\"},{\"HostName\":\"d.example.com\"}]},"
        "\"8\":{\"RegionID\":8,\"Nodes\":[]},"
        "\"9\":{\"RegionID\":9,\"RegionCode\":\"toolongname\",\"Avoid\":true,\"Nodes\":[{\"HostName\":\"derp9.example.com\"}]}}},"
        "\"Peers\":[{\"Name\":\"a.example.ts.net\",\"Key\":\"nodekey:6666666666666666666666666666666666666666666666666666666666666666\","
        "\"DERP\":\"127.3.3.40:7\"},{\"Name\":\"b.example.ts.net\",\"HomeDERP\":9,"
        "\"Key\":\"nodekey:7777777777777777777777777777777777777777777777777777777777777777\"}]}";
    static ts_ctx_t t;
    memset(&t, 0, sizeof(t));
    u32 us[TS_MAX_REGIONS] = { 0 };
    CHECK(ts_derp_nearest(&t, us) == 0, "no list, no region");
    CHECK(ts_map_apply_json(&t, json, strlen(json)) == 2, "map with relays applied");
    CHECK(t.n_regions == 3, "a region without a server is left out (%d)", t.n_regions);
    const ts_derp_region_t *r = ts_derp_find(&t, 7);
    CHECK(r && !strcmp(r->code, "tok") && r->n_nodes == TS_MAX_NODES, "Tokyo is 7");
    CHECK(r && !strcmp(r->node[0].host, "derp7e.example.com") && r->node[0].port == 8443 && !r->node[0].stun_port &&
          r->node[0].ip == (192u | 0u << 8 | 2u << 16 | 7u << 24), "server names come from the list, STUN-only ones are skipped");
    CHECK(r && r->node[1].port == 443 && r->node[1].stun_port == 3479 && !r->node[1].ip, "ports by default");
    CHECK(!ts_derp_find(&t, 20) && !ts_derp_find(&t, 8), "unknown regions");
    CHECK(t.peers[0].home_derp == 7 && t.peers[1].home_derp == 9, "the peers' homes, old and new form");
    CHECK(ts_derp_nearest(&t, us) == 1, "nobody answers: the first");
    us[0] = 150000; us[1] = 5000; us[2] = 1000;
    CHECK(ts_derp_nearest(&t, us) == 7, "the nearest that may be a home");
    us[1] = 0;
    CHECK(ts_derp_nearest(&t, us) == 1, "no answer is not near");
    CHECK(ts_map_apply_json(&t, "{\"Peers\":[]}", 12) == 0 && t.n_regions == 3, "a map without a list keeps it");
}

/* --------------------------------------------------- 6. state + redaction */

static void test_state(void)
{
    ts_ctx_t t;
    memset(&t, 0, sizeof(t));
    ts_peer_table_clear(&t);
    t.state = CZ_TS_DISABLED;

    CHECK(ts_transition_ok(CZ_TS_DISABLED, CZ_TS_DISCONNECTED), "disabled -> disconnected ok");
    CHECK(!ts_transition_ok(CZ_TS_DISABLED, CZ_TS_CONNECTED), "cannot skip connecting");
    CHECK(ts_apply_transition(&t, CZ_TS_CONNECTING, "x") == -CZ_EINVAL,
          "disabled cannot jump to connecting");
    CHECK(ts_apply_transition(&t, CZ_TS_DISCONNECTED, "") == 0, "disabled -> disconnected applied");
    CHECK(t.state == CZ_TS_DISCONNECTED, "state recorded");
    CHECK(ts_apply_transition(&t, CZ_TS_CONNECTING, "attempt") == 0, "connecting allowed");
    CHECK(ts_apply_transition(&t, CZ_TS_CONNECTED, "") == 0, "connected allowed after connecting");

    /* A connected client keeps its address until it stops. */
    t.vpn_ip = (100u << 24) | (1u << 16) | (2u << 8) | 3u;
    ts_apply_transition(&t, CZ_TS_DISCONNECTED, "peer lost");
    CHECK(t.vpn_ip == 0, "address cleared on disconnect");
    CHECK(strcmp(t.last_error, "peer lost") == 0, "reason kept for status");
    CHECK(strcmp(cz_ts_state_name(CZ_TS_DISABLED), "disabled") == 0 &&
          strcmp(cz_ts_state_name(CZ_TS_CONNECTED), "connected") == 0 &&
          strcmp(cz_ts_state_name(CZ_TS_CONNECTING), "connecting") == 0 &&
          strcmp(cz_ts_state_name(CZ_TS_DISCONNECTED), "disconnected") == 0,
          "state names are the documented strings");
}

static void test_stamp(void)
{
    const i64 now = 1798170572LL * 1000000;
    u64 last = 0;
    CHECK(ts_stamp_us(now, 5, &last) == (u64)now, "the wall clock");
    for (int i = 0; i < 1000; i++)              /* a burst at one moment */
        ts_stamp_us(now, 5, &last);
    CHECK(last == (u64)now + 1000, "a burst stays close to the clock");
    u64 rebooted = 0;
    CHECK(ts_stamp_us(now + 3000000, 1, &rebooted) > last, "3 s later, after a reboot, is newer");
    CHECK(ts_stamp_us(now - 5000000, 6, &last) == (u64)now + 1001, "the clock was set back: still newer");
    u64 none = 0;
    const u64 a = ts_stamp_us(0, 7, &none);
    CHECK(a > (u64)now && ts_stamp_us(1000000, 8, &none) == a + 1, "no valid clock");

    u8 x[12], y[12];
    static const u8 want[12] = { 0x40, 0, 0, 0, 0x6b, 0x2d, 0xe3, 0xd6, 0x00, 0x00, 0x03, 0xe8 };
    ts_stamp_bytes(1798169548000001ull, x);     /* 0x6b2de3cc + 10 s, 1000 ns */
    CHECK(memcmp(x, want, 12) == 0, "big endian, TAI64N label");
    bool rising = true;                         /* peers compare the bytes */
    for (u64 us = (u64)now; us < (u64)now + 1000000000u; us += 700001u, memcpy(x, y, 12)) {
        ts_stamp_bytes(us, y);
        rising = rising && memcmp(y, x, 12) > 0;
    }
    CHECK(rising, "later is greater for 1000 s");
}

static void test_redaction(void)
{
    char line[256];

    snprintf(line, sizeof(line), "{\"AuthKey\":\"hunter2-secret-value\",\"Version\":131}");
    int hits = cz_ts_redact(line, strlen(line));
    CHECK(hits >= 1, "JSON AuthKey masked (%d hits)", hits);
    CHECK(strstr(line, "hunter2") == NULL, "no auth value survives JSON: %s", line);
    CHECK(strstr(line, "\"AuthKey\"") != NULL, "the key name itself stays readable: %s", line);

    snprintf(line, sizeof(line), "tailscale up authkey=abcDEF456789xyz");
    hits = cz_ts_redact(line, strlen(line));
    CHECK(hits >= 1 && strstr(line, "abcDEF") == NULL, "console authkey= masked: %s", line);

    snprintf(line, sizeof(line), "--auth-key s3cr3t-tailnet-key --yes");
    hits = cz_ts_redact(line, strlen(line));
    CHECK(hits >= 1 && strstr(line, "s3cr3t") == NULL, "--auth-key value masked: %s", line);

    snprintf(line, sizeof(line), "tailscale.authkey=zzzTopSecret zzzTopSecret tail");
    cz_ts_redact(line, strlen(line));
    /* Every assignment on a line must be masked, not just the first one. */
    snprintf(line, sizeof(line), "authkey=AAAsecret1 other=keep authkey=BBBsecret2");
    int hits2 = cz_ts_redact(line, strlen(line));
    CHECK(hits2 >= 2 && strstr(line, "AAAsecret") == NULL && strstr(line, "BBBsecret") == NULL,
          "both assignments masked (%d hits): %s", hits2, line);
    CHECK(strstr(line, "keep") != NULL, "non-secret value untouched: %s", line);

    snprintf(line, sizeof(line), "hostname=cardputer-zero derp_region=20");
    hits = cz_ts_redact(line, strlen(line));
    CHECK(hits == 0 && strstr(line, "cardputer-zero") != NULL,
          "non-secret settings stay visible: %s", line);

    /* Public node keys are not secrets and must survive (status shows them). */
    snprintf(line, sizeof(line), "Key=nodekey:1234567890abcdef1234567890abcdef");
    cz_ts_redact(line, strlen(line));
    CHECK(strstr(line, "nodekey:") != NULL, "public node key stays: %s", line);

    /* "Private key" JSON form is masked. */
    snprintf(line, sizeof(line), "{\"Private key\":\"deadbeefdeadbeef\"}");
    cz_ts_redact(line, strlen(line));
    CHECK(strstr(line, "deadbeef") == NULL, "private key JSON masked: %s", line);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "-v") == 0)
            printf("(verbose logging off by default)\n");

    test_unhex_helper();
    test_blake2s();
    test_x25519();
    test_aead();
    test_noise_handshake();
    test_stun();
    test_disco();
    test_map_and_resolve();
    test_derp_map();
    test_state();
    test_stamp();
    test_redaction();

    printf("%s checks=%d fails=%d\n", fails ? "TAILSCALE_HOST_FAIL" : "TAILSCALE_HOST_OK",
           checks, fails);
    return fails ? 1 : 0;
}
