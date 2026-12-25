/**
 * @file nacl_box.c
 * @brief Minimal NaCl crypto_box implementation for Tailscale challenge response
 *
 * Implements crypto_box using X25519 + HSalsa20 + XSalsa20-Poly1305
 * Based on TweetNaCl and DJB's reference implementations
 */

#include "nacl_box.h"
#include "x25519.h"
#include <string.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"

/* ============================================================================
 * Salsa20 Core (different quarter round than ChaCha20)
 * ========================================================================== */

static uint32_t load32_le(const uint8_t *src) {
    return (uint32_t)src[0]
        | ((uint32_t)src[1] << 8)
        | ((uint32_t)src[2] << 16)
        | ((uint32_t)src[3] << 24);
}

static void store32_le(uint8_t *dst, uint32_t w) {
    dst[0] = (uint8_t)w;
    dst[1] = (uint8_t)(w >> 8);
    dst[2] = (uint8_t)(w >> 16);
    dst[3] = (uint8_t)(w >> 24);
}

static uint32_t rotl32(uint32_t x, int n) {
    return (x << n) | (x >> (32 - n));
}

/* Salsa20 core - 20 rounds */
static void salsa20_core(uint8_t *out, const uint8_t *in) {
    uint32_t x[16], y[16];
    int i;

    for (i = 0; i < 16; i++) {
        x[i] = y[i] = load32_le(in + 4 * i);
    }

    for (i = 0; i < 20; i += 2) {
        /* Odd round - columns */
        x[4]  ^= rotl32(x[0]  + x[12], 7);
        x[8]  ^= rotl32(x[4]  + x[0],  9);
        x[12] ^= rotl32(x[8]  + x[4],  13);
        x[0]  ^= rotl32(x[12] + x[8],  18);
        x[9]  ^= rotl32(x[5]  + x[1],  7);
        x[13] ^= rotl32(x[9]  + x[5],  9);
        x[1]  ^= rotl32(x[13] + x[9],  13);
        x[5]  ^= rotl32(x[1]  + x[13], 18);
        x[14] ^= rotl32(x[10] + x[6],  7);
        x[2]  ^= rotl32(x[14] + x[10], 9);
        x[6]  ^= rotl32(x[2]  + x[14], 13);
        x[10] ^= rotl32(x[6]  + x[2],  18);
        x[3]  ^= rotl32(x[15] + x[11], 7);
        x[7]  ^= rotl32(x[3]  + x[15], 9);
        x[11] ^= rotl32(x[7]  + x[3],  13);
        x[15] ^= rotl32(x[11] + x[7],  18);

        /* Even round - rows */
        x[1]  ^= rotl32(x[0]  + x[3],  7);
        x[2]  ^= rotl32(x[1]  + x[0],  9);
        x[3]  ^= rotl32(x[2]  + x[1],  13);
        x[0]  ^= rotl32(x[3]  + x[2],  18);
        x[6]  ^= rotl32(x[5]  + x[4],  7);
        x[7]  ^= rotl32(x[6]  + x[5],  9);
        x[4]  ^= rotl32(x[7]  + x[6],  13);
        x[5]  ^= rotl32(x[4]  + x[7],  18);
        x[11] ^= rotl32(x[10] + x[9],  7);
        x[8]  ^= rotl32(x[11] + x[10], 9);
        x[9]  ^= rotl32(x[8]  + x[11], 13);
        x[10] ^= rotl32(x[9]  + x[8],  18);
        x[12] ^= rotl32(x[15] + x[14], 7);
        x[13] ^= rotl32(x[12] + x[15], 9);
        x[14] ^= rotl32(x[13] + x[12], 13);
        x[15] ^= rotl32(x[14] + x[13], 18);
    }

    for (i = 0; i < 16; i++) {
        store32_le(out + 4 * i, x[i] + y[i]);
    }
}

