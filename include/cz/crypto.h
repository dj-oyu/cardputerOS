/* Cryptography (owner: lib/crypto). Portable C, no kernel dependencies except
 * cz_random_bytes(); every primitive is also compiled for the host test suite.
 * Algorithms required by SSH: curve25519-sha256 kex, ssh-ed25519 host keys,
 * chacha20-poly1305@openssh.com, (optional) aes128-ctr + hmac-sha2-256.    */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ---- hashes ------------------------------------------------------------- */
/* *_final() wipes the context. Contexts are plain values: copy one to fork a
 * running hash (e.g. SSH exchange hash prefixes, HMAC with a fixed key).  */
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } cz_sha256_ctx;
void cz_sha256_init(cz_sha256_ctx *c);
void cz_sha256_update(cz_sha256_ctx *c, const void *data, size_t len);
void cz_sha256_final(cz_sha256_ctx *c, uint8_t out[32]);
void cz_sha256(const void *data, size_t len, uint8_t out[32]);

typedef struct { uint64_t h[8]; uint64_t len_lo, len_hi; uint8_t buf[128]; size_t n; } cz_sha512_ctx;
void cz_sha512_init(cz_sha512_ctx *c);
void cz_sha512_update(cz_sha512_ctx *c, const void *data, size_t len);
void cz_sha512_final(cz_sha512_ctx *c, uint8_t out[64]);
void cz_sha512(const void *data, size_t len, uint8_t out[64]);

void cz_hmac_sha256(const void *key, size_t klen, const void *msg, size_t mlen, uint8_t out[32]);
typedef struct { cz_sha256_ctx inner, outer; } cz_hmac_sha256_ctx;
void cz_hmac_sha256_init(cz_hmac_sha256_ctx *c, const void *key, size_t klen);
void cz_hmac_sha256_update(cz_hmac_sha256_ctx *c, const void *data, size_t len);
void cz_hmac_sha256_final(cz_hmac_sha256_ctx *c, uint8_t out[32]);

/* ---- curve25519 / ed25519 ----------------------------------------------- */
void cz_x25519_public(uint8_t pub[32], const uint8_t priv[32]);
/* returns 0 on success, -1 if the shared secret is all-zero (reject) */
int  cz_x25519(uint8_t shared[32], const uint8_t priv[32], const uint8_t peer_pub[32]);

/* Ed25519 per RFC 8032 (SHA-512). secret = 32-byte seed.  sign re-derives
 * the public key from the seed (pub is not trusted: a mismatched pair would
 * leak the key). verify rejects non-canonical S. */
void cz_ed25519_public(uint8_t pub[32], const uint8_t seed[32]);
void cz_ed25519_sign(uint8_t sig[64], const uint8_t seed[32], const uint8_t pub[32],
                     const void *msg, size_t len);
int  cz_ed25519_verify(const uint8_t sig[64], const uint8_t pub[32], const void *msg, size_t len); /* 0 = valid */

/* ---- symmetric ---------------------------------------------------------- */
/* Original (DJB) ChaCha20: 64-bit nonce, 64-bit counter (as used by OpenSSH).
 * State words 12-13 = counter (little endian), 14-15 = nonce bytes.  in may be
 * NULL (out receives raw keystream); in == out is allowed. A trailing partial
 * block discards the rest of its keystream. */
void cz_chacha20_djb(uint8_t *out, const uint8_t *in, size_t len,
                     const uint8_t key[32], const uint8_t nonce[8], uint64_t counter);
void cz_poly1305(uint8_t tag[16], const void *msg, size_t len, const uint8_t key[32]);

/* chacha20-poly1305@openssh.com (OpenSSH PROTOCOL.chacha20poly1305).
 * key = the 64 bytes of SSH key material for this direction, in order:
 *   key[0..31]  = K_2 "main" key   (payload + Poly1305 key)
 *   key[32..63] = K_1 "header" key (4-byte packet length only)
 * nonce = seqnr as big-endian u64; length: K_1 counter 0; Poly1305 key =
 * K_2 keystream bytes 0..31 at counter 0; payload: K_2 from counter 1;
 * tag = Poly1305(encrypted length || encrypted payload).
 * All functions allow out == in.  len counts the 4 length bytes. */
