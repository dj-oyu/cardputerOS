/* chacha20-poly1305@openssh.com (OpenSSH PROTOCOL.chacha20poly1305,
 * cipher-chachapoly.c):
 *   - 64 bytes of key material: bytes 0..31 = K_2 (main), 32..63 = K_1 (header)
 *   - nonce = packet sequence number as a big-endian uint64
 *   - K_1, counter 0: encrypts the 4-byte packet length
 *   - K_2, counter 0: first 32 bytes of keystream = Poly1305 one-time key
 *   - K_2, counter 1: encrypts the payload (padding_length..padding)
 *   - tag = Poly1305(encrypted length || encrypted payload), appended    */
#include <cz/crypto.h>
#include "crypto_internal.h"

void cz_chachapoly_init(cz_chachapoly_ctx *c, const uint8_t key[64])
{
    memcpy(c->k_main, key, 32);
    memcpy(c->k_hdr, key + 32, 32);
}

static void seq_nonce(uint8_t nonce[8], uint32_t seqnr) { cz__st64be(nonce, (uint64_t)seqnr); }

void cz_chachapoly_get_length(const cz_chachapoly_ctx *c, uint32_t seqnr,
                              const uint8_t enc_len[4], uint32_t *plen)
{
    uint8_t nonce[8], buf[4];
    seq_nonce(nonce, seqnr);
    cz_chacha20_djb(buf, enc_len, 4, c->k_hdr, nonce, 0);
    *plen = cz__ld32be(buf);
}

static void poly_key(uint8_t pk[32], const cz_chachapoly_ctx *c, const uint8_t nonce[8])
{
    cz_chacha20_djb(pk, NULL, 32, c->k_main, nonce, 0);
}

void cz_chachapoly_encrypt(const cz_chachapoly_ctx *c, uint32_t seqnr,
                           uint8_t *out, const uint8_t *in, size_t len)
{
    uint8_t nonce[8], pk[32];
    size_t hl = len < 4 ? len : 4;
    seq_nonce(nonce, seqnr);
    poly_key(pk, c, nonce);
    cz_chacha20_djb(out, in, hl, c->k_hdr, nonce, 0);
    if (len > 4)
        cz_chacha20_djb(out + 4, in + 4, len - 4, c->k_main, nonce, 1);
    cz_poly1305(out + len, out, len, pk);
    cz_secure_zero(pk, sizeof(pk));
}

int cz_chachapoly_decrypt(const cz_chachapoly_ctx *c, uint32_t seqnr,
                          uint8_t *out, const uint8_t *in, size_t len)
{
    uint8_t nonce[8], pk[32], tag[16];
    size_t hl = len < 4 ? len : 4;
    seq_nonce(nonce, seqnr);
    poly_key(pk, c, nonce);
    cz_poly1305(tag, in, len, pk);
    cz_secure_zero(pk, sizeof(pk));
    if (!cz_ct_memeq(tag, in + len, 16))
        return -1;
    cz_chacha20_djb(out, in, hl, c->k_hdr, nonce, 0);
    if (len > 4)
        cz_chacha20_djb(out + 4, in + 4, len - 4, c->k_main, nonce, 1);
    return 0;
}