/* HSalsa20 - derives subkey from key and 16-byte nonce */
static void hsalsa20(uint8_t *out, const uint8_t *nonce, const uint8_t *key) {
    uint32_t x[16];
    int i;

    /* sigma = "expand 32-byte k" */
    static const uint8_t sigma[16] __attribute__((nonstring)) = "expand 32-byte k";

    x[0]  = load32_le(sigma);
    x[5]  = load32_le(sigma + 4);
    x[10] = load32_le(sigma + 8);
    x[15] = load32_le(sigma + 12);
    x[1]  = load32_le(key);
    x[2]  = load32_le(key + 4);
    x[3]  = load32_le(key + 8);
    x[4]  = load32_le(key + 12);
    x[11] = load32_le(key + 16);
    x[12] = load32_le(key + 20);
    x[13] = load32_le(key + 24);
    x[14] = load32_le(key + 28);
    x[6]  = load32_le(nonce);
    x[7]  = load32_le(nonce + 4);
    x[8]  = load32_le(nonce + 8);
    x[9]  = load32_le(nonce + 12);

    for (i = 0; i < 20; i += 2) {
        /* Odd round - columns */
        x[4]  ^= rotl32(x[0]  + x[12], 7);
        x[8]  ^= rotl32(x[4]  + x[0],  9);
        x[12] ^= rotl32(x[8]  + x[4],  13);
        x[0]  ^= rotl32(x[12] + x[8],  18);
        x[9]  ^= rotl32(x[5]  + x[1],  7);
        x[13] ^= rotl32(x[9]  + x[5],  9);
        x[1]  ^= rotl32(x[13] + x[9],  13);
        x[5]  ^= rotl32(x[1]  + x[13], 18);
        x[14] ^= rotl32(x[10] + x[6],  7);
        x[2]  ^= rotl32(x[14] + x[10], 9);
        x[6]  ^= rotl32(x[2]  + x[14], 13);
        x[10] ^= rotl32(x[6]  + x[2],  18);
        x[3]  ^= rotl32(x[15] + x[11], 7);
        x[7]  ^= rotl32(x[3]  + x[15], 9);
        x[11] ^= rotl32(x[7]  + x[3],  13);
        x[15] ^= rotl32(x[11] + x[7],  18);

        /* Even round - rows */
        x[1]  ^= rotl32(x[0]  + x[3],  7);
        x[2]  ^= rotl32(x[1]  + x[0],  9);
        x[3]  ^= rotl32(x[2]  + x[1],  13);
        x[0]  ^= rotl32(x[3]  + x[2],  18);
        x[6]  ^= rotl32(x[5]  + x[4],  7);
        x[7]  ^= rotl32(x[6]  + x[5],  9);
        x[4]  ^= rotl32(x[7]  + x[6],  13);
        x[5]  ^= rotl32(x[4]  + x[7],  18);
        x[11] ^= rotl32(x[10] + x[9],  7);
        x[8]  ^= rotl32(x[11] + x[10], 9);
        x[9]  ^= rotl32(x[8]  + x[11], 13);
        x[10] ^= rotl32(x[9]  + x[8],  18);
        x[12] ^= rotl32(x[15] + x[14], 7);
        x[13] ^= rotl32(x[12] + x[15], 9);
        x[14] ^= rotl32(x[13] + x[12], 13);
        x[15] ^= rotl32(x[14] + x[13], 18);
    }

    /* Extract subkey (no final addition for HSalsa20) */
    store32_le(out,      x[0]);
    store32_le(out + 4,  x[5]);
    store32_le(out + 8,  x[10]);
    store32_le(out + 12, x[15]);
    store32_le(out + 16, x[6]);
    store32_le(out + 20, x[7]);
    store32_le(out + 24, x[8]);
    store32_le(out + 28, x[9]);
}

/* ============================================================================
 * NaCl Box (secretbox with X25519 key agreement)
 * ========================================================================== */

/* XSalsa20-Poly1305 secretbox
 *
 * NaCl secretbox layout:
 * - Generate 64-byte block 0 from XSalsa20
 * - Bytes 0-31 of block 0: Poly1305 one-time key
 * - Bytes 32-63 of block 0: First 32 bytes of encryption keystream
 * - Block 1 onwards: Continue encryption keystream
 */
