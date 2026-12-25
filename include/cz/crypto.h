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

/* ChaCha20-Poly1305 of RFC 8439 (12-byte nonce) and XChaCha20-Poly1305 (24-byte
 * nonce).  encrypt: out gets len bytes and the 16-byte tag.  decrypt: in holds
 * len + 16 bytes, out gets len bytes, written only if the tag is right; returns
 * 0, or -1 for a wrong tag.  out == in is allowed; in, out and ad may be NULL
 * when there is nothing to read or write. */
void cz_chacha20poly1305_encrypt(uint8_t *out, const uint8_t *in, size_t len,
                                 const uint8_t *ad, size_t adlen,
                                 const uint8_t nonce[12], const uint8_t key[32]);
int  cz_chacha20poly1305_decrypt(uint8_t *out, const uint8_t *in, size_t len,
                                 const uint8_t *ad, size_t adlen,
                                 const uint8_t nonce[12], const uint8_t key[32]);
void cz_xchacha20poly1305_encrypt(uint8_t *out, const uint8_t *in, size_t len,
                                  const uint8_t *ad, size_t adlen,
                                  const uint8_t nonce[24], const uint8_t key[32]);
int  cz_xchacha20poly1305_decrypt(uint8_t *out, const uint8_t *in, size_t len,
                                  const uint8_t *ad, size_t adlen,
                                  const uint8_t nonce[24], const uint8_t key[32]);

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

/* ======================= more primitives (lib/crypto, via BearSSL) =========
 * For interoperability (TLS certificates, SSH keys, file formats).  The
 * implementations are BearSSL's constant-time ones (third_party/bearssl).
 * Contexts are opaque; their size is checked against BearSSL at build time. */

/* ---- SHA-1 (legacy: git, WebSocket, old signatures; not collision safe) ---- */
typedef struct { uint64_t opaque[14]; } cz_sha1_ctx;
void cz_sha1_init(cz_sha1_ctx *c);
void cz_sha1_update(cz_sha1_ctx *c, const void *data, size_t len);
void cz_sha1_final(cz_sha1_ctx *c, uint8_t out[20]);
void cz_sha1(const void *data, size_t len, uint8_t out[20]);
/* ---- SHA-384 ---- */
typedef struct { uint64_t opaque[27]; } cz_sha384_ctx;
void cz_sha384_init(cz_sha384_ctx *c);
void cz_sha384_update(cz_sha384_ctx *c, const void *data, size_t len);
void cz_sha384_final(cz_sha384_ctx *c, uint8_t out[48]);
void cz_sha384(const void *data, size_t len, uint8_t out[48]);

/* ---- AES: decryption, CBC, GCM ---------------------------------------------
 * The key schedule is cz_aes_init's (one cz_aes_ctx for both directions).
 * CBC: len must be a multiple of 16; iv is updated (chaining across calls);
 * in == out allowed.  GCM (NIST SP 800-38D): one call per message, 16-byte
 * tag; decrypt returns 0 or -CZ_EAUTH (data is then garbage, do not use).  */
void cz_aes_decrypt_block(const cz_aes_ctx *c, const uint8_t in[16], uint8_t out[16]);
void cz_aes_cbc_encrypt(const cz_aes_ctx *c, uint8_t iv[16], uint8_t *out, const uint8_t *in, size_t len);
void cz_aes_cbc_decrypt(const cz_aes_ctx *c, uint8_t iv[16], uint8_t *out, const uint8_t *in, size_t len);
int  cz_aes_gcm_encrypt(const uint8_t *key, size_t keylen, const uint8_t *iv, size_t ivlen,
                        const void *aad, size_t aadlen, uint8_t *data, size_t len, uint8_t tag[16]);
int  cz_aes_gcm_decrypt(const uint8_t *key, size_t keylen, const uint8_t *iv, size_t ivlen,
                        const void *aad, size_t aadlen, uint8_t *data, size_t len, const uint8_t tag[16]);

/* Hash identifiers for signatures. */
enum { CZ_HASH_SHA1 = 2, CZ_HASH_SHA256 = 4, CZ_HASH_SHA384 = 5, CZ_HASH_SHA512 = 6 };
size_t cz_hash_len(int hash);                     /* 20 / 32 / 48 / 64, 0 if unknown */

/* ---- RSA (512..4096 bits) ---------------------------------------------------
 * Big-endian unsigned integers, no ASN.1 (decode keys with the caller's
 * parser, e.g. SSH's mpints with leading zeros stripped or not).  The
 * private key is in CRT form (p, q, dp, dq, iq), as PKCS#1 stores it.
 * Signatures and ciphertexts are exactly (bits+7)/8 bytes.                 */