typedef struct { uint8_t k_main[32], k_hdr[32]; } cz_chachapoly_ctx;
void cz_chachapoly_init(cz_chachapoly_ctx *c, const uint8_t key[64]);
/* Decrypt the 4-byte packet length (does not authenticate). */
void cz_chachapoly_get_length(const cz_chachapoly_ctx *c, uint32_t seqnr,
                              const uint8_t enc_len[4], uint32_t *plen);
/* Encrypt: in = 4-byte length || payload (len bytes total); out gets len + 16 tag. */
void cz_chachapoly_encrypt(const cz_chachapoly_ctx *c, uint32_t seqnr,
                           uint8_t *out, const uint8_t *in, size_t len);
/* Decrypt + verify; in has len + 16 bytes, out gets len bytes (decrypted
 * length || payload) only if the MAC is valid. Returns 0 ok, -1 bad MAC. */
int  cz_chachapoly_decrypt(const cz_chachapoly_ctx *c, uint32_t seqnr,
                           uint8_t *out, const uint8_t *in, size_t len);

/* AES (constant-time bitsliced). rk holds an opaque key schedule.
 * cz_aes_ctr: 128-bit big-endian counter, advanced by one per 16-byte block
 * (a trailing partial block consumes a whole counter value); in may be NULL
 * (raw keystream); in == out allowed.  Keep len a multiple of 16 when
 * splitting one stream across calls (SSH packets always are). */
typedef struct { uint32_t rk[60]; int rounds; } cz_aes_ctx;
void cz_aes_init(cz_aes_ctx *c, const uint8_t *key, size_t keylen);   /* 16/24/32 (else rounds=0) */
void cz_aes_encrypt_block(const cz_aes_ctx *c, const uint8_t in[16], uint8_t out[16]);
void cz_aes_ctr(const cz_aes_ctx *c, uint8_t ctr[16], uint8_t *out, const uint8_t *in, size_t len);

/* ---- misc ---------------------------------------------------------------- */
int  cz_ct_memeq(const void *a, const void *b, size_t n);   /* 1 equal, constant time */
void cz_secure_zero(void *p, size_t n);
/* CSPRNG: fast-key-erasure ChaCha20 DRBG seeded from the hardware RNG +
 * timing jitter; reseeds every 1 MiB / 60 s of use. Implemented by lib/crypto
 * on the target; host tests use /dev/urandom.  Never waits for entropy (a
 * reseed may yield for the hwrng FIFO, typically < 1 ms).  Use from thread
 * context; IRQ context works (state is IRQ-protected) but never reseeds. */
void cz_random_bytes(void *buf, size_t len);
uint32_t cz_random_u32(void);
/* Mix extra entropy (key/packet timings, RSSI noise, DT rng-seed, ...) into
 * the CSPRNG. Cheap; [IRQ-safe].  Folded into the key by the next
 * cz_random_*() call made >= 1 s after the previous reseed.            */
void cz_random_add_entropy(const void *buf, size_t len);
/* Base64 (for OpenSSH key files / authorized_keys), standard alphabet,
 * constant time.  encode writes a NUL-terminated string and returns its
 * length, or 0 if outlen < CZ_BASE64_ENCODED_LEN(len) + 1.  decode skips
 * whitespace (space, tab, CR, LF), stops at NUL, accepts missing padding,
 * returns the byte count or -1 (bad char / data after '=' / out too small). */
#define CZ_BASE64_ENCODED_LEN(n) (4 * (((size_t)(n) + 2) / 3))
#define CZ_BASE64_DECODED_MAX(n) (3 * (((size_t)(n) + 3) / 4))
size_t cz_base64_encode(char *out, size_t outlen, const void *in, size_t len);
int    cz_base64_decode(uint8_t *out, size_t outlen, const char *in, size_t len); /* bytes or -1 */

/* Known-answer self test of every primitive (~3.8M instructions, ~5-8 ms at 600 MHz).
 * Returns the number of failures (0 = ok); the first failing test's name is
 * copied to err (if non-NULL). Portable: also run by the host test suite.  */
int cz_crypto_selftest(char *err, size_t errlen);