static int secretbox(uint8_t *ciphertext,
                     const uint8_t *plaintext, size_t plaintext_len,
                     const uint8_t *nonce,
                     const uint8_t *key) {
    uint8_t subkey[32];
    uint8_t block0[64];
    uint8_t state[64];
    static const uint8_t sigma[16] __attribute__((nonstring)) = "expand 32-byte k";

    /* Derive subkey using first 16 bytes of nonce via HSalsa20 */
    hsalsa20(subkey, nonce, key);

    /* Build Salsa20 state for XSalsa20 (uses subkey + last 8 bytes of nonce)
     * Salsa20 state layout (16 x 32-bit words):
     *   [0]  = sigma[0:4]    [1]  = key[0:4]     [2]  = key[4:8]     [3]  = key[8:12]
     *   [4]  = key[12:16]    [5]  = sigma[4:8]   [6]  = nonce[0:4]   [7]  = nonce[4:8]
     *   [8]  = counter_lo    [9]  = counter_hi   [10] = sigma[8:12]  [11] = key[16:20]
     *   [12] = key[20:24]    [13] = key[24:28]   [14] = key[28:32]   [15] = sigma[12:16]
     */
    memcpy(state + 0, sigma, 4);           /* word 0: sigma[0:4] */
    memcpy(state + 4, subkey, 4);          /* word 1: key[0:4] */
    memcpy(state + 8, subkey + 4, 4);      /* word 2: key[4:8] */
    memcpy(state + 12, subkey + 8, 4);     /* word 3: key[8:12] */
    memcpy(state + 16, subkey + 12, 4);    /* word 4: key[12:16] */
    memcpy(state + 20, sigma + 4, 4);      /* word 5: sigma[4:8] */
    memcpy(state + 24, nonce + 16, 4);     /* word 6: nonce[16:20] (last 8 bytes) */
    memcpy(state + 28, nonce + 20, 4);     /* word 7: nonce[20:24] */
    store32_le(state + 32, 0);             /* word 8: counter_lo = 0 */
    store32_le(state + 36, 0);             /* word 9: counter_hi = 0 */
    memcpy(state + 40, sigma + 8, 4);      /* word 10: sigma[8:12] */
    memcpy(state + 44, subkey + 16, 4);    /* word 11: key[16:20] */
    memcpy(state + 48, subkey + 20, 4);    /* word 12: key[20:24] */
    memcpy(state + 52, subkey + 24, 4);    /* word 13: key[24:28] */
    memcpy(state + 56, subkey + 28, 4);    /* word 14: key[28:32] */
    memcpy(state + 60, sigma + 12, 4);     /* word 15: sigma[12:16] */

    /* Generate block 0: first 32 bytes = Poly1305 key, next 32 = encryption start */
    salsa20_core(block0, state);

    /* Poly1305 key is first 32 bytes of block 0 */
    uint8_t poly_key[32];
    memcpy(poly_key, block0, 32);

    /* Encrypt plaintext starting from byte 32 of block 0 */
    uint8_t *out = ciphertext + NACL_BOX_MACBYTES;  /* Leave room for MAC */
    const uint8_t *in = plaintext;
    size_t len = plaintext_len;

    /* Use remaining 32 bytes of block 0 first */
    size_t block0_avail = 32;  /* bytes 32-63 of block 0 */
    size_t block0_use = (len < block0_avail) ? len : block0_avail;
    for (size_t i = 0; i < block0_use; i++) {
        out[i] = in[i] ^ block0[32 + i];
    }
    out += block0_use;
    in += block0_use;
    len -= block0_use;

    /* Continue with block 1 onwards if needed */
    uint64_t ctr = 1;
    while (len > 0) {
        uint8_t block[64];
        store32_le(state + 32, (uint32_t)ctr);
        store32_le(state + 36, (uint32_t)(ctr >> 32));
        salsa20_core(block, state);

        size_t chunk = (len < 64) ? len : 64;
        for (size_t i = 0; i < chunk; i++) {
            out[i] = in[i] ^ block[i];
        }

        len -= chunk;
        in += chunk;
        out += chunk;
        ctr++;
    }

    /* Compute MAC over ciphertext */
    cz_poly1305(ciphertext, ciphertext + NACL_BOX_MACBYTES, plaintext_len, poly_key);

    /* Clear sensitive data */
    memset(poly_key, 0, sizeof(poly_key));
    memset(subkey, 0, sizeof(subkey));
    memset(block0, 0, sizeof(block0));
    memset(state, 0, sizeof(state));

    return 0;
}

int nacl_box_beforenm(uint8_t *shared_key,
                      const uint8_t *recipient_pk,
                      const uint8_t *sender_sk) {
    uint8_t scalarmult_result[32];
    static const uint8_t zero_nonce[16] = {0};

    /* X25519 shared secret
     * The x25519() function with clamp=1 will properly clamp the scalar (private key)
     * by clearing the 3 lowest bits, clearing the highest bit, and setting bit 254.
     * The public key should NOT be modified - RFC 7748's bit clearing applies to the
     * scalar, not the u-coordinate (public key).
     *
     * NaCl uses clamped scalars for key agreement, so we pass clamp=1.
     */
    x25519(scalarmult_result, sender_sk, recipient_pk, 1);

    /* HSalsa20 to derive symmetric key */
    hsalsa20(shared_key, zero_nonce, scalarmult_result);

    memset(scalarmult_result, 0, sizeof(scalarmult_result));
    return 0;
}