typedef struct {
    const uint8_t *n; size_t nlen;
    const uint8_t *e; size_t elen;
} cz_rsa_pub_t;
typedef struct {
    uint32_t bits;
    const uint8_t *p;  size_t plen;
    const uint8_t *q;  size_t qlen;
    const uint8_t *dp; size_t dplen;
    const uint8_t *dq; size_t dqlen;
    const uint8_t *iq; size_t iqlen;
} cz_rsa_priv_t;
/* 0 = valid, -CZ_EAUTH = wrong signature, -CZ_EINVAL = bad key/hash. */
int cz_rsa_pkcs1_verify(const cz_rsa_pub_t *k, int hash, const uint8_t *digest, const uint8_t *sig, size_t siglen);
int cz_rsa_pss_verify(const cz_rsa_pub_t *k, int hash, const uint8_t *digest, size_t saltlen,
                      const uint8_t *sig, size_t siglen);
/* sig: (bits+7)/8 bytes.  0 or -CZ_EINVAL. */
int cz_rsa_pkcs1_sign(const cz_rsa_priv_t *k, int hash, const uint8_t *digest, uint8_t *sig);
int cz_rsa_pss_sign(const cz_rsa_priv_t *k, int hash, const uint8_t *digest, size_t saltlen, uint8_t *sig);
/* OAEP with SHA-256 (label may be NULL).  encrypt: out gets (bits+7)/8 bytes,
 * returns that length; decrypt: in place, returns the plaintext length.
 * Errors -CZ_EINVAL / -CZ_EAUTH (decryption failed). */
int cz_rsa_oaep_encrypt(const cz_rsa_pub_t *k, const void *label, size_t llen, const void *in, size_t len,
                        uint8_t *out, size_t outmax);
int cz_rsa_oaep_decrypt(const cz_rsa_priv_t *k, const void *label, size_t llen, uint8_t *data, size_t len);
/* Key generation (e = 65537).  Pointers of *priv / *pub point into buf, which
 * must stay alive: CZ_RSA_KEYBUF(bits) bytes.  Takes seconds at 2048 bits
 * (yields while it searches primes).  0 or -CZ_E*. */
#define CZ_RSA_KEYBUF(bits) (5 * (((bits) + 15) >> 4) + 4 + (((bits) + 7) >> 3) + 4 * (((bits) + 7) >> 3))
int cz_rsa_keygen(uint32_t bits, void *buf, size_t buflen, cz_rsa_priv_t *priv, cz_rsa_pub_t *pub);

/* ---- ECDSA and ECDH on the NIST curves --------------------------------------
 * Curve ids are the TLS / BearSSL numbers.  Public keys are uncompressed
 * points (0x04 || X || Y: 65 / 97 / 133 bytes), private keys big-endian
 * scalars (32 / 48 / 66 bytes).  Signatures: "raw" r || s (2 x 32/48/66
 * bytes) or ASN.1 DER (der = true; X.509, TLS).  Signing is deterministic
 * (RFC 6979) with the given hash for the nonce.                            */
enum { CZ_EC_P256 = 23, CZ_EC_P384 = 24, CZ_EC_P521 = 25 };
#define CZ_EC_MAX_PUB  133
#define CZ_EC_MAX_PRIV 66
#define CZ_EC_MAX_SIG  139          /* DER, P-521 */
int cz_ecdsa_verify(int curve, const uint8_t *pub, size_t publen, const uint8_t *digest, size_t dlen,
                    const uint8_t *sig, size_t siglen, bool der);   /* 0 / -CZ_EAUTH / -CZ_EINVAL */
/* Returns the signature length or -CZ_EINVAL; sig must hold CZ_EC_MAX_SIG bytes. */
int cz_ecdsa_sign(int curve, const uint8_t *priv, size_t privlen, int hash, const uint8_t *digest,
                  uint8_t *sig, bool der);
/* New key pair (random scalar from cz_random_bytes): returns 0; lengths out. */
int cz_ec_keygen(int curve, uint8_t *priv, size_t *privlen, uint8_t *pub, size_t *publen);
/* Public key of a private key: returns the length (65/97/133) or -CZ_EINVAL. */
int cz_ec_public(int curve, const uint8_t *priv, size_t privlen, uint8_t *pub);
/* ECDH: the shared X coordinate (32/48/66 bytes) into out; returns its length
 * or -CZ_EINVAL (bad point). */
int cz_ecdh(int curve, const uint8_t *priv, size_t privlen, const uint8_t *peer_pub, size_t publen, uint8_t *out);

/* Known-answer self test of every primitive (~3.8M instructions, ~5-8 ms at 600 MHz).
 * Returns the number of failures (0 = ok); the first failing test's name is
 * copied to err (if non-NULL). Portable: also run by the host test suite.  */
int cz_crypto_selftest(char *err, size_t errlen);