/* ---------------------------------------------------------------------------
 * Shared-key cache
 *
 * Keyed on the peer public key; our secret key never changes at runtime, so a
 * hit avoids the X25519 that would otherwise run on every DISCO packet.
 * Entries are replaced round-robin - a tailnet has far fewer simultaneously
 * active peers than slots, and a miss costs exactly what the old path did.
 * ------------------------------------------------------------------------- */

#define NACL_SHARED_CACHE_SLOTS 24

static struct {
    uint8_t peer_pk[32];
    uint8_t shared_key[32];
    bool    valid;
} s_shared_cache[NACL_SHARED_CACHE_SLOTS];

static int s_shared_cache_next;

static uint8_t s_shared_cache_owner_sk[32];
/* Every DISCO caller now runs on the wg_mgr task (ml_tcp.c and ml_udp.c post
 * requests to it instead of calling in), but the lock is kept: it is cheap,
 * and the cache must not depend on that invariant. The X25519 itself runs
 * outside the critical section. */
static portMUX_TYPE s_shared_cache_lock = portMUX_INITIALIZER_UNLOCKED;

int nacl_box_shared_get(uint8_t *shared_key,
                        const uint8_t *peer_pk,
                        const uint8_t *our_sk) {
    /* The cache was keyed on peer_pk only. If our disco key
     * changes in the same boot (microlink_factory_reset() + re-init, NVS
     * failure -> ephemeral keys, or multiple instances) every hit would return
     * a shared secret derived from the OLD key and DISCO would silently stop
     * working. Flush when the owning secret key changes. */
    bool hit = false;
    taskENTER_CRITICAL(&s_shared_cache_lock);
    if (memcmp(s_shared_cache_owner_sk, our_sk, 32) != 0) {
        memset(s_shared_cache, 0, sizeof(s_shared_cache));
        s_shared_cache_next = 0;
        memcpy(s_shared_cache_owner_sk, our_sk, 32);
    }
    for (int i = 0; i < NACL_SHARED_CACHE_SLOTS; i++) {
        if (s_shared_cache[i].valid &&
            memcmp(s_shared_cache[i].peer_pk, peer_pk, 32) == 0) {
            memcpy(shared_key, s_shared_cache[i].shared_key, 32);
            hit = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_shared_cache_lock);
    if (hit) return 0;

    int ret = nacl_box_beforenm(shared_key, peer_pk, our_sk);
    if (ret != 0) return ret;

    taskENTER_CRITICAL(&s_shared_cache_lock);
    if (memcmp(s_shared_cache_owner_sk, our_sk, 32) == 0) {
        int slot = s_shared_cache_next;
        s_shared_cache_next = (s_shared_cache_next + 1) % NACL_SHARED_CACHE_SLOTS;
        memcpy(s_shared_cache[slot].peer_pk, peer_pk, 32);
        memcpy(s_shared_cache[slot].shared_key, shared_key, 32);
        s_shared_cache[slot].valid = true;
    }
    taskEXIT_CRITICAL(&s_shared_cache_lock);
    return 0;
}

void nacl_box_shared_cache_wipe(void) {
    taskENTER_CRITICAL(&s_shared_cache_lock);
    memset(s_shared_cache, 0, sizeof(s_shared_cache));
    memset(s_shared_cache_owner_sk, 0, sizeof(s_shared_cache_owner_sk));
    s_shared_cache_next = 0;
    taskEXIT_CRITICAL(&s_shared_cache_lock);
}

int nacl_box_afternm(uint8_t *ciphertext,
                     const uint8_t *plaintext, size_t plaintext_len,
                     const uint8_t *nonce,
                     const uint8_t *shared_key) {
    return secretbox(ciphertext, plaintext, plaintext_len, nonce, shared_key);
}

int nacl_box(uint8_t *ciphertext,
             const uint8_t *plaintext, size_t plaintext_len,
             const uint8_t *nonce,
             const uint8_t *recipient_pk,
             const uint8_t *sender_sk) {
    uint8_t shared_key[32];

    nacl_box_beforenm(shared_key, recipient_pk, sender_sk);
    int ret = nacl_box_afternm(ciphertext, plaintext, plaintext_len, nonce, shared_key);

    memset(shared_key, 0, sizeof(shared_key));
    return ret;
}

/* XSalsa20-Poly1305 secretbox_open (decryption)
 *
 * Verifies MAC, then decrypts.
 * Returns 0 on success, -1 on failure (MAC verification failed)
 */
static int secretbox_open(uint8_t *plaintext,
                          const uint8_t *ciphertext, size_t ciphertext_len,
                          const uint8_t *nonce,
                          const uint8_t *key) {
    uint8_t subkey[32];
    uint8_t block0[64];
    uint8_t state[64];
    uint8_t computed_mac[16];
    static const uint8_t sigma[16] __attribute__((nonstring)) = "expand 32-byte k";

    if (ciphertext_len < NACL_BOX_MACBYTES) {
        return -1;
    }

    size_t plaintext_len = ciphertext_len - NACL_BOX_MACBYTES;

    /* Derive subkey using first 16 bytes of nonce via HSalsa20 */
    hsalsa20(subkey, nonce, key);

    /* Build Salsa20 state for XSalsa20 */
    memcpy(state + 0, sigma, 4);
    memcpy(state + 4, subkey, 4);
    memcpy(state + 8, subkey + 4, 4);
    memcpy(state + 12, subkey + 8, 4);
    memcpy(state + 16, subkey + 12, 4);
    memcpy(state + 20, sigma + 4, 4);
    memcpy(state + 24, nonce + 16, 4);
    memcpy(state + 28, nonce + 20, 4);
    store32_le(state + 32, 0);
    store32_le(state + 36, 0);
    memcpy(state + 40, sigma + 8, 4);
    memcpy(state + 44, subkey + 16, 4);
    memcpy(state + 48, subkey + 20, 4);
    memcpy(state + 52, subkey + 24, 4);
    memcpy(state + 56, subkey + 28, 4);
    memcpy(state + 60, sigma + 12, 4);

    /* Generate block 0: first 32 bytes = Poly1305 key */
    salsa20_core(block0, state);

    uint8_t poly_key[32];
    memcpy(poly_key, block0, 32);

    /* Verify MAC (ciphertext starts after MAC) */
    cz_poly1305(computed_mac, ciphertext + NACL_BOX_MACBYTES, plaintext_len, poly_key);

    if (!cz_ct_memeq(computed_mac, ciphertext, 16)) {
        memset(poly_key, 0, sizeof(poly_key));
        memset(subkey, 0, sizeof(subkey));
        memset(block0, 0, sizeof(block0));
        memset(state, 0, sizeof(state));
        return -1;
    }

    /* Decrypt ciphertext (same as encrypt - XOR with keystream) */
    const uint8_t *in = ciphertext + NACL_BOX_MACBYTES;
    uint8_t *out = plaintext;
    size_t len = plaintext_len;

    /* Use remaining 32 bytes of block 0 first */
    size_t block0_avail = 32;
    size_t block0_use = (len < block0_avail) ? len : block0_avail;
    for (size_t i = 0; i < block0_use; i++) {
        out[i] = in[i] ^ block0[32 + i];
    }
    out += block0_use;
    in += block0_use;
    len -= block0_use;

    /* Continue with block 1 onwards if needed */
    uint64_t ctr = 1;
    while (len > 0) {
        uint8_t block[64];
        store32_le(state + 32, (uint32_t)ctr);
        store32_le(state + 36, (uint32_t)(ctr >> 32));
        salsa20_core(block, state);

        size_t chunk = (len < 64) ? len : 64;
        for (size_t i = 0; i < chunk; i++) {
            out[i] = in[i] ^ block[i];
        }

        len -= chunk;
        in += chunk;
        out += chunk;
        ctr++;
    }

    /* Clear sensitive data */
    memset(poly_key, 0, sizeof(poly_key));
    memset(subkey, 0, sizeof(subkey));
    memset(block0, 0, sizeof(block0));
    memset(state, 0, sizeof(state));

    return 0;
}

int nacl_box_open_afternm(uint8_t *plaintext,
                          const uint8_t *ciphertext, size_t ciphertext_len,
                          const uint8_t *nonce,
                          const uint8_t *shared_key) {
    return secretbox_open(plaintext, ciphertext, ciphertext_len, nonce, shared_key);
}

int nacl_box_open(uint8_t *plaintext,
                  const uint8_t *ciphertext, size_t ciphertext_len,
                  const uint8_t *nonce,
                  const uint8_t *sender_pk,
                  const uint8_t *recipient_sk) {
    uint8_t shared_key[32];

    nacl_box_beforenm(shared_key, sender_pk, recipient_sk);
    int ret = nacl_box_open_afternm(plaintext, ciphertext, ciphertext_len, nonce, shared_key);

    memset(shared_key, 0, sizeof(shared_key));
    return ret;
}
